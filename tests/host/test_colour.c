// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the display colour stage verbs (ip/colour/colour.c) on a register model with the two
 * data ports. The output gamma table port as the bench measured it (
 * spec/colour/pipe.tsv): COLOUR_GAMMA_SLOTS word slots per channel, two bytes per word, high byte
 * first; opening the port or changing its channel puts the pointer on slot 0; in address mode the
 * address word a is stored at slot 2a and the pointer goes on from 2a + 1; the pointer wraps after
 * the last slot; a word is stored when the next word completes, so the last word before the port
 * closes is lost. The gain / offset coefficient port: the index steps up by one per data byte.
 * Checks the nodes each verb leaves in the table, the control bits, the refusals, that the two
 * computed proof tables are exact in the eight high bits of an 8-bit component (design:colour
 * "Proofs"), and that the tone-map curves (design:hdr) are loaded with the node values the
 * generator computes (tests/host/colour_curve_vectors.h: spot nodes and a hash of all nodes).
 * The input gamma port (OF-PCM-IGNODES): opening the port puts its pointer on the first byte; the
 * streams of the four input gamma proof tables and their thresholds must equal the bytes of the
 * independent desk model (tests/host/colour_ig_vectors.h), and the identity tables must give
 * output = input for every 8-bit code under the desk reading of the node layout; the dial load
 * changes node 1 only. The latch of the PCM form (OF-PCM-LATCH): words of two bytes, high byte
 * first, to the latch while the control byte selects it, stored as they come (the vendor load has
 * no pad word); the PCM mode bit (OF-PCM-MODE); the input gamma to output gamma hand-over of the
 * spec rows separates its two readings with the fine2 table; the latch layout of the
 * spec rows gives every readout of the ramp latch under the bypass, fine2 and dial
 * tables. The colour matrix port: the port reset puts the pointer on the
 * first byte; the streams and scales of the twelve matrix proof tables must equal the bytes of the
 * independent desk model, written before the apply flag, the stage clock before the stage on;
 * under the bench reading of the stage each table has the effect it is named for. The display
 * pattern generator (OF-COLOUR-DPG): after colour_pg_fill() the sixteen registers must equal the
 * bytes of the independent desk model (tests/host/colour_pg_vectors.h), the enable bit set only
 * after every other register is written; the solid patch levels change one channel only.
 */
#include <stdbool.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

volatile uint8_t *host_reg8(uint16_t a);
#define REG8(a) (*host_reg8((uint16_t)(a)))

#include "ip/colour/colour.c"
#include "ip/colour/colour_curves.c"
#include "ip/colour/colour_matrices.c"
#include "ip/colour/colour_srgb.c"
#include "ip/colour/srgb.c"
#include "ip/colour/sathue.c"
#include "lib/work_arena.c"
#include "tests/host/colour_curve_vectors.h"
#include "tests/host/colour_matrix_vectors.h"
#include "tests/host/colour_ig_vectors.h"
#include "tests/host/colour_pg_vectors.h"
#include "tests/host/colour_srgb_vectors.h"
#include "tests/host/expect.h"

#define CHECK(c)      EXPECT(c, "%s", #c)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define CHANNELS    3u
#define TABLE_BYTES (COLOUR_GAMMA_NODES * COLOUR_GAMMA_NODE_BYTES + COLOUR_GAMMA_PAD_BYTES)
#define CB_BYTES    256u
#define BYTE_BITS   8u
#define LOW_BITS    (COLOUR_GAMMA_OUT_BITS - BYTE_BITS) /* bits below the eight high bits */
#define UNWRITTEN   0xA5A5u

static uint8_t reg_mem[0x10000];
static uint16_t slot[CHANNELS][COLOUR_GAMMA_SLOTS];
static uint8_t cb[CB_BYTES];
/* the data port register: the write lands here, taken at the next access */
static uint8_t data_byte;
static bool data_dirty;
static unsigned int outside;      /* data writes with the port closed or the stage on */
static unsigned long gamma_bytes; /* data port writes in data mode */
static unsigned long cb_bytes;
static bool idx_dirty;
static uint8_t ctrl_last; /* the control byte at the last register access */
static uint8_t open_ctrl; /* the control byte of the write that opened the port last */
static uint32_t cptr;
static unsigned int addr_bytes;
static uint8_t addr_val[4]; /* the address bytes as written since the port opened */
static uint16_t ptr;        /* the slot of the next word */
static bool hi_seen;        /* the high byte of a word is in */
static uint8_t hi_byte;
static bool pend; /* a complete word not stored yet */
static uint16_t pend_slot, pend_word;
static uint8_t pend_ch;
#define IG_STREAM 256u
static uint8_t ig_mem[IG_STREAM]; /* the input gamma stream since the port opened */
static unsigned int ig_ptr;
static unsigned int ig_opens;
static unsigned int ig_outside; /* input gamma data or threshold writes with the port closed */
static uint8_t ig_byte;
static bool ig_dirty;
static uint8_t ig_ctrl_last;
static uint8_t ig_gate_at_on; /* the clock gate register when the stage turned on last */
static bool thr_dirty;
#define LATCH_SLOTS 96u
static uint16_t latch[CHANNELS][LATCH_SLOTS];
static unsigned int latch_ptr; /* the latch word of the next word */

/* the colour matrix port: the stream since the last port reset */
#define MX_BYTES ((COLOUR_MATRIX_COEFS + COLOUR_MATRIX_OFFSETS) * 2u)
static uint8_t mx_mem[MX_BYTES + 8u];
static unsigned int mx_ptr;
static unsigned int mx_resets;
static unsigned int mx_outside; /* bytes before any port reset, with the apply flag set or past */
static uint8_t mx_byte;
static bool mx_dirty;
static bool mx_stuck;         /* the port reset bit never clears */
static unsigned int mx_reads; /* reads of the matrix control register with the reset bit set */
static uint8_t mx_ctrl_last;
static int mx_apply_ptr; /* the stream length when the apply flag was set, -1 before */
static uint8_t mx_apply_prec;
static uint8_t mx_clk_at_on;

static void model_reset(void)
{
	uint8_t c;
	uint16_t k;

	memset(reg_mem, 0, sizeof(reg_mem));
	for (c = 0u; c < CHANNELS; c++)
		for (k = 0u; k < COLOUR_GAMMA_SLOTS; k++)
			slot[c][k] = UNWRITTEN;
	memset(cb, 0xA5, sizeof(cb));
	data_dirty = false;
	outside = 0u;
	gamma_bytes = 0u;
	cb_bytes = 0u;
	idx_dirty = false;
	ctrl_last = 0u;
	open_ctrl = 0u;
	cptr = 0u;
	addr_bytes = 0u;
	ptr = 0u;
	hi_seen = false;
	pend = false;
	memset(ig_mem, 0xA5, sizeof(ig_mem));
	ig_ptr = 0u;
	ig_opens = 0u;
	ig_outside = 0u;
	ig_dirty = false;
	thr_dirty = false;
	ig_gate_at_on = 0u;
	for (c = 0u; c < CHANNELS; c++)
		for (k = 0u; k < LATCH_SLOTS; k++)
			latch[c][k] = UNWRITTEN;
	latch_ptr = 0u;
	/* the reset value 0x20 */
	reg_mem[COLOR_IG_CTRL_REG] = COLOR_IG_CTRL_PCM_MODE_MASK;
	ig_ctrl_last = reg_mem[COLOR_IG_CTRL_REG];
	reg_mem[CLK_DCLK_GATE1_REG] = 0u;
	memset(mx_mem, 0xA5, sizeof(mx_mem));
	mx_ptr = 0u;
	mx_resets = 0u;
	mx_outside = 0u;
	mx_dirty = false;
	mx_stuck = false;
	mx_reads = 0u;
	mx_ctrl_last = 0u;
	mx_apply_ptr = -1;
	mx_apply_prec = 0xFFu;
	mx_clk_at_on = 0u;
}

static void store(uint8_t ch, uint16_t k, uint16_t w)
{
	uint8_t c;

	for (c = 0u; c < CHANNELS; c++)
		if (ch == COLOUR_ALL || ch == c)
			slot[c][k] = w;
}

/* a complete word at the pointer: the word before it is stored now */
static void word(uint8_t ch, uint16_t w)
{
	if (pend)
		store(pend_ch, pend_slot, pend_word);
	pend = true;
	pend_ch = ch;
	pend_slot = ptr;
	pend_word = w;
	ptr = (uint16_t)((ptr + 1u) % COLOUR_GAMMA_SLOTS);
}

/* the control byte changed: open, channel change, close */
static void ctrl_changed(uint8_t c)
{
	bool was_open = ctrl_last & COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_MASK;
	bool is_open = c & COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_MASK;
	bool other = REG_VGET(COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL, c) !=
		     REG_VGET(COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL, ctrl_last);

	if ((is_open && !was_open) || (is_open && other)) {
		open_ctrl = c;
		addr_bytes = 0u;
		latch_ptr = 0u;
	}
	if ((is_open && !was_open) || !is_open || other) {
		pend = false; /* the last word before a close is lost */
		hi_seen = false;
		ptr = 0u;
	}
	ctrl_last = c;
}

/* a data byte while the latch is selected: a word is stored once its low byte is in */
static void latch_taken(uint8_t ch)
{
	uint8_t c;

	if (!hi_seen) {
		hi_seen = true;
		hi_byte = data_byte;
		return;
	}
	hi_seen = false;
	for (c = 0u; c < CHANNELS; c++)
		if ((ch == COLOUR_ALL || ch == c) && latch_ptr < LATCH_SLOTS)
			latch[c][latch_ptr] = (uint16_t)((hi_byte << BYTE_BITS) | data_byte);
	latch_ptr++;
}

/* the byte written to the data port at the last access */
static void data_taken(void)
{
	uint8_t c = reg_mem[COLOR_GAMMA_CTRL_REG];
	uint8_t ch = REG_VGET(COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL, c);
	uint16_t w;

	if (!(c & COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_MASK) ||
	    (c & COLOR_GAMMA_CTRL_GAMMA_ENABLE_MASK)) {
		outside++;
		return;
	}
	if (c & COLOR_GAMMA_CTRL_GAMMA_SRAM_LATCH_SEL_MASK) {
		latch_taken(ch);
		return;
	}
	if (!(c & COLOR_GAMMA_CTRL_GAMMA_PORT_ADD_ENABLE_MASK))
		gamma_bytes++;
	else
		addr_val[addr_bytes++ & 3u] = data_byte;
	if (!hi_seen) {
		hi_seen = true;
		hi_byte = data_byte;
		return;
	}
	hi_seen = false;
	w = (uint16_t)((hi_byte << BYTE_BITS) | data_byte);
	if (c & COLOR_GAMMA_CTRL_GAMMA_PORT_ADD_ENABLE_MASK)
		ptr = (uint16_t)((w * COLOUR_GAMMA_ADDR_NODE_SCALE) % COLOUR_GAMMA_SLOTS);
	word(ch, w);
}

/* the input gamma port: the byte written at the last access, the threshold ports, the opening */
static void ig_access(void)
{
	uint8_t c = reg_mem[COLOR_IG_CTRL_REG];
	bool open = (c & COLOR_IG_CTRL_IG_ACCESS_PORT_MASK) && !(c & COLOR_IG_CTRL_IG_ENABLE_MASK);

	if (ig_dirty) {
		ig_dirty = false;
		if (open && ig_ptr < IG_STREAM)
			ig_mem[ig_ptr++] = ig_byte;
		else
			ig_outside++;
	}
	if (thr_dirty) {
		thr_dirty = false;
		if (!open)
			ig_outside++;
	}
	if ((c & COLOR_IG_CTRL_IG_ENABLE_MASK) && !(ig_ctrl_last & COLOR_IG_CTRL_IG_ENABLE_MASK))
		ig_gate_at_on = reg_mem[CLK_DCLK_GATE1_REG];
	if ((c & COLOR_IG_CTRL_IG_ACCESS_PORT_MASK) &&
	    !(ig_ctrl_last & COLOR_IG_CTRL_IG_ACCESS_PORT_MASK)) {
		ig_ptr = 0u;
		ig_opens++;
	}
	ig_ctrl_last = c;
}

/* the matrix port: the byte written at the last access, the self-clearing port reset, the flags */
static void mx_access(void)
{
	uint8_t c = reg_mem[COLOR_PROC_CTRL_REG];

	if (mx_dirty) {
		mx_dirty = false;
		if ((c & COLOR_PROC_CTRL_SRGB_WR_READY_MASK) || mx_resets == 0u ||
		    mx_ptr >= sizeof(mx_mem))
			mx_outside++;
		else
			mx_mem[mx_ptr++] = mx_byte;
	}
	if ((c & COLOR_PROC_CTRL_SRGB_PORT_RESET_MASK) && mx_stuck)
		mx_reads++;
	if ((c & COLOR_PROC_CTRL_SRGB_PORT_RESET_MASK) && !mx_stuck) {
		c = (uint8_t)(c & ~COLOR_PROC_CTRL_SRGB_PORT_RESET_MASK);
		reg_mem[COLOR_PROC_CTRL_REG] = c;
		mx_ptr = 0u;
		mx_resets++;
	}
	if ((c & COLOR_PROC_CTRL_SRGB_WR_READY_MASK) &&
	    !(mx_ctrl_last & COLOR_PROC_CTRL_SRGB_WR_READY_MASK)) {
		mx_apply_ptr = (int)mx_ptr;
		mx_apply_prec =
			REG_VGET(COLOR_MATRIX_SCALE_SRGB_PRECI, reg_mem[COLOR_MATRIX_SCALE_REG]);
	}
	if ((c & COLOR_PROC_CTRL_SRGB_ENABLE_MASK) &&
	    !(mx_ctrl_last & COLOR_PROC_CTRL_SRGB_ENABLE_MASK))
		mx_clk_at_on = reg_mem[CLK_DCLK_GATE1_REG];
	mx_ctrl_last = c;
}

/*
 * the display pattern generator: host_reg8() calls, the last call per register, the first call
 * that found the enable bit set
 */
#define PG_REGS 16u
static unsigned long pg_calls;
static unsigned long pg_last[PG_REGS];
static unsigned long pg_on_at;

static void pg_access(uint16_t a)
{
	pg_calls++;
	if (pg_on_at == 0u && (reg_mem[COLOR_DPG_R_CTRL_REG] & COLOR_DPG_R_CTRL_PG_ENABLE_MASK))
		pg_on_at = pg_calls;
	if (a >= COLOR_DPG_R_CTRL_REG && a < COLOR_DPG_R_CTRL_REG + PG_REGS)
		pg_last[a - COLOR_DPG_R_CTRL_REG] = pg_calls;
}

volatile uint8_t *host_reg8(uint16_t a)
{
	pg_access(a);
	mx_access();
	if (a == COLOR_MATRIX_DATA_REG) {
		mx_dirty = true;
		return &mx_byte;
	}
	if (data_dirty) {
		data_dirty = false;
		data_taken();
	}
	ig_access();
	if (a == COLOR_IG_DATA_REG) {
		ig_dirty = true;
		return &ig_byte;
	}
	if (a == COLOR_IG_LO_R_REG || a == COLOR_IG_HI_R_REG)
		thr_dirty = true;
	if (reg_mem[COLOR_GAMMA_CTRL_REG] != ctrl_last)
		ctrl_changed(reg_mem[COLOR_GAMMA_CTRL_REG]);
	if (a == COLOR_GAMMA_DATA_REG) {
		data_dirty = true;
		return &data_byte;
	}
	if (a == COLOR_CB_IDX_REG) {
		idx_dirty = true;
		return &reg_mem[a];
	}
	if (a == COLOR_CB_DATA_REG) {
		if (idx_dirty) {
			cptr = reg_mem[COLOR_CB_IDX_REG];
			idx_dirty = false;
		}
		cb_bytes++;
		if (cptr >= CB_BYTES) {
			outside++;
			return &data_byte;
		}
		return &cb[cptr++];
	}
	return &reg_mem[a];
}

/* the model after the last write of a verb: one more access takes it */
static void settle(void)
{
	(void)host_reg8(0u);
}

static uint16_t node_at(uint8_t ch, uint16_t k)
{
	return slot[ch][k];
}

