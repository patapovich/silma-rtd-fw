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
 * Checks the nodes each verb leaves in the table, the control bits, the refusals, and that the two
 * computed proof tables are exact in the eight high bits of an 8-bit component (design:colour
 * "Proofs").
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

volatile uint8_t *host_reg8(uint16_t a);
#define REG8(a) (*host_reg8((uint16_t)(a)))

#include "ip/colour/colour.c"
#include "tests/host/expect.h"

#define CHECK(c) EXPECT(c, "%s", #c)

#define CHANNELS    3u
#define TABLE_BYTES (COLOUR_GAMMA_NODES * COLOUR_GAMMA_NODE_BYTES + COLOUR_GAMMA_PAD_BYTES)
#define CB_BYTES    256u
#define BYTE_BITS   8u
#define LOW_BITS    (COLOUR_GAMMA_OUT_BITS - BYTE_BITS) /* bits below the eight high bits */
#define UNWRITTEN   0xA5A5u

static uint8_t reg_mem[0x10000];
static uint16_t slot[CHANNELS][COLOUR_GAMMA_SLOTS];
static uint8_t cb[CB_BYTES];
static uint8_t data_byte; /* the data port register: the write lands here, taken at the next access
			   */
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
	}
	if ((is_open && !was_open) || !is_open || other) {
		pend = false; /* the last word before a close is lost */
		hi_seen = false;
		ptr = 0u;
	}
	ctrl_last = c;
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

volatile uint8_t *host_reg8(uint16_t a)
{
	if (data_dirty) {
		data_dirty = false;
		data_taken();
	}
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
	CHECK(slot[COLOUR_RED][0] == UNWRITTEN && slot[COLOUR_BLUE][0] == UNWRITTEN); /* untouched
										       */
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

int main(void)
{
	test_fill_all_identity();
	test_fill_one_channel_invert();
	test_refusals();
	test_tables_exact_on_8bit();
	test_gain_offset();
	test_stages();
	test_probe_forms();
	return expect_summary("test_colour");
}