/* the expected stored value of node k: the computed node, clamped like colour_gamma_node() */
static uint16_t stored(uint8_t t, uint16_t k)
{
	uint16_t v = colour_table_node(t, k);

	return v > COLOUR_GAMMA_NODE_MAX ? (uint16_t)COLOUR_GAMMA_NODE_MAX : v;
}

static void test_fill_all_identity(void)
{
	uint8_t ch;
	uint16_t k;

	model_reset();
	/* the stage on before: the fill turns it off */
	reg_mem[COLOR_GAMMA_CTRL_REG] = COLOR_GAMMA_CTRL_GAMMA_ENABLE_ON;
	CHECK(colour_gamma_fill(COLOUR_ALL, COLOUR_TABLE_IDENTITY) == 1u);
	settle();
	CHECK(outside == 0u);
	CHECK(addr_bytes == 0u); /* node 0 is the first word after the open */
	CHECK(gamma_bytes == TABLE_BYTES);
	for (ch = 0u; ch < CHANNELS; ch++) {
		for (k = 0u; k < COLOUR_GAMMA_NODES; k++)
			CHECK(node_at(ch, k) == stored(COLOUR_TABLE_IDENTITY, k));
		CHECK(slot[ch][COLOUR_GAMMA_NODES] == UNWRITTEN); /* the pad word is not stored */
	}
	CHECK(node_at(COLOUR_RED, COLOUR_GAMMA_NODES - 1u) == COLOUR_GAMMA_NODE_MAX); /* clamped */
	CHECK(!(reg_mem[COLOR_GAMMA_CTRL_REG] & COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_MASK));
	CHECK(!(reg_mem[COLOR_GAMMA_CTRL_REG] & COLOR_GAMMA_CTRL_GAMMA_ENABLE_MASK));
	colour_gamma_on();
	CHECK(reg_mem[COLOR_GAMMA_CTRL_REG] & COLOR_GAMMA_CTRL_GAMMA_ENABLE_MASK);
	CHECK(!(reg_mem[COLOR_GAMMA_CTRL_REG] & COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_MASK));
	colour_gamma_off();
	CHECK(!(reg_mem[COLOR_GAMMA_CTRL_REG] & COLOR_GAMMA_CTRL_GAMMA_ENABLE_MASK));
}

static void test_fill_one_channel_invert(void)
{
	uint16_t k;

	model_reset();
	CHECK(colour_gamma_fill(COLOUR_GREEN, COLOUR_TABLE_INVERT) == 1u);
	settle();
	CHECK(outside == 0u && gamma_bytes == TABLE_BYTES);
	for (k = 0u; k < COLOUR_GAMMA_NODES; k++)
		CHECK(node_at(COLOUR_GREEN, k) == stored(COLOUR_TABLE_INVERT, k));
	/* untouched */
	CHECK(slot[COLOUR_RED][0] == UNWRITTEN && slot[COLOUR_BLUE][0] == UNWRITTEN);
}

static void test_refusals(void)
{
	model_reset();
	CHECK(colour_gamma_fill(COLOUR_ALL + 1u, COLOUR_TABLE_IDENTITY) == 0u);
	CHECK(colour_gamma_fill(COLOUR_RED, COLOUR_TABLES) == 0u);
	settle();
	CHECK(gamma_bytes == 0u && addr_bytes == 0u && outside == 0u);
}

/* an 8-bit v enters as 16 v = node 4 v: the eight high output bits and the bits below */
static void test_tables_exact_on_8bit(void)
{
	unsigned int v;

	for (v = 0u; v <= COLOUR_PIX8_MAX; v++) {
		uint16_t k = (uint16_t)(v * COLOUR_PIX8_SCALE / COLOUR_GAMMA_NODE_STEP);
		uint16_t id = stored(COLOUR_TABLE_IDENTITY, k);
		uint16_t inv = stored(COLOUR_TABLE_INVERT, k);

		CHECK((id >> LOW_BITS) == v && (id & ((1u << LOW_BITS) - 1u)) == 0u);
		CHECK((inv >> LOW_BITS) == COLOUR_PIX8_MAX - v &&
		      (inv & ((1u << LOW_BITS) - 1u)) == 0u);
	}
}

static void test_gain_offset(void)
{
	model_reset();
	colour_set_gain(COLOUR_GAIN_UNITY, 0x123u, COLOUR_GAIN_MAX + 5u);
	CHECK(outside == 0u && cb_bytes == 5u);
	CHECK(cb[COLOR_GAIN_R_INDEX] == 0x80u && cb[COLOR_GAIN_G_INDEX] == 0x12u &&
	      cb[COLOR_GAIN_B_INDEX] == 0xFFu);
	CHECK(cb[COLOR_GAIN_LO_RG_INDEX] == 0x03u && cb[COLOR_GAIN_LO_B_INDEX] == 0xF0u);
	CHECK(cb[COLOR_OFS_R_INDEX] == 0xA5u); /* offsets untouched */

	model_reset();
	colour_set_offset(COLOUR_OFS_ZERO, COLOUR_OFS_MAX, 0x001u);
	CHECK(outside == 0u && cb_bytes == 4u);
	CHECK(cb[COLOR_OFS_R_INDEX] == 0x80u && cb[COLOR_OFS_G_INDEX] == 0xFFu &&
	      cb[COLOR_OFS_B_INDEX] == 0x00u);
	CHECK(cb[COLOR_OFS_LO_INDEX] == 0x34u); /* R 00, G 11, B 01 at 7:6, 5:4, 3:2 */
	CHECK(cb[COLOR_GAIN_R_INDEX] == 0xA5u); /* gains untouched */
}

/*
 * OF-COLOUR-ROUND: the gain result is (x * code) >> 11 truncated to the
 * 12-bit code (COLOUR_GAIN_FRAC_BITS 0), gain and offset results clamp to 0 .. COLOUR_CB_OUT_MAX
 */
static uint16_t gain_out(uint16_t x, uint16_t code)
{
	uint32_t p = ((uint32_t)x * code) << COLOUR_GAIN_FRAC_BITS;
	uint32_t o = p / COLOUR_GAIN_UNITY;

	return (uint16_t)(o > COLOUR_CB_OUT_MAX ? COLOUR_CB_OUT_MAX : o);
}

static uint16_t ofs_out(uint16_t x, uint16_t code)
{
	int32_t step = (int32_t)code - (int32_t)COLOUR_OFS_ZERO;
	int32_t o = (int32_t)x + step * (1 << COLOUR_OFS_HI_SHIFT);

	if (o < 0)
		return 0u;
	if (o > (int32_t)COLOUR_CB_OUT_MAX)
		return COLOUR_CB_OUT_MAX;
	return (uint16_t)o;
}

static void test_gain_round(void)
{
	uint16_t v = COLOUR_PIX8_MAX;

	/* byte c of C5 49 04: v c / 8 codes, eighths of a code */
	/* 4048.125, then 64.5 (not rounded up), then 0.875 */
	CHECK(gain_out(v * 16u, 0x7Fu << COLOUR_GAIN_HI_SHIFT) == 4048u);
	CHECK(gain_out(4u * 16u, 0x81u << COLOUR_GAIN_HI_SHIFT) == 64u);
	CHECK(gain_out(7u * 16u, 0x01u << COLOUR_GAIN_HI_SHIFT) == 0u);
	CHECK(gain_out(v * 16u, 0xFFu << COLOUR_GAIN_HI_SHIFT) == COLOUR_CB_OUT_MAX);
	CHECK(gain_out(v * 16u, COLOUR_GAIN_UNITY) == v * 16u);
	/* C5 49 05 00 / FF: offsets of -2048 and +2032 codes clamp, no wrap */
	CHECK(ofs_out(100u * 16u, 0u) == 0u);
	CHECK(ofs_out(v * 16u, 0xFFu << COLOUR_OFS_HI_SHIFT) == COLOUR_CB_OUT_MAX);
	CHECK(ofs_out(16u, COLOUR_OFS_ZERO) == 16u);
}

static void test_stages(void)
{
	model_reset();
	reg_mem[COLOR_PROC_CTRL_REG] = COLOR_PROC_CTRL_SRGB_ENABLE_ON;
	colour_stages(1u, 0u);
	CHECK(reg_mem[COLOR_PROC_CTRL_REG] ==
	      (COLOR_PROC_CTRL_SRGB_ENABLE_ON | COLOR_PROC_CTRL_CTS_ENABLE_ON));
	colour_stages(0u, 1u);
	CHECK(reg_mem[COLOR_PROC_CTRL_REG] ==
	      (COLOR_PROC_CTRL_SRGB_ENABLE_ON | COLOR_PROC_CTRL_BRI_ENABLE_ON));
	/* OF-COLOUR-GAINOFS: both on (C5 49 0C), the matrix bit kept */
	colour_stages(1u, 1u);
	CHECK(reg_mem[COLOR_PROC_CTRL_REG] ==
	      (COLOR_PROC_CTRL_SRGB_ENABLE_ON | COLOR_PROC_CTRL_CTS_ENABLE_ON |
	       COLOR_PROC_CTRL_BRI_ENABLE_ON));
	colour_stages(0u, 0u);
	CHECK(reg_mem[COLOR_PROC_CTRL_REG] == COLOR_PROC_CTRL_SRGB_ENABLE_ON);
}

/*
 * colour_gamma_open_probe(): the control byte that opens the port, the address bytes, and where
 * the identity nodes from @start land on the measured port: an address word a on node 2a, the
 * nodes from 2a + 1 (wrapping after the last slot), the pad word lost
 */
static void probe_form(uint8_t form, uint16_t start, bool addr_in_open, unsigned int n_addr)
{
	uint16_t k, base;

	model_reset();
	colour_gamma_open_probe(form, start);
	for (k = start; k < COLOUR_GAMMA_NODES; k++)
		colour_gamma_node(colour_table_node(COLOUR_TABLE_IDENTITY, k));
	colour_gamma_close();
	settle();
	CHECK(outside == 0u);
	CHECK(REG_VGET(COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL, open_ctrl) == COLOUR_ALL);
	CHECK(!(open_ctrl & COLOR_GAMMA_CTRL_GAMMA_ENABLE_MASK));
	CHECK(!!(open_ctrl & COLOR_GAMMA_CTRL_GAMMA_PORT_ADD_ENABLE_MASK) == addr_in_open);
	CHECK(addr_bytes == n_addr);
	if (n_addr != 0u)
		CHECK(addr_val[0] == HI8(start) && addr_val[1] == LO8(start));
	CHECK(gamma_bytes ==
	      (COLOUR_GAMMA_NODES - start) * COLOUR_GAMMA_NODE_BYTES + COLOUR_GAMMA_PAD_BYTES);
	base = 0u;
	if (n_addr != 0u) {
		base = (uint16_t)(start * COLOUR_GAMMA_ADDR_NODE_SCALE);
		CHECK(node_at(COLOUR_BLUE, base) == start); /* the address word as a node */
		base++;
	}
	for (k = start; k < COLOUR_GAMMA_NODES; k++)
		CHECK(node_at(COLOUR_GREEN, (uint16_t)((base + k - start) % COLOUR_GAMMA_SLOTS)) ==
		      stored(COLOUR_TABLE_IDENTITY, k));
	CHECK(!(reg_mem[COLOR_GAMMA_CTRL_REG] & COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_MASK));
	CHECK(!(reg_mem[COLOR_GAMMA_CTRL_REG] & COLOR_GAMMA_CTRL_GAMMA_PORT_ADD_ENABLE_MASK));
}

static void test_probe_forms(void)
{
	probe_form(COLOUR_FORM_TWO_STEP, 0x40u, false, 2u);
	CHECK(node_at(COLOUR_RED, 0u) == stored(COLOUR_TABLE_IDENTITY, 961u)); /* wrapped (bench) */
	CHECK(node_at(COLOUR_RED, 64u) == UNWRITTEN);                          /* the lost pad */
	probe_form(COLOUR_FORM_ONE_WRITE, 0x40u, true, 2u);
	probe_form(COLOUR_FORM_ONE_WRITE, 0u, true, 2u);
	CHECK(node_at(COLOUR_RED, 0u) == 0u && node_at(COLOUR_RED, 1u) == 0u); /* one node late */
	probe_form(COLOUR_FORM_NO_ADDR, 0u, false, 0u);
	/* the form of colour_gamma_fill(): the same opening byte as COLOUR_FORM_NO_ADDR */
	model_reset();
	CHECK(colour_gamma_fill(COLOUR_ALL, COLOUR_TABLE_IDENTITY) == 1u);
	settle();
	CHECK(open_ctrl == (COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_ON |
			    REG_VPUT(COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL, COLOUR_ALL)));
}

/* FNV-1a 32 over the nodes of one channel, two bytes each, low byte first (as the generator) */
static uint32_t nodes_fnv(uint8_t ch)
{
	uint32_t h = 0x811C9DC5u;
	uint16_t k;

	for (k = 0u; k < COLOUR_GAMMA_NODES; k++) {
		h = (h ^ (node_at(ch, k) & 0xFFu)) * 0x01000193u;
		h = (h ^ (uint32_t)(node_at(ch, k) >> BYTE_BITS)) * 0x01000193u;
	}
	return h;
}

static void test_curves(void)
{
	uint8_t c, ch;
	uint16_t i, k;

	CHECK(COLOUR_CURVE_KNOTS == 257u);
	for (c = 0u; c < COLOUR_CURVES; c++) {
		model_reset();
		reg_mem[COLOR_GAMMA_CTRL_REG] = COLOR_GAMMA_CTRL_GAMMA_ENABLE_ON;
		CHECK(colour_gamma_curve(COLOUR_ALL, c) == 1u);
		settle();
		CHECK(outside == 0u && addr_bytes == 0u && gamma_bytes == TABLE_BYTES);
		CHECK(!(reg_mem[COLOR_GAMMA_CTRL_REG] & COLOR_GAMMA_CTRL_GAMMA_ENABLE_MASK));
		CHECK(!(reg_mem[COLOR_GAMMA_CTRL_REG] & COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_MASK));
		for (ch = 0u; ch < CHANNELS; ch++) {
			for (i = 0u; i < CURVE_VEC_SPOTS; i++)
				EXPECT(node_at(ch, curve_vec_k[i]) == curve_vec_node[c][i],
				       "curve %u ch %u node %u: %u, generator %u", c, ch,
				       curve_vec_k[i], node_at(ch, curve_vec_k[i]),
				       curve_vec_node[c][i]);
			EXPECT(nodes_fnv(ch) == curve_vec_fnv[c],
			       "curve %u ch %u hash %08X, generator %08X", c, ch, nodes_fnv(ch),
			       curve_vec_fnv[c]);
			CHECK(slot[ch][COLOUR_GAMMA_NODES] == UNWRITTEN);
		}
		/* every node a 12-bit code times 4, rising, white at the identity's white */
		for (k = 0u; k < COLOUR_GAMMA_NODES; k++) {
			CHECK((node_at(COLOUR_RED, k) &
			       ((1u << (COLOUR_GAMMA_OUT_BITS - COLOUR_GAMMA_IN_BITS)) - 1u)) ==
			      0u);
			CHECK(k == 0u || node_at(COLOUR_RED, k) >= node_at(COLOUR_RED, k - 1u));
		}
		CHECK(node_at(COLOUR_RED, 0u) == 0u);
		CHECK(node_at(COLOUR_RED, COLOUR_GAMMA_INVERT_TOP) ==
		      stored(COLOUR_TABLE_IDENTITY, COLOUR_GAMMA_INVERT_TOP));
	}
	/* one channel only; refusals */
	model_reset();
	CHECK(colour_gamma_curve(COLOUR_BLUE, COLOUR_CURVE_HLG) == 1u);
	settle();
	CHECK(nodes_fnv(COLOUR_BLUE) == curve_vec_fnv[COLOUR_CURVE_HLG]);
	CHECK(slot[COLOUR_RED][0] == UNWRITTEN && slot[COLOUR_GREEN][0] == UNWRITTEN);
	model_reset();
	CHECK(colour_gamma_curve(COLOUR_ALL + 1u, COLOUR_CURVE_PQ) == 0u);
	CHECK(colour_gamma_curve(COLOUR_RED, COLOUR_CURVES) == 0u);
	settle();
	CHECK(gamma_bytes == 0u && addr_bytes == 0u && outside == 0u);
}

/* FNV-1a 32 over bytes (as the generator) */
static uint32_t bytes_fnv(const uint8_t *b, unsigned int n)
{
	uint32_t h = 0x811C9DC5u;

	while (n--)
		h = (h ^ *b++) * 0x01000193u;
	return h;
}

/* the 12-bit node i of a packed input gamma stream */
static unsigned int ig_unpack(const uint8_t *b, unsigned int i)
{
	b += i / COLOUR_IG_PACK_NODES * COLOUR_IG_PACK_BYTES;
	return (i & 1u) ? ((b[1] & 0x0Fu) << BYTE_BITS) | b[2] :
			  ((unsigned int)b[0] << 4) | b[1] >> 4;
}

/* the tables of the linear-light chain (design:hdr) as the port gets them */
static void test_lin(void)
{
	uint8_t c, ch;
	unsigned int i, lo, hi, v, prev, s;

	CHECK(COLOUR_LIN_IG_BYTES == IG_VEC_BYTES);
	/* the two knot steps cover the nodes from the first one to the last */
	CHECK(COLOUR_LIN_FIRST_NODE + COLOUR_LIN_STEPS_LO * COLOUR_LIN_KNOT_STEP +
		      (COLOUR_LIN_STEPS - COLOUR_LIN_STEPS_LO) * COLOUR_CURVE_KNOT_STEP ==
	      COLOUR_GAMMA_NODES - 1u);
	for (c = 0u; c < COLOUR_CURVES; c++) {
		uint8_t lb[COLOUR_PCM_LATCH_NODES * 2u];
		uint8_t ib[IG_VEC_BYTES];

		/* the output gamma: every node, then the latch, the stage left off */
		model_reset();
		reg_mem[COLOR_GAMMA_CTRL_REG] = COLOR_GAMMA_CTRL_GAMMA_ENABLE_ON;
		CHECK(colour_gamma_lin(c) == 1u);
		settle();
		CHECK(outside == 0u && addr_bytes == 0u && gamma_bytes == TABLE_BYTES);
		CHECK(latch_ptr == COLOUR_PCM_LATCH_NODES);
		CHECK(reg_mem[COLOR_GAMMA_CTRL_REG] == COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL);
		for (ch = 0u; ch < CHANNELS; ch++) {
			for (i = 0u; i < LIN_VEC_SPOTS; i++)
				EXPECT(node_at(ch, lin_vec_k[i]) == lin_vec_node[c][i],
				       "lin %u ch %u node %u: %u, generator %u", c, ch,
				       lin_vec_k[i], node_at(ch, lin_vec_k[i]), lin_vec_node[c][i]);
			CHECK(nodes_fnv(ch) == lin_vec_fnv[c]);
			CHECK(slot[ch][COLOUR_GAMMA_NODES] == UNWRITTEN);
			for (i = 0u; i < COLOUR_PCM_LATCH_NODES; i++) {
				lb[2u * i] = (uint8_t)latch[ch][i];
				lb[2u * i + 1u] = (uint8_t)(latch[ch][i] >> BYTE_BITS);
				/* rising from black, on into the first table node */
				CHECK(latch[ch][i] >= (i ? latch[ch][i - 1u] : 0u));
			}
			CHECK(bytes_fnv(lb, sizeof(lb)) == lin_vec_latch_fnv[c]);
			CHECK(latch[ch][0] == 0u && latch[ch][COLOUR_PCM_LATCH_NODES - 1u] <=
							    node_at(ch, COLOUR_LIN_FIRST_NODE));
		}
		for (i = 0u; i < COLOUR_LIN_FIRST_NODE; i++)
			CHECK(node_at(COLOUR_RED, (uint16_t)i) == 0u);
		for (; i < COLOUR_GAMMA_NODES - 1u; i++)
			CHECK(node_at(COLOUR_RED, (uint16_t)(i + 1u)) >=
			      node_at(COLOUR_RED, (uint16_t)i));
		/* linear 1.0 gives the identity's white */
		CHECK(LIN_VEC_ONE % COLOUR_GAMMA_NODE_STEP == 0u);
		CHECK(node_at(COLOUR_RED, LIN_VEC_ONE / COLOUR_GAMMA_NODE_STEP) ==
		      stored(COLOUR_TABLE_IDENTITY, COLOUR_GAMMA_INVERT_TOP));

		/* the input gamma: the stream, the thresholds, the stage left off */
		model_reset();
		reg_mem[COLOR_IG_CTRL_REG] |= COLOR_IG_CTRL_IG_ENABLE_ON |
					      COLOR_IG_CTRL_IG_CHANNEL_CTRL_BLUE |
					      COLOR_IG_CTRL_IG_MODE_SEL_THREE;
		ig_ctrl_last = reg_mem[COLOR_IG_CTRL_REG];
		CHECK(colour_ig_lin(c) == 1u);
		settle();
		CHECK(ig_ptr == COLOUR_LIN_IG_STREAM && ig_opens == 1u && ig_outside == 0u);
		CHECK(reg_mem[COLOR_IG_CTRL_REG] == COLOR_IG_CTRL_PCM_MODE_MASK);
		lo = reg_mem[COLOR_IG_LO_R_REG];
		hi = reg_mem[COLOR_IG_HI_R_REG];
		memcpy(ib, ig_mem, COLOUR_LIN_IG_STREAM);
		ib[COLOUR_LIN_IG_STREAM] = (uint8_t)lo;
		ib[COLOUR_LIN_IG_STREAM + 1u] = (uint8_t)hi;
		CHECK(bytes_fnv(ib, sizeof(ib)) == lin_vec_ig_fnv[c]);
		/* light rises over the thresholds, from 0, the pad node 0 */
		CHECK(lo < hi && hi < COLOUR_IG_NODES - 1u);
		prev = 0u;
		for (i = 0u; i < COLOUR_IG_NODES; i++) {
			s = (i <= lo) ? 1u :
			    (i <= hi) ? COLOUR_IG_SCALE_FINE / COLOUR_IG_SCALE_MID :
					COLOUR_IG_SCALE_FINE;
			v = ig_unpack(ig_mem, i) * s; /* sixteenths of a code */
			EXPECT(v >= prev, "lin %u input gamma node %u: %u after %u", c, i, v, prev);
			prev = v;
		}
		CHECK(ig_unpack(ig_mem, 0u) == 0u);
		/* an 8-bit 255 half-way in the last segment: linear 1.0, on to the panel white */
		v = (ig_unpack(ig_mem, COLOUR_IG_NODES - 2u) + prev / COLOUR_IG_SCALE_FINE + 1u) /
		    2u;
		EXPECT(v == LIN_VEC_ONE || v == LIN_VEC_ONE + 1u, "lin %u white at %u", c, v);
		CHECK(ig_unpack(ig_mem, COLOUR_IG_NODES) == 0u);
	}
	/* refusals */
	model_reset();
	CHECK(colour_gamma_lin(COLOUR_CURVES) == 0u && colour_ig_lin(COLOUR_CURVES) == 0u);
	settle();
	CHECK(gamma_bytes == 0u && latch_ptr == 0u && ig_ptr == 0u && ig_opens == 0u);
}

/* the scale of node i of table t (stored value over the 12-bit output) */
static unsigned int ig_scale(uint8_t t, unsigned int i)
{
	if (i <= colour_ig_lo(t))
		return COLOUR_IG_SCALE_FINE;
	return (i <= colour_ig_hi(t)) ? COLOUR_IG_SCALE_MID : 1u;
}

/*
 * the output of the stage for a 12-bit input x in 1 / 2^COLOUR_IG_OUT_FRAC_BITS codes as the D CRC
 * shows it (interpolation on the common linear scale, the end node at input
 * COLOUR_IG_END_INPUT with its value as stored; rounded half up in the unit
 * of the left node, COLOUR_IG_UNIT_LEFT, then floored to the quarter view; an
 * input over COLOUR_IG_STRETCH_FROM stands further on, the end node from 4092 on)
 */
static unsigned int ig_outq(uint8_t t, unsigned int x)
{
	unsigned int i, f, s0, s1, unit, a16, b16, n;

	if (x > COLOUR_IG_STRETCH_FROM)
		x += (x - COLOUR_IG_STRETCH_FROM + COLOUR_IG_STRETCH_DIV / 2u) /
		     COLOUR_IG_STRETCH_DIV;
	if (x >= COLOUR_IG_END_INPUT)
		return colour_ig_node(t, COLOUR_IG_NODES - 1u) << COLOUR_IG_OUT_FRAC_BITS;
	i = x / COLOUR_IG_GRID_STEP;
	f = x % COLOUR_IG_GRID_STEP;
	s0 = ig_scale(t, i);
	s1 = ig_scale(t, i + 1u);
	unit = COLOUR_IG_GRID_STEP * COLOUR_IG_SCALE_FINE / s0;
	a16 = colour_ig_node(t, (uint8_t)i) * COLOUR_IG_SCALE_FINE / s0;
	b16 = colour_ig_node(t, (uint8_t)(i + 1u)) * COLOUR_IG_SCALE_FINE / s1;
	n = a16 * COLOUR_IG_GRID_STEP + (b16 - a16) * f;
	if (COLOUR_IG_UNIT_LEFT)
		n = (n + unit / 2u) / unit * unit;
	return (n << COLOUR_IG_OUT_FRAC_BITS) / (COLOUR_IG_GRID_STEP * COLOUR_IG_SCALE_FINE);
}

/* the 12-bit output code of the stage for a 12-bit input x */
static unsigned int ig_out(uint8_t t, unsigned int x)
{
	return ig_outq(t, x) >> COLOUR_IG_OUT_FRAC_BITS;
}

/* an 8-bit code's 12-bit input in output units (quarter codes) */
#define Q8(v) ((v) * COLOUR_PIX8_SCALE << COLOUR_IG_OUT_FRAC_BITS)

static void test_input_gamma(void)
{
	uint8_t t;
	unsigned int i, v;
	unsigned int table_bytes = (COLOUR_IG_NODES + COLOUR_IG_PAD_NODES) / COLOUR_IG_PACK_NODES *
				   COLOUR_IG_PACK_BYTES;

	CHECK(table_bytes == 195u && IG_VEC_BYTES == table_bytes + 2u);
	for (t = 0u; t < COLOUR_IG_TABLES; t++) {
		model_reset();
		/* every bit the load must change set the other way first */
		reg_mem[COLOR_IG_CTRL_REG] |= COLOR_IG_CTRL_IG_ENABLE_ON |
					      COLOR_IG_CTRL_IG_CHANNEL_CTRL_BLUE |
					      COLOR_IG_CTRL_IG_MODE_SEL_THREE;
		ig_ctrl_last = reg_mem[COLOR_IG_CTRL_REG];
		CHECK(colour_ig_fill(t) == 1u);
		settle();
		EXPECT(ig_ptr == table_bytes && ig_opens == 1u && ig_outside == 0u,
		       "table %u: %u bytes, %u opens, %u outside", t, ig_ptr, ig_opens, ig_outside);
		for (i = 0u; i < table_bytes; i++)
			EXPECT(ig_mem[i] == ig_vec[t][i], "table %u byte %u: %02X, model %02X", t,
			       i, ig_mem[i], ig_vec[t][i]);
		CHECK(reg_mem[COLOR_IG_LO_R_REG] == ig_vec[t][table_bytes]);
		CHECK(reg_mem[COLOR_IG_HI_R_REG] == ig_vec[t][table_bytes + 1u]);
		/* the port closed, the stage still off, one-table mode, PCM mode bit as found */
		CHECK(reg_mem[COLOR_IG_CTRL_REG] == COLOR_IG_CTRL_PCM_MODE_MASK);
		colour_ig_on();
		CHECK(reg_mem[COLOR_IG_CTRL_REG] ==
		      (COLOR_IG_CTRL_PCM_MODE_MASK | COLOR_IG_CTRL_IG_ENABLE_ON));
		CHECK(reg_mem[CLK_DCLK_GATE1_REG] == CLK_DCLK_GATE1_IGMA_CLKEN_MASK);
		settle();
		/* the clock gate was open when the stage turned on */
		CHECK(ig_gate_at_on == CLK_DCLK_GATE1_IGMA_CLKEN_MASK);
		colour_ig_off();
		CHECK(reg_mem[COLOR_IG_CTRL_REG] == COLOR_IG_CTRL_PCM_MODE_MASK);
	}
	/*
	 * the identity tables: output = input for every 8-bit code (v enters as 16 v) but white,
	 * which sits in the last segment, half-way to the end node: (4064 + 0xFFC) / 2 = 4078
	 */
	CHECK(COLOUR_IG_END_INPUT == (COLOUR_IG_NODES - 1u) * COLOUR_IG_GRID_STEP);
	/* over white: the stretched end of the last segment, 4092 on = the end node */
	CHECK(ig_out(COLOUR_IG_IDENTITY, 4081u) == 4079u &&
	      ig_out(COLOUR_IG_IDENTITY, 4082u) == 4081u);
	CHECK(ig_out(COLOUR_IG_IDENTITY, 4084u) == 4082u &&
	      ig_out(COLOUR_IG_IDENTITY, 4088u) == 4088u);
	CHECK(ig_out(COLOUR_IG_IDENTITY, 4092u) == COLOUR_IG_END_VALUE);
	CHECK(ig_out(COLOUR_IG_IDENTITY, 4095u) == COLOUR_IG_END_VALUE);
	for (v = 0u; v < COLOUR_PIX8_MAX; v++) {
		CHECK(ig_out(COLOUR_IG_IDENTITY, v * COLOUR_PIX8_SCALE) == v * COLOUR_PIX8_SCALE);
		CHECK(ig_out(COLOUR_IG_RESCALED, v * COLOUR_PIX8_SCALE) == v * COLOUR_PIX8_SCALE);
	}
	CHECK(ig_out(COLOUR_IG_IDENTITY, COLOUR_PIX8_MAX * COLOUR_PIX8_SCALE) == 4078u);
	CHECK(ig_out(COLOUR_IG_RESCALED, COLOUR_PIX8_MAX * COLOUR_PIX8_SCALE) == 4078u);
	/* the kink moves codes 7..9, 39..41, 159..161 only (8 -> 12, 7 -> 9, 160 -> 164) */
	CHECK(ig_out(COLOUR_IG_KINK, 8u * COLOUR_PIX8_SCALE) == 12u * COLOUR_PIX8_SCALE);
	CHECK(ig_out(COLOUR_IG_KINK, 7u * COLOUR_PIX8_SCALE) == 9u * COLOUR_PIX8_SCALE);
	CHECK(ig_out(COLOUR_IG_KINK, 160u * COLOUR_PIX8_SCALE) == 164u * COLOUR_PIX8_SCALE);
	CHECK(ig_out(COLOUR_IG_KINK, 6u * COLOUR_PIX8_SCALE) == 6u * COLOUR_PIX8_SCALE);
	/*
	 * the frac table: the 12-bit code of every 8-bit
	 * input but white as the identity's; fine nodes 1..3 add less than a quarter code (below
	 * the quarter view): codes 2..6 exact, nodes 4..7 a quarter (codes 8..14), the odd codes 7
	 * and 15 half way up to a quarter in sixteenths; code 18 on the middle node a quarter, its
	 * odd neighbours 17 and 19 an eighth rounded up to a quarter (the middle node unit)
	 */
	for (v = 0u; v < COLOUR_PIX8_MAX; v++)
		CHECK(ig_out(COLOUR_IG_FRAC, v * COLOUR_PIX8_SCALE) == v * COLOUR_PIX8_SCALE);
	for (v = 1u; v <= 6u; v++)
		EXPECT(ig_outq(COLOUR_IG_FRAC, v * COLOUR_PIX8_SCALE) == Q8(v), "frac code %u: %u",
		       v, ig_outq(COLOUR_IG_FRAC, v * COLOUR_PIX8_SCALE));
	for (v = 7u; v <= 19u; v++)
		EXPECT(ig_outq(COLOUR_IG_FRAC, v * COLOUR_PIX8_SCALE) == Q8(v) + (v != 16u),
		       "frac code %u: %u", v, ig_outq(COLOUR_IG_FRAC, v * COLOUR_PIX8_SCALE));
	CHECK(ig_outq(COLOUR_IG_FRAC, 20u * COLOUR_PIX8_SCALE) == Q8(20u));
	/* the half table: half a code on nodes 3 and 12 (codes 6, 24), a quarter between */
	CHECK(ig_outq(COLOUR_IG_HALF, 6u * COLOUR_PIX8_SCALE) == Q8(6u) + 2u);
	CHECK(ig_outq(COLOUR_IG_HALF, 5u * COLOUR_PIX8_SCALE) == Q8(5u) + 1u);
	CHECK(ig_outq(COLOUR_IG_HALF, 24u * COLOUR_PIX8_SCALE) == Q8(24u) + 2u);
	/*
	 * the fine2 table: an eighth of a code on fine nodes 1..7 is below the quarter view of the
	 * stage alone: every code as the identity's
	 */
	for (v = 0u; v < COLOUR_PIX8_MAX; v++)
		CHECK(ig_outq(COLOUR_IG_FINE2, v * COLOUR_PIX8_SCALE) == Q8(v));
	CHECK(colour_ig_node(COLOUR_IG_FINE2, 0u) == 0u);
	CHECK(colour_ig_node(COLOUR_IG_FINE2, 7u) ==
	      7u * COLOUR_IG_GRID_STEP * COLOUR_IG_SCALE_FINE + COLOUR_IG_FINE2_ADD);
	CHECK(colour_ig_node(COLOUR_IG_FINE2, 8u) ==
	      8u * COLOUR_IG_GRID_STEP * COLOUR_IG_SCALE_MID);
	/* every node fits 12 bits */
	for (t = 0u; t < COLOUR_IG_TABLES; t++)
		for (i = 0u; i <= COLOUR_IG_NODES; i++)
			CHECK(colour_ig_node(t, (uint8_t)i) <= COLOUR_IG_NODE_MAX);
	/* refusal */
	model_reset();
	CHECK(colour_ig_fill(COLOUR_IG_TABLES) == 0u);
	settle();
	CHECK(ig_ptr == 0u && ig_opens == 0u && ig_outside == 0u);
}

/*
 * the dial load (OF-PCM-LATCH): the identity's stream with node 1 (the second node of the first
 * packed group) stored as the argument; 0 keeps the identity
 */
static void test_ig_dial(void)
{
	unsigned int i;
	unsigned int table_bytes = IG_VEC_BYTES - 2u;
	static const uint8_t dials[] = { 0u, 0x10u, 0x5Au, 0xFFu };
	uint8_t d, n;

	for (d = 0u; d < sizeof(dials); d++) {
		n = dials[d];
		model_reset();
		reg_mem[COLOR_IG_CTRL_REG] |= COLOR_IG_CTRL_IG_ENABLE_ON;
		ig_ctrl_last = reg_mem[COLOR_IG_CTRL_REG];
		colour_ig_fill_dial(n);
		settle();
		CHECK(ig_ptr == table_bytes && ig_opens == 1u && ig_outside == 0u);
		for (i = 0u; i < table_bytes; i++) {
			uint8_t want = ig_vec[COLOUR_IG_IDENTITY][i];

			if (n != 0u && i == 1u)
				want = (uint8_t)(want & 0xF0u); /* node 1 bits 11:8 = 0 */
			else if (n != 0u && i == 2u)
				want = n;
			EXPECT(ig_mem[i] == want, "dial %02X byte %u: %02X, want %02X", n, i,
			       ig_mem[i], want);
		}
		CHECK(reg_mem[COLOR_IG_LO_R_REG] == COLOUR_IG_BYPASS_LO);
		CHECK(reg_mem[COLOR_IG_HI_R_REG] == COLOUR_IG_BYPASS_HI);
		/* the stage left off, PCM mode bit as found */
		CHECK(reg_mem[COLOR_IG_CTRL_REG] == COLOR_IG_CTRL_PCM_MODE_MASK);
	}
}

#define LATCH_SEGS    5u
#define LATCH_POS_END (COLOUR_PCM_LATCH_END << COLOUR_PCM_LATCH_POS_FRAC_BITS)
/*
 * the latch layout of the spec rows (pcm_latch_seg*), 1/256
 * codes
 */
static const unsigned int seg_start[LATCH_SEGS + 1u] = { 0u,
							 COLOUR_PCM_LATCH_SEG1_START,
							 COLOUR_PCM_LATCH_SEG2_START,
							 COLOUR_PCM_LATCH_SEG3_START,
							 COLOUR_PCM_LATCH_SEG4_START,
							 LATCH_POS_END };
static const unsigned int seg_step[LATCH_SEGS] = {
	COLOUR_PCM_LATCH_SEG0_STEP, COLOUR_PCM_LATCH_SEG1_STEP, COLOUR_PCM_LATCH_SEG2_STEP,
	COLOUR_PCM_LATCH_SEG3_STEP, COLOUR_PCM_LATCH_SEG4_STEP
};

/* the identity output gamma: node k at input 4k holds 16k (quarter codes) */
static unsigned int og_identity_q(unsigned int y, unsigned int frac)
{
	return ((y << COLOUR_IG_OUT_FRAC_BITS) + (COLOUR_GAMMA_ROUND_HALF_UP << frac >> 1)) >> frac;
}

/*
 * the output in quarter codes of output gamma input y (1 / 2^frac codes, below
 * COLOUR_PCM_LATCH_END) through latch table lt as the spec rows read it: the words are nodes on
 * the pcm_latch_seg* positions, interpolated linearly and rounded half up; after the last word
 * the curve runs to the identity SRAM node at COLOUR_PCM_LATCH_END
 */
static unsigned int latch_q(uint8_t lt, unsigned int y, unsigned int frac)
{
	unsigned int p = y << (COLOUR_PCM_LATCH_POS_FRAC_BITS - frac);
	unsigned int k = 0u, j = 0u, r, d;
	long w0, w1;

	while (p >= seg_start[k + 1u]) {
		j += (seg_start[k + 1u] - seg_start[k]) / seg_step[k];
		k++;
	}
	d = seg_step[k];
	j += (p - seg_start[k]) / d;
	r = (p - seg_start[k]) % d;
	w0 = (long)colour_latch_node(lt, (uint8_t)j);
	w1 = (j + 1u < COLOUR_PCM_LATCH_NODES) ? (long)colour_latch_node(lt, (uint8_t)(j + 1u)) :
						 (long)og_identity_q(COLOUR_PCM_LATCH_END, 0u);
	return (unsigned int)((w0 * (long)d + (w1 - w0) * (long)r + (long)(d / 2u)) / (long)d);
}

/*
 * the output gamma output in quarter codes for 8-bit code v through input gamma table t (node 1
 * stored as dial when dial is not 0) and the identity output gamma as the spec rows read the chain
 *: the input gamma output with frac fraction bits (drop low
 * bits of each fine node unused, rounded half up), inputs below COLOUR_PCM_LATCH_END read latch
 * table lt, the identity output gamma interpolated with the whole input and rounded half up to a
 * quarter code
 */
static unsigned int chain_qx(uint8_t t, uint8_t dial, unsigned int v, unsigned int frac,
			     unsigned int drop, uint8_t lt)
{
	unsigned int x = v * COLOUR_PIX8_SCALE;
	unsigned int i = x / COLOUR_IG_GRID_STEP;
	unsigned int f = x % COLOUR_IG_GRID_STEP;
	unsigned int q = COLOUR_IG_GRID_STEP * COLOUR_IG_SCALE_FINE;
	unsigned int a, b, s0, s1, y, n;

	a = (dial != 0u && i == 1u) ? dial : colour_ig_node(t, (uint8_t)i);
	b = (dial != 0u && i == 0u) ? dial : colour_ig_node(t, (uint8_t)(i + 1u));
	s0 = (i <= colour_ig_lo(t)) ? COLOUR_IG_SCALE_FINE :
	     (i <= colour_ig_hi(t)) ? COLOUR_IG_SCALE_MID :
				      1u;
	s1 = (i + 1u <= colour_ig_lo(t)) ? COLOUR_IG_SCALE_FINE :
	     (i + 1u <= colour_ig_hi(t)) ? COLOUR_IG_SCALE_MID :
					   1u;
	if (s0 == COLOUR_IG_SCALE_FINE)
		a = a >> drop << drop;
	if (s1 == COLOUR_IG_SCALE_FINE)
		b = b >> drop << drop;
	a = a * COLOUR_IG_SCALE_FINE / s0;
	b = b * COLOUR_IG_SCALE_FINE / s1;
	n = a * COLOUR_IG_GRID_STEP + (b - a) * f;
	y = ((n << frac) + q / 2u) / q; /* 1 / 2^frac codes */
	if (y < (COLOUR_PCM_LATCH_END << frac))
		return latch_q(lt, y, frac);
	return og_identity_q(y, frac);
}

/* chain_qx with no dial and the latch as never written (the zero latch) */
static unsigned int chain_q(uint8_t t, unsigned int v, unsigned int frac, unsigned int drop)
{
	return chain_qx(t, 0u, v, frac, drop, COLOUR_LATCH_ZERO);
}

/*
 * the latch layout of the spec rows against the IG-2b readouts: the
 * segments hold COLOUR_PCM_LATCH_NODES words up to COLOUR_PCM_LATCH_END; under the ramp latch
 * code 0 reads word 0, hramp_rgb code 1 with the bypass table word 58, with the fine2 table a
 * sixteenth of the way on to word 59 (the hand-over with 4 fraction bits; 3 bits with the lowest
 * fine bit dropped would read 3784), and the dial codes 1 and 2 the values decoded from the 13 dial
 * D CRCs
 */
static void test_latch_layout(void)
{
	static const struct {
		uint8_t dial;
		uint16_t code1, code2;
	} rd[] = {
		{ 0x10u, 960u, 1472u },  { 0x18u, 1216u, 1600u }, { 0x20u, 1472u, 1728u },
		{ 0x28u, 1536u, 1856u }, { 0x30u, 1600u, 1984u }, { 0x40u, 1728u, 2240u },
		{ 0x50u, 1856u, 2496u }, { 0x60u, 1984u, 2752u }, { 0x80u, 2240u, 3264u },
		{ 0xA0u, 2496u, 3392u }, { 0xC0u, 2752u, 3520u }, { 0xE0u, 3008u, 3648u },
		{ 0xFFu, 3264u, 3772u },
	};
	static const struct {
		uint8_t x;
		uint16_t q;
	} cc3[] = {
		{ 0u, 64u },   { 1u, 128u },  { 2u, 192u },  { 4u, 320u },
		{ 5u, 336u },  { 6u, 352u },  { 8u, 384u },  { 10u, 416u },
		{ 12u, 448u }, { 14u, 480u }, { 16u, 512u }, { 18u, 520u },
		{ 20u, 528u }, { 22u, 536u }, { 24u, 544u }, { 26u, 552u },
	};
	unsigned int k, words = 0u;
	uint8_t d;

	for (k = 0u; k < LATCH_SEGS; k++) {
		CHECK(seg_start[k + 1u] > seg_start[k]);
		CHECK((seg_start[k + 1u] - seg_start[k]) % seg_step[k] == 0u);
		words += (seg_start[k + 1u] - seg_start[k]) / seg_step[k];
	}
	EXPECT(words == COLOUR_PCM_LATCH_NODES, "latch words of the layout %u", words);
	/* the finest step is one position unit; the input gamma hands on 1/16 codes */
	CHECK(COLOUR_PCM_LATCH_SEG0_STEP == 1u);
	/* the matrix result reaches the latch at its finest step (matrix_og_in_step) */
	CHECK(COLOUR_MATRIX_OG_IN_STEP == 1u << COLOUR_PCM_LATCH_POS_FRAC_BITS);
	/*
	 * CC-3: ramp latch outputs read at matrix results x / 256 code,
	 * words 0 .. 4 a 1/256 code apart, 4 .. 7 a 1/64, then 1/16
	 */
	for (d = 0u; d < ARRAY_SIZE(cc3); d++)
		EXPECT(latch_q(COLOUR_LATCH_RAMP, cc3[d].x, COLOUR_PCM_LATCH_POS_FRAC_BITS) ==
			       cc3[d].q,
		       "latch at %u/256: %u, read %u", cc3[d].x,
		       latch_q(COLOUR_LATCH_RAMP, cc3[d].x, COLOUR_PCM_LATCH_POS_FRAC_BITS),
		       cc3[d].q);
	CHECK(COLOUR_IG_CHAIN_FRAC_BITS <= COLOUR_PCM_LATCH_POS_FRAC_BITS);
	CHECK(chain_qx(COLOUR_IG_IDENTITY, 0u, 0u, COLOUR_IG_CHAIN_FRAC_BITS, 0u,
		       COLOUR_LATCH_RAMP) == colour_latch_node(COLOUR_LATCH_RAMP, 0u));
	CHECK(chain_qx(COLOUR_IG_IDENTITY, 0u, 1u, COLOUR_IG_CHAIN_FRAC_BITS, 0u,
		       COLOUR_LATCH_RAMP) == 3776u);
	CHECK(colour_latch_node(COLOUR_LATCH_RAMP, 58u) == 3776u);
	CHECK(chain_qx(COLOUR_IG_FINE2, 0u, 1u, COLOUR_IG_CHAIN_FRAC_BITS, 0u, COLOUR_LATCH_RAMP) ==
	      3780u);
	CHECK(chain_qx(COLOUR_IG_FINE2, 0u, 1u, COLOUR_IG_CHAIN_FRAC_BITS - 1u, 1u,
		       COLOUR_LATCH_RAMP) == 3784u);
	for (d = 0u; d < ARRAY_SIZE(rd); d++) {
		unsigned int c1 = chain_qx(COLOUR_IG_IDENTITY, rd[d].dial, 1u,
					   COLOUR_IG_CHAIN_FRAC_BITS, 0u, COLOUR_LATCH_RAMP);
		unsigned int c2 = chain_qx(COLOUR_IG_IDENTITY, rd[d].dial, 2u,
					   COLOUR_IG_CHAIN_FRAC_BITS, 0u, COLOUR_LATCH_RAMP);

		EXPECT(c1 == rd[d].code1 && c2 == rd[d].code2, "dial %02X: %u %u, read %u %u",
		       rd[d].dial, c1, c2, rd[d].code1, rd[d].code2);
	}
	/* from code 4 (node 2) on the dial changes nothing: the SRAM serves the identity */
	for (d = 4u; d < COLOUR_PIX8_MAX; d++)
		CHECK(chain_qx(COLOUR_IG_IDENTITY, 0x10u, d, COLOUR_IG_CHAIN_FRAC_BITS, 0u,
			       COLOUR_LATCH_RAMP) == Q8(d));
}

static void test_pcm(void)
{
	uint8_t ch, t;
	unsigned int j, v;

	/* the latch ramp over an identity table that is on: the SRAM nodes stay, the stage off */
	model_reset();
	CHECK(colour_gamma_fill(COLOUR_ALL, COLOUR_TABLE_IDENTITY) == 1u);
	colour_gamma_on();
	CHECK(colour_gamma_is_on());
	settle();
	CHECK(colour_latch_fill(COLOUR_LATCH_RAMP) == 1u);
	settle();
	CHECK(outside == 0u && gamma_bytes == TABLE_BYTES && addr_bytes == 0u);
	EXPECT(latch_ptr == COLOUR_PCM_LATCH_NODES, "latch words %u", latch_ptr);
	CHECK(open_ctrl ==
	      (COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_ON | COLOR_GAMMA_CTRL_GAMMA_SRAM_LATCH_SEL_LATCH |
	       COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL));
	for (ch = 0u; ch < CHANNELS; ch++) {
		for (j = 0u; j < COLOUR_PCM_LATCH_NODES; j++)
			EXPECT(latch[ch][j] == (j + 1u) * COLOUR_PCM_LATCH_RAMP_STEP,
			       "ch %u latch %u: %04X", ch, j, latch[ch][j]);
		CHECK(latch[ch][COLOUR_PCM_LATCH_NODES] == UNWRITTEN);
		for (j = 0u; j < COLOUR_GAMMA_NODES; j++)
			CHECK(node_at(ch, (uint16_t)j) ==
			      stored(COLOUR_TABLE_IDENTITY, (uint16_t)j));
	}
	CHECK(colour_latch_node(COLOUR_LATCH_RAMP, COLOUR_PCM_LATCH_NODES - 1u) <=
	      COLOUR_GAMMA_NODE_MAX);
	/* the port closed, the SRAM selected again, the stage off (the caller turns it on) */
	CHECK(reg_mem[COLOR_GAMMA_CTRL_REG] == COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL);
	CHECK(!colour_gamma_is_on());
	/* the zero latch over the ramp */
	CHECK(colour_latch_fill(COLOUR_LATCH_ZERO) == 1u);
	settle();
	for (ch = 0u; ch < CHANNELS; ch++)
		for (j = 0u; j < COLOUR_PCM_LATCH_NODES; j++)
			CHECK(latch[ch][j] == 0u);
	/* refusal: nothing written, the stage left on */
	model_reset();
	colour_gamma_on();
	settle();
	CHECK(colour_latch_fill(COLOUR_LATCHES) == 0u);
	settle();
	CHECK(latch_ptr == 0u && latch[0][0] == UNWRITTEN && colour_gamma_is_on());
	/* the PCM mode bit: cleared and set, every other bit kept */
	model_reset();
	reg_mem[COLOR_IG_CTRL_REG] |= COLOR_IG_CTRL_IG_ENABLE_ON;
	colour_pcm_mode(0u);
	CHECK(reg_mem[COLOR_IG_CTRL_REG] == COLOR_IG_CTRL_IG_ENABLE_ON);
	colour_pcm_mode(1u);
	CHECK(reg_mem[COLOR_IG_CTRL_REG] ==
	      (COLOR_IG_CTRL_IG_ENABLE_ON | COLOR_IG_CTRL_PCM_MODE_ON));
	/*
	 * the chain of the spec rows reproduces the IG-2a readings it rests on: code 1 reads the
	 * zero latch, code 2 (input 32 on node 1) the SRAM; the identity tables come out exact
	 */
	for (t = 0u; t < COLOUR_IG_TABLES; t++)
		CHECK(chain_q(t, 1u, COLOUR_IG_CHAIN_FRAC_BITS, 0u) == 0u);
	for (v = 2u; v < COLOUR_PIX8_MAX; v++)
		CHECK(chain_q(COLOUR_IG_IDENTITY, v, COLOUR_IG_CHAIN_FRAC_BITS, 0u) == Q8(v));
	/*
	 * the fine2 table separates the two readings at code 15 only (node 7 + an
	 * eighth, half-way to node 8): 4 fraction bits with every fine bit 960, 3 with the lowest
	 * fine bit dropped 961 quarter codes
	 */
	CHECK(chain_q(COLOUR_IG_FINE2, 15u, COLOUR_IG_CHAIN_FRAC_BITS, 0u) == 960u);
	CHECK(chain_q(COLOUR_IG_FINE2, 15u, COLOUR_IG_CHAIN_FRAC_BITS - 1u, 1u) == 961u);
	for (v = 2u; v < COLOUR_PIX8_MAX; v++)
		EXPECT((v == 15u) ==
			       (chain_q(COLOUR_IG_FINE2, v, COLOUR_IG_CHAIN_FRAC_BITS, 0u) !=
				chain_q(COLOUR_IG_FINE2, v, COLOUR_IG_CHAIN_FRAC_BITS - 1u, 1u)),
		       "fine2 code %u", v);
}

/*
 * the latch end tables (OF-PCM-LATCH, bench step IG-2d): under the ramp latch codes 0 .. 15 meet
 * latch words 58 .. 73 exactly (the latch end table) or half-way to the next word (the half
 * table); code 15 of the half table sits half-way from word 73 to the first input the table SRAM
 * serves (the curve runs on to the identity SRAM node there, through the
 * ramp latch and the zero latch alike); code 16 reads the SRAM
 */
static void test_latch_end(void)
{
	uint8_t v;
	unsigned int w, wn;

	CHECK(colour_ig_node(COLOUR_IG_LATCH_END, 0u) == COLOUR_IG_LATCH_END_FINE0);
	CHECK(colour_ig_node(COLOUR_IG_LATCH_END, COLOUR_IG_BYPASS_LO) ==
	      COLOUR_IG_LATCH_END_FINE0 + COLOUR_IG_BYPASS_LO * COLOUR_IG_LATCH_END_STEP);
	CHECK(colour_ig_node(COLOUR_IG_LATCH_END, COLOUR_IG_BYPASS_LO + 1u) ==
	      COLOUR_IG_LATCH_END_MID);
	CHECK(colour_ig_node(COLOUR_IG_LATCH_ENDH, 0u) ==
	      COLOUR_IG_LATCH_END_FINE0 + COLOUR_IG_LATCH_ENDH_ADD);
	CHECK(colour_ig_node(COLOUR_IG_LATCH_ENDH, COLOUR_IG_BYPASS_LO + 1u) ==
	      COLOUR_IG_LATCH_END_MID + COLOUR_IG_LATCH_ENDH_MID_ADD);
	for (v = COLOUR_IG_BYPASS_LO + 2u; v <= COLOUR_IG_NODES; v++)
		CHECK(colour_ig_node(COLOUR_IG_LATCH_END, v) ==
			      colour_ig_node(COLOUR_IG_IDENTITY, v) &&
		      colour_ig_node(COLOUR_IG_LATCH_ENDH, v) ==
			      colour_ig_node(COLOUR_IG_IDENTITY, v));
	/* every fine node a whole quarter code: nothing below the quarter view of the D CRC */
	for (v = 0u; v <= COLOUR_IG_BYPASS_LO; v++)
		CHECK(((colour_ig_node(COLOUR_IG_LATCH_END, v) |
			colour_ig_node(COLOUR_IG_LATCH_ENDH, v)) %
		       (COLOUR_IG_SCALE_FINE / COLOUR_IG_SCALE_MID)) == 0u);
	for (v = 0u; v < 16u; v++) {
		w = colour_latch_node(COLOUR_LATCH_RAMP, (uint8_t)(58u + v));
		wn = (v < 15u) ? colour_latch_node(COLOUR_LATCH_RAMP, (uint8_t)(59u + v)) :
				 og_identity_q(COLOUR_PCM_LATCH_END, 0u);
		EXPECT(chain_qx(COLOUR_IG_LATCH_END, 0u, v, COLOUR_IG_CHAIN_FRAC_BITS, 0u,
				COLOUR_LATCH_RAMP) == w,
		       "latch end code %u: %u, word %u", v,
		       chain_qx(COLOUR_IG_LATCH_END, 0u, v, COLOUR_IG_CHAIN_FRAC_BITS, 0u,
				COLOUR_LATCH_RAMP),
		       58u + v);
		EXPECT(chain_qx(COLOUR_IG_LATCH_ENDH, 0u, v, COLOUR_IG_CHAIN_FRAC_BITS, 0u,
				COLOUR_LATCH_RAMP) == (w + wn + 1u) / 2u,
		       "half latch end code %u: %u", v,
		       chain_qx(COLOUR_IG_LATCH_ENDH, 0u, v, COLOUR_IG_CHAIN_FRAC_BITS, 0u,
				COLOUR_LATCH_RAMP));
	}
	CHECK(chain_qx(COLOUR_IG_LATCH_ENDH, 0u, 15u, COLOUR_IG_CHAIN_FRAC_BITS, 0u,
		       COLOUR_LATCH_RAMP) == 2432u);
	CHECK(chain_qx(COLOUR_IG_LATCH_ENDH, 0u, 15u, COLOUR_IG_CHAIN_FRAC_BITS, 0u,
		       COLOUR_LATCH_ZERO) == 64u);
	CHECK(chain_qx(COLOUR_IG_LATCH_ENDH, 0u, 14u, COLOUR_IG_CHAIN_FRAC_BITS, 0u,
		       COLOUR_LATCH_ZERO) == 0u);
	CHECK(chain_qx(COLOUR_IG_LATCH_END, 0u, 16u, COLOUR_IG_CHAIN_FRAC_BITS, 0u,
		       COLOUR_LATCH_RAMP) == Q8(2u));
}

/*
 * the port streams of the twelve matrix proof tables and their scales must equal
 * the bytes of the independent desk model (the private bench tree colour matrix_design.py --bytes;
 * the bench reading: 12-bit two's complement, sign in bit 0 of the high byte, bits 2:0 in its bits
 * 7:5, bits 10:3 in the low byte; offsets 13-bit two's complement whole codes)
 */
static const struct {
	uint8_t prec; /* srgb_preci field: 0 s0.11, 1 s1.10, 2 s2.9, 3 s0.011 */
	uint8_t b[24];
} mx_vec[] = {
	/* test vector, one table per entry: srgb_preci field, then the 24 port bytes */
	/* clang-format off */
	/* zero */
	{0, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
	/* swap_rb */
	{1, {0x01, 0x80, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	    0x00, 0x80, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
	/* half */
	{0, {0x01, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00,
	    0x00, 0x00, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
	/* minus1 */
	{0, {0xE1, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xE1, 0xFF, 0x00, 0x00,
	    0x00, 0x00, 0x00, 0x00, 0xE1, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
	/* plus1 */
	{0, {0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00,
	    0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
	/* pair */
	{0, {0x20, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x20, 0x00,
	    0x20, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
	/* g_half_r */
	{0, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00,
	    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
	/* g_minus_r */
	{0, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
	    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
	/* double */
	{2, {0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00,
	    0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
	/* prec0 */
	{3, {0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00,
	    0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
	/* ofs_r */
	{0, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00}},
	/* ofs_g_neg */
	{0, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0x00, 0x00, 0x00}},
	/* clang-format on */
};

/*
 * the bench reading of the stage (spec/colour/pipe.tsv matrix_*): one
 * channel row of the 12-bit inputs x through the loaded stream: x + the sum c x 2^s / 4096, each
 * product cut to 1 / COLOUR_MATRIX_IG_PROD_STEP, rounded half up + the
 * offset (13-bit two's complement whole codes), clamped to 0 .. 4095
 */
static long mx_out(const uint8_t *b, uint8_t prec, uint8_t row, const long *x)
{
	static const uint8_t shift[4] = { 1u, 2u, 3u, 0u };
	const long cut = 4096L / COLOUR_MATRIX_IG_PROD_STEP;
	long sum = 0, y, d, c;
	uint16_t raw, w;
	uint8_t j, k;

	for (j = 0u; j < CHANNELS; j++) {
		k = (uint8_t)(2u * (3u * row + j));
		raw = (uint16_t)(((b[k] & 1u) << 11) | (b[k + 1u] << 3) | (b[k] >> 5));
		c = (raw & 0x800u) ? (long)raw - 4096 : (long)raw;
		c *= x[j] * (1L << shift[prec]);
		sum += c >= 0 ? c / cut * cut : -((-c + cut - 1) / cut * cut);
	}
	sum += 2048;
	d = sum >= 0 ? sum / 4096 : -((-sum + 4095) / 4096); /* floor */
	w = (uint16_t)(((b[18u + 2u * row] << 8) | b[19u + 2u * row]) & 0x1FFFu);
	y = x[row] + d + ((w & 0x1000u) ? (long)w - 0x2000 : (long)w);
	return y < 0 ? 0 : (y > 4095 ? 4095 : y);
}

/*
 * BL-255: the load and the use apart: colour_matrix_load() leaves the stage, its scale and the
 * apply flag as they are; colour_matrix_commit() writes the scale and the flag, colour_matrix_on()
 * the enable
 */
static void test_matrix_split(void)
{
	uint8_t t = COLOUR_MATRIX_PRESET;

	model_reset();
	reg_mem[COLOR_MATRIX_SCALE_REG] = COLOR_MATRIX_SCALE_SRGB_PRECI_S0_011;
	CHECK(colour_matrix_load(t) == 1u);
	settle();
	CHECK(mx_resets == 1u && mx_outside == 0u && mx_ptr == MX_BYTES);
	CHECK(mx_apply_ptr < 0);
	CHECK(!(reg_mem[COLOR_PROC_CTRL_REG] & COLOR_PROC_CTRL_SRGB_ENABLE_MASK));
	CHECK(reg_mem[COLOR_MATRIX_SCALE_REG] == COLOR_MATRIX_SCALE_SRGB_PRECI_S0_011);
	/* the clock with the load */
	CHECK(REG_VGET(CLK_DCLK_GATE1_SRGB_CLKEN, reg_mem[CLK_DCLK_GATE1_REG]) == 1u);
	colour_matrix_commit(t);
	settle();
	CHECK(mx_apply_ptr == (int)MX_BYTES && mx_outside == 0u);
	CHECK(mx_apply_prec ==
	      (uint8_t)(colour_matrix_scale(t) >> COLOR_MATRIX_SCALE_SRGB_PRECI_SHIFT));
	CHECK(colour_matrix_is_on() == 0u);
	colour_matrix_on();
	CHECK(colour_matrix_is_on() == 1u);
	CHECK(reg_mem[COLOR_PROC_CTRL_REG] & COLOR_PROC_CTRL_SRGB_ENABLE_MASK);
	CHECK(mx_resets == 1u); /* no second port reset */
	/* the input gamma enable as colour_ig_is_on() reads it */
	colour_ig_off();
	CHECK(colour_ig_is_on() == 0u);
	colour_ig_on();
	CHECK(colour_ig_is_on() == 1u);
	colour_ig_off();
	/* refusals write nothing, as colour_matrix_fill() */
	model_reset();
	CHECK(colour_matrix_load(COLOUR_MATRIXES) == 0u);
	settle();
	CHECK(mx_ptr == 0u && mx_resets == 0u);
}

static void test_matrix(void)
{
	static const uint8_t lv[] = { 0u, 1u, 63u, 64u, 127u, 128u, 191u, 200u, 255u };
	uint8_t t, i, r, g, b;
	long x[3], o[3];

	CHECK(ARRAY_SIZE(mx_vec) == COLOUR_MATRIX_PRESET);
	CHECK(sizeof(mx_vec[0].b) == MX_BYTES);
	for (t = 0u; t < COLOUR_MATRIX_PRESET; t++) {
		model_reset();
		/* the gain and offset stage bits are kept */
		reg_mem[COLOR_PROC_CTRL_REG] = COLOR_PROC_CTRL_CTS_ENABLE_ON |
					       COLOR_PROC_CTRL_BRI_ENABLE_ON;
		reg_mem[COLOR_MATRIX_SCALE_REG] = COLOR_MATRIX_SCALE_SRGB_PRECI_S0_011 |
						  REG_VPUT(COLOR_MATRIX_SCALE_DUMMY, 5u);
		CHECK(colour_matrix_fill(t) == 1u);
		settle();
		EXPECT(mx_resets == 1u && mx_outside == 0u,
		       "matrix table %u: one reset, no stray byte", t);
		EXPECT(mx_apply_ptr == (int)MX_BYTES,
		       "matrix table %u: %d bytes before the apply flag", t, mx_apply_ptr);
		EXPECT(memcmp(mx_mem, mx_vec[t].b, MX_BYTES) == 0, "matrix table %u: stream", t);
		EXPECT(mx_apply_prec == mx_vec[t].prec,
		       "matrix table %u: scale %u at the apply flag", t, mx_apply_prec);
		CHECK(REG_VGET(COLOR_MATRIX_SCALE_DUMMY, reg_mem[COLOR_MATRIX_SCALE_REG]) ==
		      5u); /* kept */
		CHECK(reg_mem[COLOR_PROC_CTRL_REG] & COLOR_PROC_CTRL_SRGB_ENABLE_MASK);
		CHECK((reg_mem[COLOR_PROC_CTRL_REG] &
		       (COLOR_PROC_CTRL_CTS_ENABLE_MASK | COLOR_PROC_CTRL_BRI_ENABLE_MASK)) ==
		      (COLOR_PROC_CTRL_CTS_ENABLE_ON | COLOR_PROC_CTRL_BRI_ENABLE_ON));
		CHECK(!(reg_mem[COLOR_PROC_CTRL_REG] & COLOR_PROC_CTRL_SRGB_COEF_WR_ENABLE_MASK));
		/* the clock first */
		CHECK(REG_VGET(CLK_DCLK_GATE1_SRGB_CLKEN, mx_clk_at_on) == 1u);
		colour_matrix_off();
		CHECK(!(reg_mem[COLOR_PROC_CTRL_REG] & COLOR_PROC_CTRL_SRGB_ENABLE_MASK));
		CHECK(reg_mem[COLOR_PROC_CTRL_REG] & COLOR_PROC_CTRL_CTS_ENABLE_MASK);
	}
	/* refusals: an unknown table, a port reset that never clears: nothing in the port */
	model_reset();
	CHECK(colour_matrix_fill(COLOUR_MATRIXES) == 0u);
	settle();
	CHECK(mx_ptr == 0u && mx_outside == 0u && mx_resets == 0u);
	CHECK(!(reg_mem[COLOR_PROC_CTRL_REG] & COLOR_PROC_CTRL_SRGB_ENABLE_MASK));
	model_reset();
	mx_stuck = true;
	CHECK(colour_matrix_fill(COLOUR_MATRIX_HALF) == 0u);
	settle();
	CHECK(mx_ptr == 0u && mx_outside == 0u);
	CHECK(!(reg_mem[COLOR_PROC_CTRL_REG] & COLOR_PROC_CTRL_SRGB_ENABLE_MASK));
	CHECK(mx_apply_ptr < 0);
	/* the poll reads the reset bit exactly COLOUR_MATRIX_RESET_READS times (+1: settle()) */
	EXPECT(mx_reads == COLOUR_MATRIX_RESET_READS + 1u, "matrix port reset reads %u", mx_reads);

	/* the effect each table is named for, bench reading, on 8-bit levels (x = 16 v) */
	for (i = 0u; i < ARRAY_SIZE(lv) * ARRAY_SIZE(lv); i++) {
		r = lv[i % ARRAY_SIZE(lv)];
		g = lv[i / ARRAY_SIZE(lv)];
		b = lv[(i * 7u) % ARRAY_SIZE(lv)];
		x[0] = 16L * r;
		x[1] = 16L * g;
		x[2] = 16L * b;
#define OUT(T)                                                            \
	do {                                                              \
		for (t = 0u; t < CHANNELS; t++)                           \
			o[t] = mx_out(mx_vec[T].b, mx_vec[T].prec, t, x); \
	} while (0)
		OUT(COLOUR_MATRIX_ZERO);
		CHECK(o[0] == x[0] && o[1] == x[1] && o[2] == x[2]);
		OUT(COLOUR_MATRIX_SWAP_RB);
		CHECK(o[0] == x[2] && o[1] == x[1] && o[2] == x[0]);
		OUT(COLOUR_MATRIX_HALF);
		CHECK(o[0] == x[0] / 2 && o[1] == x[1] / 2 && o[2] == x[2] / 2);
		OUT(COLOUR_MATRIX_MINUS1);
		/* -v / 128 rounded half up */
		CHECK(o[0] == x[0] - (r + 63) / 128 && o[2] == x[2] - (b + 63) / 128);
		OUT(COLOUR_MATRIX_PLUS1);
		CHECK(o[0] == x[0] + (r + 64) / 128 && o[1] == x[1] + (g + 64) / 128);
		OUT(COLOUR_MATRIX_PAIR);
		CHECK(o[0] == x[0] + (r + g + 64) / 128 && o[2] == x[2] + (b + r + 64) / 128);
		OUT(COLOUR_MATRIX_G_HALF_R);
		CHECK(o[0] == x[0] && o[1] == (x[1] + x[0] / 2 > 4095 ? 4095 : x[1] + x[0] / 2));
		OUT(COLOUR_MATRIX_G_MINUS_R);
		CHECK(o[1] == (x[1] > x[0] ? x[1] - x[0] : 0) && o[2] == x[2]);
		OUT(COLOUR_MATRIX_DOUBLE);
		CHECK(o[0] == (2 * x[0] > 4095 ? 4095 : 2 * x[0]));
		OUT(COLOUR_MATRIX_SHIFT0);
		CHECK(o[1] == (x[1] + x[1] / 4 > 4095 ? 4095 : x[1] + x[1] / 4));
		OUT(COLOUR_MATRIX_OFS_R);
		CHECK(o[0] == (x[0] + 256 > 4095 ? 4095 : x[0] + 256) && o[1] == x[1]);
		OUT(COLOUR_MATRIX_OFS_G_NEG);
		CHECK(o[1] == (x[1] < 3840 ? 0 : x[1] - 3840) && o[0] == x[0]);
#undef OUT
	}
}

/*
 * design:colour "Preset matrices": each preset loads the port bytes and the scale the generator
 * computed (tools/gen_colour_matrices.py, spec/colour/matrices.tsv) in the load of the proof
 * tables; the codes of a row sum to 0, so every grey passes unchanged under the bench reading
 * of the stage; the vector pixels come out as the generator computed them
 */
static void test_matrix_presets(void)
{
	uint8_t k, t, j, m, prec;
	long x[3], o, sum;
	unsigned int v;

	CHECK(MTX_VEC_PRESETS - COLOUR_MATRIX_PRESETS == 0u);
	CHECK(MTX_VEC_BYTES - MX_BYTES == 0u);
	CHECK(COLOUR_MATRIXES - COLOUR_MATRIX_PRESET - COLOUR_MATRIX_PRESETS == 0u);
	for (k = 0u; k < COLOUR_MATRIX_PRESETS; k++) {
		t = (uint8_t)(COLOUR_MATRIX_PRESET + k);
		model_reset();
		CHECK(colour_matrix_fill(t) == 1u);
		settle();
		EXPECT(mx_resets == 1u && mx_outside == 0u && mx_apply_ptr == (int)MX_BYTES,
		       "preset %u: one reset, every byte before the apply flag", k);
		EXPECT(memcmp(mx_mem, mtx_vec_bytes[k], MX_BYTES) == 0, "preset %u: stream", k);
		prec = (uint8_t)(colour_matrix_preset_scale[k] >>
				 COLOR_MATRIX_SCALE_SRGB_PRECI_SHIFT);
		EXPECT(mx_apply_prec == prec, "preset %u: scale %u", k, mx_apply_prec);
		CHECK(colour_matrix_scale(t) == colour_matrix_preset_scale[k]);
		CHECK(reg_mem[COLOR_PROC_CTRL_REG] & COLOR_PROC_CTRL_SRGB_ENABLE_MASK);
		for (j = 0u; j < CHANNELS; j++) {
			sum = 0;
			for (m = 0u; m < CHANNELS; m++) {
				v = colour_matrix_coef(t, j, m);
				sum += (v & 0x8000u) ? (long)v - 0x10000L : (long)v;
			}
			EXPECT(sum == 0, "preset %u row %u: codes sum to %ld", k, j, sum);
			CHECK(colour_matrix_ofs(t, j) == 0u);
		}
		for (v = 0u; v < 4096u; v++) {
			for (j = 0u; j < CHANNELS; j++)
				x[j] = (long)v;
			for (j = 0u; j < CHANNELS; j++) {
				o = mx_out(mx_mem, mx_apply_prec, j, x);
				if (o != (long)v)
					break;
			}
			if (j < CHANNELS)
				break;
		}
		EXPECT(v == 4096u, "preset %u: grey %u changed", k, v);
		for (v = 0u; v < MTX_VEC_PIXELS; v++) {
			for (j = 0u; j < CHANNELS; j++)
				x[j] = mtx_vec_pixel[v][j];
			for (j = 0u; j < CHANNELS; j++) {
				o = mx_out(mx_mem, mx_apply_prec, j, x);
				EXPECT(o == (long)mtx_vec_out[k][v][j],
				       "preset %u pix %u ch %u: %ld", k, v, j, o);
			}
		}
	}
	/* past the last preset: refused, nothing in the port */
	model_reset();
	CHECK(colour_matrix_fill(COLOUR_MATRIXES) == 0u);
	settle();
	CHECK(mx_ptr == 0u && mx_resets == 0u);
	CHECK(colour_matrix_coef(COLOUR_MATRIXES, 0u, 0u) == 0u);
}

static void pg_track_clear(void)
{
	model_reset();
	pg_calls = 0u;
	pg_on_at = 0u;
	memset(pg_last, 0, sizeof(pg_last));
}

static void test_pattern_gen(void)
{
	uint8_t p, k;

	CHECK(ARRAY_SIZE(pg_vec) == COLOUR_PGS);
	for (p = 0u; p < COLOUR_PGS; p++) {
		pg_track_clear();
		/* the reset values of the two shared start registers and the steps */
		reg_mem[COLOR_DPG_INIT_MID_REG] = 0x15u;
		reg_mem[COLOR_DPG_PSTEP_REG] = 1u;
		reg_mem[COLOR_DPG_LSTEP_REG] = 1u;
		CHECK(colour_pg_fill(p) == 1u);
		(void)host_reg8(0u); /* one more access: the model sees the last write */
		EXPECT(memcmp(&reg_mem[COLOR_DPG_R_CTRL_REG], pg_vec[p], PG_REGS) == 0,
		       "pattern %u: registers", p);
		for (k = 1u; k < PG_REGS; k++)
			EXPECT(pg_last[k] != 0u && pg_last[k] < pg_on_at,
			       "pattern %u: register %u written before the enable bit", p, k);
		CHECK(reg_mem[COLOR_DPG_PSTEP_REG] != 0u && reg_mem[COLOR_DPG_LSTEP_REG] != 0u);
	}
	pg_track_clear();
	CHECK(colour_pg_fill(COLOUR_PGS) == 0u);
	CHECK(pg_calls == 0u);
	/* off: the enable bit only */
	reg_mem[COLOR_DPG_R_CTRL_REG] = 0x91u;
	colour_pg_off();
	CHECK(reg_mem[COLOR_DPG_R_CTRL_REG] == 0x11u);
}

static void test_pattern_level(void)
{
	pg_track_clear();
	CHECK(colour_pg_fill(COLOUR_PG_MIX) == 1u);
	colour_pg_level(COLOUR_GREEN, 0x123u);
	(void)host_reg8(0u);
	/* green solid at 0x123: bits 11:4 0x12, 3:2 00, 1:0 11; red keeps its ramp, blue its grey
	 */
	CHECK(reg_mem[COLOR_DPG_G_CTRL_REG] == 0u);
	CHECK(reg_mem[COLOR_DPG_G_INIT_REG] == 0x12u);
	CHECK(reg_mem[COLOR_DPG_R_CTRL_REG] == pg_vec[COLOUR_PG_MIX][0]);
	CHECK(reg_mem[COLOR_DPG_B_INIT_REG] == pg_vec[COLOUR_PG_MIX][5]);
	CHECK((reg_mem[COLOR_DPG_INIT_MID_REG] & COLOR_DPG_INIT_MID_PG_G_INIT_MASK) == 0u);
	CHECK((reg_mem[COLOR_DPG_INIT_MID_REG] & ~COLOR_DPG_INIT_MID_PG_G_INIT_MASK & 0xFFu) ==
	      (pg_vec[COLOUR_PG_MIX][12] & ~COLOR_DPG_INIT_MID_PG_G_INIT_MASK & 0xFFu));
	CHECK((reg_mem[COLOR_DPG_INIT_LO_REG] & COLOR_DPG_INIT_LO_PG_G_INIT_MASK) == 0x0Cu);
	CHECK(reg_mem[COLOR_DPG_INIT_LO_REG] & COLOR_DPG_INIT_LO_BIT_NUM_MASK);
	/* from the off state: the enable bit set, the pattern mode, the channel bits of red cleared
	 */
	pg_track_clear();
	reg_mem[COLOR_DPG_R_CTRL_REG] = 0x55u;
	reg_mem[COLOR_DPG_INIT_MID_REG] = 0x15u;
	colour_pg_level(COLOUR_RED, 0xFF0u);
	(void)host_reg8(0u);
	CHECK(reg_mem[COLOR_DPG_R_CTRL_REG] == 0x80u);
	CHECK(reg_mem[COLOR_DPG_R_INIT_REG] == 0xFFu);
	CHECK(reg_mem[COLOR_DPG_INIT_MID_REG] == 0x05u); /* red 00, green and blue keep 01 */
	pg_track_clear();
	colour_pg_level(COLOUR_ALL, 0x800u);
	CHECK(pg_calls == 0u);
}

/*
 * the port bytes of the sRGB matrix, computed apart from the generator: coefficients minus the
 * identity in 1/4096, 37 -48 11, 35 -266 40, 16 34 -769
 */
static const int srgb_want[9] = { 37, -48, 11, 35, -266, 40, 16, 34, -769 };

/* the colour preset sRGB (ip/colour/srgb.c): the load with the stages off, then the enables */
/* ip/colour/contrast.c is not in this test: its white, set by hand */
uint8_t XDATA colour_user[COLOUR_USER_VALUES];
struct colour_white XDATA colour_white;

/* the matrix stage for @form with a picture shown, up to the state that is no MORE; the work arena
 * holds rubbish before
 */
static uint8_t matrix_prepare(uint8_t form, uint8_t poison)
{
	uint8_t s, n = 0u;

	if (colour_sathue_plan(form, true)) {
		/* other tables: a picture without the matrix first, whose gains have the white */
		CHECK(colour_matrix_is_on() && colour_white.in_matrix == 0u);
		CHECK(colour_sathue_prepare() == COLOUR_MATRIX_READY);
		colour_sathue_set();
		settle();
		CHECK(!colour_matrix_is_on());
		CHECK(!colour_sathue_plan(form, true));
	}
	do {
		memset(&work_arena, poison, sizeof(work_arena));
		s = colour_sathue_prepare();
		(void)colour_sathue_plan(form, true);
	} while (s == COLOUR_MATRIX_MORE && ++n < 4u);
	CHECK(n == 0u || n == 1u || n == 3u);
	settle();
	return s;
}

/* the stages of a form on or off, as svc/svc_disp_pic.c does */
static void stages_set(uint8_t form)
{
	CHECK(matrix_prepare(form, 0xA5u) == COLOUR_MATRIX_READY);
	colour_srgb_set(form);
	colour_sathue_set();
	settle();
}

/* every part of the sRGB load; the count of calls that left more to do */
static unsigned int srgb_load_all(void)
{
	unsigned int n = 0u;

	while (colour_srgb_load(COLOUR_TABLES_CHAIN, false) == COLOUR_LOAD_MORE)
		n++;
	return n;
}

/* the light law of a gamma choice: 2.0, 2.4 (tables alone), sRGB; 2.0, 2.2, 2.4 (the chain) */
static double law(double g, double e)
{
	if (g != 0.0)
		return pow(e, g);
	return e <= 0.04045 ? e / 12.92 : pow((e + 0.055) / 1.055, 2.4);
}

/* the tables of the gamma choices, against the law itself */
static void test_gamma_choices(void)
{
	static const double alone[COLOUR_TABLES_ALONE] = { 2.0, 2.4, 0.0 };
	uint8_t ch, f, i;
	uint8_t cuts[3];
	uint16_t k;
	unsigned int n;
	double want;

	for (f = 0u; f < COLOUR_TABLES_ALONE; f++) {
		model_reset();
		srgb_at = SRGB_OFF;
		n = 1u;
		while (colour_srgb_load((uint8_t)(COLOUR_TABLES_LOW + f), false) ==
		       COLOUR_LOAD_MORE)
			n++;
		settle();
		CHECK(n == gamma_vec_parts[f] && gamma_bytes == TABLE_BYTES && outside == 0u);
		CHECK(latch_ptr == 0u && ig_opens == 0u && mx_ptr == 0u);
		CHECK(!colour_gamma_is_on());
		for (ch = 0u; ch < CHANNELS; ch++)
			CHECK(nodes_fnv(ch) == gamma_vec_fnv[f] &&
			      node_at(ch, 512u) == gamma_vec_node512[f]);
		for (k = 0u; k < COLOUR_GAMMA_NODES; k++) {
			want = k >= 1020u ? 16320.0 :
					    16320.0 * pow(law(alone[f], k / 1020.0), 1.0 / 2.2);
			CHECK(fabs(node_at(COLOUR_RED, k) - want) <= 4.0);
		}
		CHECK(node_at(COLOUR_RED, 0u) == 0u && node_at(COLOUR_RED, 1020u) == 16320u);
		colour_srgb_set(COLOUR_TABLES_CHAIN); /* not these tables */
		CHECK(!colour_gamma_is_on());
		colour_srgb_set((uint8_t)(COLOUR_TABLES_LOW + f));
		settle();
		CHECK(colour_gamma_is_on() && !colour_ig_is_on() && !colour_matrix_is_on());
		/* in use: other tables are refused, nothing is written */
		CHECK(colour_srgb_load(COLOUR_TABLES_CHAIN, false) == COLOUR_LOAD_CLEAR);
		CHECK(gamma_bytes == TABLE_BYTES && colour_gamma_is_on());
		colour_srgb_set(COLOUR_TABLES_NONE);
		CHECK(!colour_gamma_is_on());
		/* white behind the table: the cut in codes the preset asks for */
		for (n = 0u; n < 256u; n++) {
			cuts[0] = (uint8_t)n;
			cuts[1] = 0u;
			cuts[2] = (uint8_t)(255u - n);
			colour_gamma_cuts(cuts, (uint8_t)(COLOUR_TABLES_LOW + f));
			CHECK(cuts[1] == 0u);
			/* the nearest gain step: half a step off at most; 255 is the last one */
			want = 1.0 - n / 256.0;
			CHECK(cuts[0] == 255u || pow(law(alone[f], 1.0 - (cuts[0] + 0.51) / 256.0),
						     1.0 / 2.2) <= want);
			CHECK(pow(law(alone[f], 1.0 - fmax(cuts[0] - 0.51, 0.0) / 256.0),
				  1.0 / 2.2) >= want);
		}
	}
	cuts[0] = 100u;
	colour_gamma_cuts(cuts, COLOUR_TABLES_NONE);
	colour_gamma_cuts(cuts, COLOUR_TABLES_CHAIN_LOW);
	CHECK(cuts[0] == 100u);
	/* the chain with another law: its input gamma, the same output gamma */
	for (f = COLOUR_TABLES_CHAIN; f < COLOUR_TABLES_HDR; f++) {
		model_reset();
		i = (uint8_t)(f - COLOUR_TABLES_CHAIN);
		/* a part of another form is dropped */
		CHECK(colour_srgb_load(COLOUR_TABLES_HIGH, false) == COLOUR_LOAD_MORE);
		while (colour_srgb_load(f, false) == COLOUR_LOAD_MORE)
			;
		settle();
		CHECK(bytes_fnv(ig_mem, SRGB_IG_STREAM) == srgb_vec_ig_fnv[i]);
		CHECK(reg_mem[COLOR_IG_LO_R_REG] == srgb_vec_ig_last[i][0] &&
		      reg_mem[COLOR_IG_HI_R_REG] == srgb_vec_ig_last[i][1]);
		CHECK(nodes_fnv(COLOUR_GREEN) == SRGB_VEC_NODE_FNV);
		stages_set(f);
		CHECK(colour_gamma_is_on() && colour_ig_is_on() && colour_matrix_is_on());
		stages_set(COLOUR_TABLES_NONE);
		CHECK(!colour_gamma_is_on() && !colour_ig_is_on() && !colour_matrix_is_on());
	}
}

/* a host value of a test curve for channel @ch, point @i */
static uint16_t cal_value(uint8_t t, uint8_t ch, unsigned int i)
{
	static const double g[CHANNELS] = { 2.25, 2.18, 2.12 };
	static const double top[CHANNELS] = { 1.0, 0.95, 0.88 };

	if (t == 0u)
		return (uint16_t)(257u * i);
	if (t == 1u)
		return (uint16_t)(65535u - 257u * i);
	if (t == 2u) /* up and down over the whole range */
		return (i ^ ch) & 1u ? 0xFFFFu : 0u;
	return (uint16_t)(top[ch] * pow(law(0.0, i / 255.0), 1.0 / g[ch]) * 65535.0 + 0.5);
}

/* the stored calibration table: every node against whole-number arithmetic of its own */
static void test_calibrated(void)
{
	uint8_t p[COLOUR_CAL_PART_POINTS * 2u];
	uint8_t cuts[3] = { 9u, 9u, 9u };
	uint8_t t, ch, r;
	uint32_t a, b;
	unsigned int i, k, part;

	for (t = 0u; t < 4u; t++) {
		model_reset();
		srgb_at = SRGB_OFF;
		for (part = 0u; part < CHANNELS * COLOUR_CAL_PARTS; part++) {
			CHECK(colour_srgb_load(COLOUR_TABLES_CAL_A, part & 1u) ==
			      COLOUR_LOAD_POINTS + part);
			colour_srgb_set(COLOUR_TABLES_CAL_A); /* half loaded: stays off */
			for (i = 0u; i < COLOUR_CAL_PART_POINTS; i++) {
				k = cal_value(t, (uint8_t)(part / COLOUR_CAL_PARTS),
					      part % COLOUR_CAL_PARTS * COLOUR_CAL_PART_POINTS + i);
				p[2u * i] = (uint8_t)(k >> 8);
				p[2u * i + 1u] = (uint8_t)k;
			}
			r = colour_srgb_points(p);
			CHECK(r == (part == CHANNELS * COLOUR_CAL_PARTS - 1u ? COLOUR_LOAD_READY :
									       COLOUR_LOAD_MORE));
			CHECK(!colour_gamma_is_on());
		}
		settle();
		CHECK(gamma_bytes == CHANNELS * TABLE_BYTES && outside == 0u);
		CHECK(latch_ptr == 0u && ig_opens == 0u && mx_ptr == 0u);
		for (ch = 0u; ch < CHANNELS; ch++) {
			for (k = 0u; k < COLOUR_GAMMA_NODES; k++) {
				a = cal_value(t, ch, k / 4u < 255u ? k / 4u : 255u);
				b = cal_value(t, ch, k / 4u < 255u ? k / 4u + 1u : 255u);
				a = (a - a / 256u) / 4u;
				b = (b - b / 256u) / 4u;
				a = ((4u - k % 4u) * a + k % 4u * b + 2u) / 4u;
				CHECK(node_at(ch, (uint16_t)k) == a);
				if (t == 0u)
					CHECK(a == (k < 1020u ? 16u * k : 16320u));
			}
		}
		CHECK(colour_srgb_load(COLOUR_TABLES_CAL_A, false) == COLOUR_LOAD_READY);
		colour_srgb_set(COLOUR_TABLES_CAL_B); /* not this table */
		CHECK(!colour_gamma_is_on());
		colour_srgb_set(COLOUR_TABLES_CAL_A);
		settle();
		CHECK(colour_gamma_is_on() && !colour_ig_is_on() && !colour_matrix_is_on());
		CHECK(colour_srgb_load(COLOUR_TABLES_CAL_B, false) == COLOUR_LOAD_CLEAR);
		colour_srgb_set(COLOUR_TABLES_NONE);
		CHECK(!colour_gamma_is_on());
	}
	/* another table half way: from its first part; so for a gamma choice after a part */
	CHECK(colour_srgb_load(COLOUR_TABLES_CAL_A, false) == COLOUR_LOAD_POINTS);
	CHECK(colour_srgb_points(p) == COLOUR_LOAD_MORE);
	CHECK(colour_srgb_load(COLOUR_TABLES_CAL_B, false) == COLOUR_LOAD_POINTS);
	CHECK(colour_srgb_points(p) == COLOUR_LOAD_MORE);
	model_reset();
	while (colour_srgb_load(COLOUR_TABLES_LOW, false) == COLOUR_LOAD_MORE)
		;
	settle();
	CHECK(nodes_fnv(COLOUR_BLUE) == gamma_vec_fnv[0]);
	colour_gamma_cuts(cuts, COLOUR_TABLES_CAL_A);
	colour_gamma_cuts(cuts, COLOUR_TABLES_CAL_B);
	CHECK(cuts[0] == 9u && cuts[1] == 9u && cuts[2] == 9u);
	srgb_at = SRGB_OFF;
}

/* the sRGB signal value of linear light */
static double code_of(double y)
{
	return y <= 0.0031308 ? y * 12.92 : fmin(1.055 * pow(y, 1.0 / 2.4) - 0.055, 1.0);
}

/* the node value of curve @t at the signal value @e, straight between the points */
static double cal_at(uint8_t t, uint8_t ch, double e)
{
	unsigned int i = (unsigned int)(e * 255.0);
	double a, b;

	if (i > 254u)
		i = 254u;
	a = cal_value(t, ch, i) * 255.0 / 256.0 / 4.0;
	b = cal_value(t, ch, i + 1u) * 255.0 / 256.0 / 4.0;
	return a + (b - a) * (e * 255.0 - i);
}

/* a stored table with a matrix: the curve at the signal code of the light of every place */
static void test_calibrated_light(void)
{
	uint8_t p[COLOUR_CAL_PART_POINTS * 2u];
	uint8_t t, ch, form, seg;
	unsigned int i, k, part, n, x;
	double e, d, worst;

	for (t = 0u; t < 4u; t++) {
		model_reset();
		srgb_at = SRGB_OFF;
		form = t & 1u ? COLOUR_TABLES_CAL_MX_B : COLOUR_TABLES_CAL_MX_A;
		memset(&walk, 0xA5, sizeof(walk));
		n = 0u;
		do {
			k = colour_srgb_load(form, n & 1u);
			CHECK(k >= COLOUR_LOAD_POINTS &&
			      k < COLOUR_LOAD_POINTS + CHANNELS * COLOUR_CAL_PARTS);
			CHECK(n != 0u || k == COLOUR_LOAD_POINTS);
			colour_srgb_set(form); /* half loaded: stays off */
			CHECK(!colour_gamma_is_on() && !colour_ig_is_on());
			part = k - COLOUR_LOAD_POINTS;
			for (i = 0u; i < COLOUR_CAL_PART_POINTS; i++) {
				k = cal_value(t, (uint8_t)(part / COLOUR_CAL_PARTS),
					      part % COLOUR_CAL_PARTS * COLOUR_CAL_PART_POINTS + i);
				p[2u * i] = (uint8_t)(k >> 8);
				p[2u * i + 1u] = (uint8_t)k;
			}
		} while (colour_srgb_points(p) == COLOUR_LOAD_MORE && ++n < 1000u);
		CHECK(n > 100u && n < 400u);
		settle();
		CHECK(gamma_bytes == CHANNELS * (TABLE_BYTES) && outside == 0u);
		CHECK(latch_ptr == COLOUR_PCM_LATCH_NODES && ig_opens == 1u && mx_ptr == 0u);
		CHECK(bytes_fnv(ig_mem, SRGB_IG_STREAM) == srgb_vec_ig_fnv[0]);
		for (ch = 0u; ch < CHANNELS; ch++) {
			/* the place is within half a 12-bit code of the light, 1/32 of a point */
			worst = t == 2u ? 0.0 : 3.0;
			for (k = 8u; k < COLOUR_GAMMA_NODES; k++) {
				e = code_of(fmin(k * 4.0 / 4000.0, 1.0));
				d = fabs(node_at(ch, (uint16_t)k) - cal_at(t, ch, e));
				if (t == 2u)
					CHECK(d <= 16320.0 / 32.0 + 2.0);
				else
					EXPECT(d <= (t == 3u ? 6.0 : worst), "table %u node %u: %f",
					       t, k, d);
			}
			x = 0u;
			for (i = 0u; i < COLOUR_PCM_LATCH_NODES; i++) {
				e = code_of(x / 256.0 / 4000.0);
				d = fabs(latch[ch][i] - cal_at(t, ch, e));
				EXPECT(d <= (t == 2u ? 130.0 : 6.0), "table %u latch %u: %f", t, i,
				       d);
				for (seg = 0u; seg + 1u < LATCH_SEGS && x >= seg_start[seg + 1u];)
					seg++;
				x += seg_step[seg];
			}
			CHECK(node_at(ch, 1000u) == node_at(ch, 1024u));
			k = cal_value(t, ch, 255u);
			CHECK(node_at(ch, 1000u) == (k - k / 256u) / 4u);
			k = cal_value(t, ch, 0u);
			CHECK(latch[ch][0] == (k - k / 256u) / 4u);
		}
		colour_srgb_set(form);
		settle();
		CHECK(colour_gamma_is_on() && colour_ig_is_on());
		CHECK(colour_srgb_load(form ^ 1u, false) == COLOUR_LOAD_CLEAR ||
		      colour_srgb_load(COLOUR_TABLES_CAL_A, false) == COLOUR_LOAD_CLEAR);
		colour_srgb_set(COLOUR_TABLES_NONE);
		CHECK(!colour_gamma_is_on() && !colour_ig_is_on());
	}
	srgb_at = SRGB_OFF;
}

/* a coefficient of the port bytes, less the identity */
static int mx_coef(unsigned int i)
{
	int v = mx_mem[2u * i + 1u] << 3 | mx_mem[2u * i] >> 5;

	return mx_mem[2u * i] & 1u ? v - 2048 : v;
}

/* the matrix of a stored table: as it was sent, and with saturation and hue against real numbers */
static void test_calibrated_matrix(void)
{
	static const int c[2][3][3] = {
		{ { 2271, -150, -73 }, { 15, 1998, 35 }, { -1, 71, 1978 } },
		{ { 4095, -2047, 0 }, { -500, 2500, 48 }, { 0, 0, 2048 } },
	};
	static const double luma[3] = { 0.2126, 0.7152, 0.0722 };
	static const uint8_t set[5][2] = {
		{ 50, 50 }, { 0, 50 }, { 100, 50 }, { 70, 100 }, { 50, 0 }
	};
	uint8_t p[6];
	uint8_t m, n, i, j, k;
	double want, s, h, kij;
	int sum, v;
	bool in;

	memset(&mx, 0, sizeof(mx));
	memset(&colour_white, 0, sizeof(colour_white));
	for (m = 0u; m < 2u; m++) {
		for (n = 0u; n < 5u; n++) {
			model_reset();
			memset(&mx, 0, sizeof(mx));
			for (i = 0u; i < 3u; i++) {
				for (j = 0u; j < 3u; j++) {
					p[2u * j] = (uint8_t)((uint16_t)c[m][i][j] >> 8);
					p[2u * j + 1u] = (uint8_t)c[m][i][j];
				}
				colour_sathue_row(i, p);
			}
			colour_user[COLOUR_USER_SAT] = set[n][0] ^ COLOUR_SATHUE_OFF;
			colour_user[COLOUR_USER_HUE] = set[n][1] ^ COLOUR_SATHUE_OFF;
			CHECK(matrix_prepare(COLOUR_TABLES_CAL_MX_A, 0xA5u) == COLOUR_MATRIX_READY);
			colour_sathue_set();
			settle();
			CHECK(colour_matrix_is_on() && mx_ptr == MX_BYTES);
			CHECK(mx_apply_prec == REG_VGET(COLOR_MATRIX_SCALE_SRGB_PRECI,
							COLOR_MATRIX_SCALE_SRGB_PRECI_S0_11));
			for (i = 18u; i < MX_BYTES; i++)
				CHECK(mx_mem[i] == 0u);
			s = set[n][0] <= 50u ? set[n][0] / 50.0 : 1.0 + (set[n][0] - 50) / 100.0;
			h = (set[n][1] - 50) * 0.6 * 3.14159265358979 / 180.0;
			for (i = 0u; i < 3u; i++) {
				sum = 0;
				/* a row with a value past the range of the stage is clamped */
				in = true;
				for (j = 0u; j < 3u; j++) {
					v = mx_coef(i * 3u + j);
					in = in && v != 2047 && v != -2048;
				}
				for (j = 0u; j < 3u; j++) {
					v = mx_coef(i * 3u + j);
					sum += v;
					if (n == 0u) {
						CHECK(v == c[m][i][j] - (i == j ? 2048 : 0));
						continue;
					}
					want = 0.0;
					for (k = 0u; k < 3u; k++) {
						/* a quarter turn of the colour differences */
						kij = parts[0][PART_K][k][j] / 2048.0;
						want += c[m][i][k] / 2048.0 *
							(luma[j] +
							 s * cos(h) * ((k == j) - luma[j]) +
							 s * sin(h) * kij);
					}
					want = (want - (i == j)) * 2048.0;
					EXPECT(!in || fabs(v - want) <= 3.0,
					       "matrix %u setting %u [%u][%u]: %d, want %f", m, n,
					       i, j, v, want);
				}
				if (m == 0u || n == 0u)
					CHECK(sum == 0); /* a grey stays */
			}
		}
	}
	/* new rows for the same form count: the old values are not kept */
	colour_user[COLOUR_USER_SAT] = 0u;
	colour_user[COLOUR_USER_HUE] = 0u;
	(void)matrix_prepare(COLOUR_TABLES_CAL_MX_A, 0u);
	colour_sathue_forget();
	memset(p, 0, sizeof(p));
	p[0] = 0x08u;
	colour_sathue_row(0u, p);
	CHECK(matrix_prepare(COLOUR_TABLES_CAL_MX_A, 0u) == COLOUR_MATRIX_READY);
	settle();
	CHECK(mx_coef(0u) == 0 && mx_coef(1u) == 0 && mx_coef(2u) == 0);
	colour_sathue_forget();
	memset(&mx, 0, sizeof(mx));
}

static void test_srgb(void)
{
	uint8_t lb[COLOUR_PCM_LATCH_NODES * 2u];
	uint8_t ch;
	unsigned int i, w;

	model_reset();
	srgb_at = SRGB_OFF;
	reg_mem[COLOR_IG_CTRL_REG] = COLOR_IG_CTRL_IG_CHANNEL_CTRL_BLUE;
	ig_ctrl_last = reg_mem[COLOR_IG_CTRL_REG];
	reg_mem[COLOR_PROC_CTRL_REG] = COLOR_PROC_CTRL_CTS_ENABLE_ON;
	mx_ctrl_last = reg_mem[COLOR_PROC_CTRL_REG];
	colour_srgb_set(COLOUR_TABLES_CHAIN); /* nothing loaded: no stage may turn on */
	settle();
	CHECK(!colour_ig_is_on() && !colour_matrix_is_on() && !colour_gamma_is_on());
	CHECK(srgb_load_all() == SRGB_VEC_PARTS - 1u);
	settle();
	CHECK(!colour_ig_is_on() && !colour_matrix_is_on() && !colour_gamma_is_on());
	CHECK(outside == 0u && addr_bytes == 0u && gamma_bytes == TABLE_BYTES);
	CHECK(latch_ptr == COLOUR_PCM_LATCH_NODES);
	for (ch = 0u; ch < CHANNELS; ch++) {
		CHECK(nodes_fnv(ch) == SRGB_VEC_NODE_FNV);
		CHECK(node_at(ch, 8u) == SRGB_VEC_NODE8 && node_at(ch, 500u) == SRGB_VEC_NODE500 &&
		      node_at(ch, 1000u) == SRGB_VEC_NODE_ONE);
		for (i = 0u; i < COLOUR_PCM_LATCH_NODES; i++) {
			lb[2u * i] = (uint8_t)latch[ch][i];
			lb[2u * i + 1u] = (uint8_t)(latch[ch][i] >> BYTE_BITS);
		}
		CHECK(bytes_fnv(lb, sizeof(lb)) == SRGB_VEC_LATCH_FNV);
		CHECK(latch[ch][COLOUR_PCM_LATCH_NODES - 1u] <= node_at(ch, 8u));
	}
	for (i = 8u; i < COLOUR_GAMMA_NODES - 1u; i++)
		CHECK(node_at(COLOUR_RED, (uint16_t)(i + 1u)) >= node_at(COLOUR_RED, (uint16_t)i));
	CHECK(ig_ptr == SRGB_IG_STREAM && ig_opens == 1u && ig_outside == 0u);
	CHECK(bytes_fnv(ig_mem, SRGB_IG_STREAM) == srgb_vec_ig_fnv[0]);
	CHECK(reg_mem[COLOR_IG_LO_R_REG] == srgb_vec_ig_last[0][0] &&
	      reg_mem[COLOR_IG_HI_R_REG] == srgb_vec_ig_last[0][1]);
	CHECK(reg_mem[COLOR_IG_CTRL_REG] == COLOR_IG_CTRL_PCM_MODE_MASK);
	CHECK(mx_ptr == 0u && matrix_prepare(COLOUR_TABLES_CHAIN, 0u) == COLOUR_MATRIX_READY);
	CHECK(!colour_matrix_is_on());
	CHECK(mx_ptr == MX_BYTES && mx_outside == 0u && mx_apply_ptr == (int)MX_BYTES);
	CHECK(mx_apply_prec ==
	      REG_VGET(COLOR_MATRIX_SCALE_SRGB_PRECI, COLOR_MATRIX_SCALE_SRGB_PRECI_S0_011));
	for (i = 0u; i < 9u; i++) {
		w = (unsigned int)srgb_want[i] & 0xFFFu;
		CHECK(mx_mem[2u * i] == (((w & 7u) << 5) | (w >> 11)) &&
		      mx_mem[2u * i + 1u] == ((w >> 3) & 0xFFu));
	}
	for (i = 18u; i < MX_BYTES; i++)
		CHECK(mx_mem[i] == 0u);
	CHECK(srgb_at == SRGB_LOADED && srgb_load_all() == 0u); /* in place: no second load */
	CHECK(gamma_bytes == TABLE_BYTES && ig_opens == 1u);
	stages_set(COLOUR_TABLES_CHAIN);
	CHECK(mx_resets == 1u);
	CHECK(colour_ig_is_on() && colour_matrix_is_on() && colour_gamma_is_on());
	CHECK(REG_VGET(CLK_DCLK_GATE1_IGMA_CLKEN, ig_gate_at_on) == 1u);
	CHECK(REG_VGET(CLK_DCLK_GATE1_SRGB_CLKEN, mx_clk_at_on) == 1u);
	CHECK(reg_mem[COLOR_PROC_CTRL_REG] & COLOR_PROC_CTRL_CTS_ENABLE_MASK); /* the gain stage */
	CHECK(srgb_load_all() == 0u && ig_opens == 1u);
	stages_set(COLOUR_TABLES_NONE);
	CHECK(!colour_ig_is_on() && !colour_matrix_is_on() && !colour_gamma_is_on());
	CHECK(reg_mem[COLOR_PROC_CTRL_REG] & COLOR_PROC_CTRL_CTS_ENABLE_MASK);
	/* stages of the DEBUG command stay on: this chain did not turn them on */
	colour_ig_on();
	colour_srgb_set(COLOUR_TABLES_NONE);
	CHECK(colour_ig_is_on());
	/* a matrix port that does not answer: the matrix stage stays off, the calls end */
	model_reset();
	mx_stuck = true;
	stages_set(COLOUR_TABLES_CHAIN);
	CHECK(!colour_matrix_is_on() && mx_ptr == 0u);
	CHECK(mx_reads <= COLOUR_MATRIX_RESET_READS + 4u);
	stages_set(COLOUR_TABLES_CHAIN);
	CHECK(!colour_matrix_is_on());
	/* the next show tries again, and turns stages off that were on before it */
	mx_stuck = false;
	colour_sathue_forget();
	CHECK(colour_srgb_load(COLOUR_TABLES_CHAIN, true) == COLOUR_LOAD_MORE);
	CHECK(colour_srgb_load(COLOUR_TABLES_CHAIN, true) == COLOUR_LOAD_MORE &&
	      ig_opens <= 2u);                /* goes on */
	colour_srgb_set(COLOUR_TABLES_CHAIN); /* half loaded: no stage may turn on */
	settle();
	CHECK(!colour_ig_is_on() && !colour_gamma_is_on());
	(void)srgb_load_all();
	stages_set(COLOUR_TABLES_CHAIN);
	CHECK(colour_matrix_is_on() && mx_ptr == MX_BYTES && colour_ig_is_on());
	CHECK(colour_srgb_load(COLOUR_TABLES_NONE, true) == COLOUR_LOAD_READY);
	colour_sathue_forget();
	settle();
	CHECK(!colour_ig_is_on() && !colour_matrix_is_on() && !colour_gamma_is_on());
	CHECK(!(reg_mem[COLOR_IG_CTRL_REG] & COLOR_IG_CTRL_PCM_MODE_MASK));
}

/* the port bytes of the HDR matrix, computed apart from the generator: less the identity, 1/2048 */
static const int hdr_want[9] = { 1386, -1242, -144, -210, 109, 5, -19, -153, -188 };

/* an HDR signal (design:hdr): both tables of its curve, a matrix no setting changes */
static void test_hdr_chain(void)
{
	uint8_t lb[COLOUR_PCM_LATCH_NODES * 2u];
	uint8_t f, sat;
	unsigned int i, n, w;

	for (f = COLOUR_TABLES_HDR; f < COLOUR_TABLES_FORMS; f++) {
		uint8_t c = (uint8_t)(f - COLOUR_TABLES_HDR);

		model_reset();
		colour_sathue_forget();
		n = 1u;
		do {
			memset(&work_arena, 0x5A, sizeof(work_arena));
			n++;
		} while (colour_srgb_load(f, false) == COLOUR_LOAD_MORE);
		settle();
		CHECK(n - 1u == hdr_vec_parts[c] && outside == 0u && gamma_bytes == TABLE_BYTES);
		CHECK(latch_ptr == COLOUR_PCM_LATCH_NODES);
		CHECK(nodes_fnv(COLOUR_RED) == hdr_vec_node_fnv[c] &&
		      nodes_fnv(COLOUR_BLUE) == hdr_vec_node_fnv[c]);
		for (i = 0u; i < COLOUR_PCM_LATCH_NODES; i++) {
			lb[2u * i] = (uint8_t)latch[COLOUR_GREEN][i];
			lb[2u * i + 1u] = (uint8_t)(latch[COLOUR_GREEN][i] >> BYTE_BITS);
		}
		CHECK(bytes_fnv(lb, sizeof(lb)) == hdr_vec_latch_fnv[c]);
		i = (unsigned int)f - COLOUR_TABLES_CHAIN;
		CHECK(bytes_fnv(ig_mem, SRGB_IG_STREAM) == srgb_vec_ig_fnv[i]);
		for (sat = 0u; sat < 2u; sat++) {
			colour_user[COLOUR_USER_SAT] = sat != 0u ? 0x7Fu : 0u;
			if (matrix_prepare(f, 0xA5u) == COLOUR_MATRIX_BLANK) {
				colour_sathue_load();
				settle();
			}
			for (i = 0u; i < 9u; i++) {
				w = (unsigned int)hdr_want[i] & 0xFFFu;
				CHECK(mx_mem[2u * i] == (((w & 7u) << 5) | (w >> 11)) &&
				      mx_mem[2u * i + 1u] == ((w >> 3) & 0xFFu));
			}
			CHECK(mx_apply_prec == REG_VGET(COLOR_MATRIX_SCALE_SRGB_PRECI,
							COLOR_MATRIX_SCALE_SRGB_PRECI_S0_11));
			colour_srgb_set(f);
			colour_sathue_set();
			settle();
			CHECK(colour_gamma_is_on() && colour_ig_is_on() && colour_matrix_is_on());
		}
		colour_user[COLOUR_USER_SAT] = 0u;
		stages_set(COLOUR_TABLES_NONE);
	}
}

/* one saturation / hue vector: the settings, the white, the form, then the port against its bytes
 */
static void one_turn(uint8_t n, uint8_t poison)
{
	uint8_t i, form = mtx_vec_turn[n].chain ? COLOUR_TABLES_CHAIN : COLOUR_TABLES_NONE;
	uint8_t s;

	colour_user[COLOUR_USER_SAT] = mtx_vec_turn[n].sat ^ COLOUR_SATHUE_OFF;
	colour_user[COLOUR_USER_HUE] = mtx_vec_turn[n].hue ^ COLOUR_SATHUE_OFF;
	for (i = 0u; i < CHANNELS; i++) {
		colour_white.cut[i] = mtx_vec_turn[n].cut[i];
		colour_white.black[i] = (uint8_t)mtx_vec_turn[n].black[i];
	}
	s = matrix_prepare(form, poison);
	if (colour_matrix_is_on()) {
		/* the values in use: nothing is written before the blank */
		CHECK(s == COLOUR_MATRIX_BLANK && mx_resets == n);
		CHECK(matrix_prepare(form, poison) == COLOUR_MATRIX_BLANK);
		colour_sathue_load();
		CHECK(matrix_prepare(form, poison) == COLOUR_MATRIX_READY);
	}
	CHECK(mx_resets == n + 1u);
	colour_sathue_set();
	settle();
	CHECK(colour_matrix_is_on() && mx_outside == 0u && mx_apply_ptr == (int)MX_BYTES);
	CHECK(mx_apply_prec ==
	      REG_VGET(COLOR_MATRIX_SCALE_SRGB_PRECI, COLOR_MATRIX_SCALE_SRGB_PRECI_S0_11));
	for (i = 0u; i < MX_BYTES; i++)
		EXPECT(mx_mem[i] == mtx_vec_turn[n].bytes[i], "turn %u byte %u: %02X, want %02X", n,
		       i, mx_mem[i], mtx_vec_turn[n].bytes[i]);
	CHECK(REG_VGET(CLK_DCLK_GATE1_SRGB_CLKEN, mx_clk_at_on) == 1u);
	CHECK(reg_mem[COLOR_PROC_CTRL_REG] & COLOR_PROC_CTRL_CTS_ENABLE_MASK);
}

/* saturation and hue (design:colour "Saturation and hue"): the generator's port bytes, any arena */
static void test_sathue(void)
{
	static const uint8_t poison[3] = { 0x00u, 0xA5u, 0xFFu };
	uint8_t p, n;

	CHECK(sizeof(mx.port) == MTX_VEC_BYTES);
	for (p = 0u; p < ARRAY_SIZE(poison); p++) {
		model_reset();
		reg_mem[COLOR_PROC_CTRL_REG] = COLOR_PROC_CTRL_CTS_ENABLE_ON;
		mx_ctrl_last = reg_mem[COLOR_PROC_CTRL_REG];
		memset(&mx, 0, sizeof(mx));
		for (n = 0u; n < MTX_VEC_TURNS; n++)
			one_turn(n, poison[p]);
		/* the unchanged picture: off, no values needed; on again: they are loaded again */
		colour_user[COLOUR_USER_SAT] = 0u;
		colour_user[COLOUR_USER_HUE] = 0u;
		CHECK(matrix_prepare(COLOUR_TABLES_NONE, 0u) == COLOUR_MATRIX_READY);
		CHECK(colour_matrix_is_on());
		stages_set(COLOUR_TABLES_NONE);
		CHECK(!colour_matrix_is_on() && mx_resets == MTX_VEC_TURNS);
		colour_user[COLOUR_USER_HUE] = 1u;
		CHECK(matrix_prepare(COLOUR_TABLES_NONE, 0u) == COLOUR_MATRIX_READY);
		CHECK(!colour_matrix_is_on() && mx_resets == MTX_VEC_TURNS + 1u);
		stages_set(COLOUR_TABLES_NONE);
		CHECK(colour_matrix_is_on() && mx_resets == MTX_VEC_TURNS + 1u);
		colour_sathue_forget();
		CHECK(!colour_matrix_is_on());
		stages_set(COLOUR_TABLES_NONE);
		CHECK(colour_matrix_is_on() && mx_resets == MTX_VEC_TURNS + 2u);
		colour_user[COLOUR_USER_HUE] = 0u;
		stages_set(COLOUR_TABLES_NONE);
		/* a stage of the DEBUG command stays on */
		CHECK(colour_matrix_fill(COLOUR_MATRIX_HALF) == 1u);
		stages_set(COLOUR_TABLES_NONE);
		CHECK(colour_matrix_is_on());
	}
	memset(&colour_white, 0, sizeof(colour_white));
}

int main(void)
{
	test_calibrated();
	test_calibrated_light();
	test_calibrated_matrix();
	test_srgb();
	test_gamma_choices();
	test_hdr_chain();
	test_sathue();
	test_fill_all_identity();
	test_fill_one_channel_invert();
	test_refusals();
	test_tables_exact_on_8bit();
	test_gain_offset();
	test_gain_round();
	test_stages();
	test_probe_forms();
	test_curves();
	test_lin();
	test_input_gamma();
	test_ig_dial();
	test_pcm();
	test_latch_layout();
	test_latch_end();
	test_matrix();
	test_matrix_split();
	test_matrix_presets();
	test_pattern_gen();
	test_pattern_level();
	return expect_summary("test_colour");
}
