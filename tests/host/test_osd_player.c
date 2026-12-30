// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the page program player of ip/osd/osd.c: every program of the generated stream
 * (pages x orientations) is played through osd_page_step against a register model of the OSD
 * data port (word address + byte walk, window-control target, byte 0 only), the colour table
 * port and the corner profile registers; zero-run decode, sink dispatch, the 180 turn
 * (osd_tile_turn) and osd_page_value are compared with the generator's sections before packing
 * (tests/host/gen_osd_player_expect.py -> osd_player_expect.h, CRC-32 of each memory); every
 * value of every range item, in the list page and in value-edit state, against the generator's
 * page at that value (the drawn number and track of ip/osd osd_value_cells).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

volatile uint8_t *host_reg8(uint16_t a);
#define REG8(a) (*host_reg8((uint16_t)(a)))

#include "ip/osd/osd_tile_read.c"
#include "ip/osd/osd_bar.c"
#include "ip/osd/osd_pool_read.c"
#include "ip/osd/osd_pool4_read.c"
#include "ip/osd/osd_pool7_read.c"
#include "ip/osd/osd_text.c"
#include "ip/osd/osd_text_run.c"

/*
 * the player's bank 2 reads, armed to come back one byte short for a read of one section entry
 * (list_load reads the list's last entry): the edit path's list that does not read whole
 */
static bool cut_armed;
static uint8_t tile_read_cut(uint16_t off, uint8_t XDATA *dst, uint8_t n)
{
	uint8_t got = osd_tile_read(off, dst, n);

	return (cut_armed && n == OSD_PG_SEC_BYTES && got != 0u) ? (uint8_t)(got - 1u) : got;
}

#define osd_tile_read tile_read_cut
#include "ip/osd/osd.c"
#undef osd_tile_read
#include "ip/osd/osd_tiles.c"
#include "ip/osd/osd_pool.c"
#include "ip/osd/osd_letters.c"
#include "ip/osd/osd_linetab.c"
#include "ip/osd/osd_line.c"
#include "ip/osd/osd_pool4.c"
#include "ip/osd/osd_pool7.c"
#include "tests/host/expect.h"
#include "osd_player_expect.h"

#define N_PROG (sizeof(exp_prog) / sizeof(*exp_prog))
#define N_VAL  (sizeof(exp_val) / sizeof(*exp_val))
#define N_EDIT (sizeof(exp_edit) / sizeof(*exp_edit))
#define N_WALK (sizeof(exp_walk) / sizeof(*exp_walk))
#define N_SEL  (sizeof(exp_sel) / sizeof(*exp_sel))
#define N_COMP (sizeof(exp_comp) / sizeof(*exp_comp))
#define N_LOAD (sizeof(exp_load) / sizeof(*exp_load))
#define N_LINE (sizeof(exp_line) / sizeof(*exp_line))
/* the most value indices of one walk: up, down, four jumps (gen_osd_player_expect.py walk) */
#define WALK_MAX (2u * 256u + 4u)

STATIC_ASSERT(EXP_LUT_BYTES == LUT_BYTES,
	      "the expectation and the player agree on the colour table");
STATIC_ASSERT(OSD_PG_EDIT_REC - OSD_PG_SEC_BYTES != 0u,
	      "tile_read_cut tells an edit record read from a section entry read");

static uint8_t reg_mem[0x10000];
static uint8_t sram[EXP_SRAM_BYTES];
static uint8_t win[EXP_WIN_BYTES];
static uint8_t lut[EXP_LUT_BYTES];
static uint8_t spill;         /* data written outside every memory */
static unsigned int outside;  /* count of such writes */
static unsigned long data_wr; /* data port + colour table writes */
static int port_new, lut_new; /* an address write restarts the walk */
static bool port_none;        /* no byte selected: a data write goes nowhere */
static uint8_t *port_mem;
static uint32_t pt_at, port_size, port_inc;
static uint32_t lut_at;

static uint8_t *slot(uint8_t *mem, uint32_t at, uint32_t size)
{
	data_wr++;
	if (!mem || at >= size) {
		outside++;
		return &spill;
	}
	return &mem[at];
}

volatile uint8_t *host_reg8(uint16_t a)
{
	uint8_t w;
	uint8_t *p;

	if (a == OSD_PORT_WOPT_REG || a == OSD_PORT_ADDR_HI_ADDR_HI_REG ||
	    a == OSD_PORT_ADDR_LO_ADDR_LO_REG)
		port_new = 1;
	if (a == OSD_LUT_ADDR_REG)
		lut_new = 1;
	if (a == OSD_PORT_DATA_DATA_REG) {
		if (port_new) {
			w = reg_mem[OSD_PORT_WOPT_REG];
			port_mem = NULL;
			port_size = 0u;
			if ((w & OSD_PORT_WOPT_TARGET_MASK) == OSD_PORT_WOPT_TARGET_SRAM) {
				port_mem = sram;
				port_size = sizeof(sram);
			} else if ((w & OSD_PORT_WOPT_TARGET_MASK) ==
				   OSD_PORT_WOPT_TARGET_WINCTRL) {
				port_mem = win;
				port_size = sizeof(win);
			}
			port_none = (w & OSD_PORT_WOPT_BYTESEL_MASK) == 0u;
			port_inc = (w & OSD_PORT_WOPT_BYTESEL_MASK) == OSD_PORT_WOPT_BYTESEL_ALL ?
					   1u :
					   OSD_WORD_BYTES;
			pt_at = (uint32_t)U16(REG_VGET(OSD_PORT_ADDR_HI_ADDR_HI,
						       reg_mem[OSD_PORT_ADDR_HI_ADDR_HI_REG]),
					      reg_mem[OSD_PORT_ADDR_LO_ADDR_LO_REG]) *
				OSD_WORD_BYTES;
			if ((w & OSD_PORT_WOPT_BYTESEL_MASK) == OSD_PORT_WOPT_BYTESEL_B2)
				pt_at += 2u; /* byte 2 of each word */
			if ((w & OSD_PORT_WOPT_BYTESEL_MASK) == OSD_PORT_WOPT_BYTESEL_B1)
				pt_at += 1u;
			port_new = 0;
		}
		if (port_none) {
			data_wr++;
			return &spill;
		}
		p = slot(port_mem, pt_at, port_size);
		pt_at += port_inc;
		return p;
	}
	if (a == OSD_LUT_DATA_DATA_REG) {
		if (lut_new) {
			lut_at = (uint32_t)REG_VGET(OSD_LUT_ADDR_INDEX, reg_mem[OSD_LUT_ADDR_REG]) *
				 OSD_LUT_RGB_BYTES;
			lut_new = 0;
		}
		return slot(lut, lut_at++, sizeof(lut));
	}
	return &reg_mem[a];
}

static uint32_t crc32(const uint8_t *p, size_t n)
{
	uint32_t c = 0xFFFFFFFFu;
	unsigned int k;

	while (n--) {
		c ^= *p++;
		for (k = 0; k < 8u; k++)
			c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
	}
	return ~c;
}

/*
 * a new value with its fill end at it: osd_page_value() itself writes no window word, the steps of
 * osd_page_bars() do
 */
static uint8_t value_jump(uint8_t row, uint8_t value)
{
	uint32_t w0 = crc32(win, sizeof(win));
	uint8_t err = osd_page_value(row, value);

	EXPECT(crc32(win, sizeof(win)) == w0, "row %u: the value writes cells only", row);
	EXPECT(osd_page_bars(OSD_PAGE_BARS_JUMP) == 0u, "row %u: the jump ends the glide", row);
	return err;
}

static void reset_model(void)
{
	memset(reg_mem, 0, sizeof(reg_mem));
	memset(sram, 0, sizeof(sram));
	memset(win, 0, sizeof(win));
	memset(lut, 0, sizeof(lut));
	outside = 0u;
	port_new = 1;
	lut_new = 1;
}

/* play a program to its end; returns the step count, the most data writes of one step in *most */
static unsigned int play(unsigned long *most)
{
	unsigned int steps = 0u;
	unsigned long before;
	bool done;

	*most = 0u;
	do {
		before = data_wr;
		done = osd_page_step();
		steps++;
		if (data_wr - before > *most)
			*most = data_wr - before;
	} while (!done && steps < 100000u);
	EXPECT(done, "%s", "done");
	return steps;
}

/* value-edit state on, a value change in it, off: SRAM and windows equal the generator's layouts */
static void test_edit(const struct exp_edit *x, unsigned long *most)
{
	unsigned int steps;
	unsigned long before;
	uint32_t list_sram = crc32(sram, sizeof(sram));
	uint32_t list_win = crc32(win, sizeof(win));

	/* the fade-through's question (svc_osd): the answers of osd_page_edit, no write */
	before = data_wr;
	EXPECT(osd_page_edit_ask(0u, true) == E_ARG && osd_page_edit_ask(x->row, true) == E_OK &&
		       osd_page_edit_ask(x->row, false) == E_OK && data_wr == before &&
		       crc32(sram, sizeof(sram)) == list_sram &&
		       crc32(win, sizeof(win)) == list_win,
	       "%s", "ask: E_ARG / E_OK / E_OK, nothing written");
	EXPECT(osd_page_edit(0u, true) == E_ARG, "%s", "the title row has no change state");
	/* off for a row that never entered value-edit state: E_OK, nothing played */
	before = data_wr;
	EXPECT(osd_page_edit(x->row, false) == E_OK && osd_page_step(), "%s",
	       "osd_page_edit(x->row, false) == E_OK && osd_page_step()");
	EXPECT(data_wr == before && crc32(sram, sizeof(sram)) == list_sram, "%s",
	       "data_wr == before && crc32(sram, sizeof(sram)) == list_sram");
	/*
	 * on and off without a value change: the SRAM and window words are the generator's edit
	 * layout of this row, whichever row the page shows selected (the handle at the fill end);
	 * off gives back the list words exactly
	 */
	EXPECT(osd_page_edit(x->row, true) == E_OK && osd_st.draw == DRAW_ALL, "%s",
	       "osd_page_edit(x->row, true) == E_OK && osd_st.draw == DRAW_ALL");
	steps = play(most);
	EXPECT(osd_st.draw == DRAW_NONE, "%s", "osd_st.draw == DRAW_NONE");
	EXPECT(crc32(sram, sizeof(sram)) == x->sram_on && crc32(win, sizeof(win)) == x->win_on,
	       "%s", "swap: SRAM and windows of the edit layout");
	EXPECT(osd_page_edit(x->row, false) == E_OK, "%s", "osd_page_edit(x->row, false) == E_OK");
	steps += play(most);
	EXPECT(crc32(sram, sizeof(sram)) == list_sram && crc32(win, sizeof(win)) == list_win, "%s",
	       "restore: SRAM and windows of the list again");
	EXPECT(osd_page_edit(x->row, true) == E_OK, "%s", "osd_page_edit(x->row, true) == E_OK");
	EXPECT(osd_page_value(x->row, x->value) == E_ORDER, "%s",
	       "osd_page_value(x->row, x->value) == E_ORDER");
	steps += play(most);
	EXPECT(outside == 0u, "%s", "outside == 0u");
	EXPECT(crc32(sram, sizeof(sram)) == x->sram_on, "%s",
	       "crc32(sram, sizeof(sram)) == x->sram_on");
	EXPECT(crc32(win, sizeof(win)) == x->win_on, "%s", "crc32(win, sizeof(win)) == x->win_on");
	EXPECT(osd_page_edit(x->row, true) == E_OK && osd_page_step(), "%s",
	       "osd_page_edit(x->row, true) == E_OK && osd_page_step()");
	EXPECT(value_jump(x->row, x->value) == E_OK, "%s", "a value in value-edit state");
	EXPECT(crc32(sram, sizeof(sram)) == x->sram_val, "%s",
	       "crc32(sram, sizeof(sram)) == x->sram_val");
	EXPECT(crc32(win, sizeof(win)) == x->win_val, "%s", "the bar and the handle at the value");
	EXPECT(osd_page_edit(x->row, false) == E_OK, "%s", "osd_page_edit(x->row, false) == E_OK");
	steps += play(most);
	EXPECT(osd_page_err() == E_OK, "%s", "osd_page_err() == E_OK");
	EXPECT(crc32(sram, sizeof(sram)) == x->sram_off, "%s",
	       "crc32(sram, sizeof(sram)) == x->sram_off");
	EXPECT(crc32(win, sizeof(win)) == x->win_off, "%s",
	       "crc32(win, sizeof(win)) == x->win_off");
	printf("edit row %u of program %u: %u steps on + off\n", x->row, x->prog, steps);
}

/*
 * the walk of gen_osd_player_expect.py over every value of a range item: index @k of @n values,
 * menu value index @menu
 */
static uint8_t walk_idx(unsigned int k, uint16_t n, uint8_t menu)
{
	if (k < n)
		return (uint8_t)k;
	if (k < 2u * n)
		return (uint8_t)(2u * n - 1u - k);
	if (k == 2u * n)
		return (uint8_t)(n - 1u);
	if (k == 2u * n + 1u)
		return (uint8_t)(n / 2u);
	return k == 2u * n + 2u ? 1u : menu;
}

/*
 * every value of range item @x, one by one, in the walk order: the SRAM after each change is the
 * generator's page at that value (chained CRC-32 of the SRAM CRC-32s against @want), in the list
 * page or (@edit) in value-edit state; ends at the menu value
 */
static void test_walk(const struct exp_walk *x, bool edit, uint32_t want)
{
	static uint8_t crcs[8u * WALK_MAX];
	uint8_t b;
	unsigned long most;
	unsigned int k;
	unsigned int n = 2u * x->count + 4u;
	uint32_t c;

	if (edit) {
		EXPECT(osd_page_edit(x->row, true) == E_OK, "%s", "walk: edit on");
		(void)play(&most);
	}
	for (k = 0u; k < n && k < WALK_MAX; k++) {
		EXPECT(value_jump(x->row, (uint8_t)(x->first + walk_idx(k, x->count, x->menu) *
								       x->step)) == E_OK,
		       "%s", "walk: osd_page_value");
		c = crc32(sram, sizeof(sram));
		for (b = 0u; b < 4u; b++)
			crcs[8u * k + b] = (uint8_t)(c >> (8u * b));
		c = crc32(win, sizeof(win));
		for (b = 0u; b < 4u; b++)
			crcs[8u * k + 4u + b] = (uint8_t)(c >> (8u * b));
	}
	EXPECT(crc32(crcs, 8u * k) == want, "walk of row %u in program %u (%s): %u values", x->row,
	       x->prog, edit ? "value-edit" : "list", x->count);
	/* past the last value, and between two values of a coarser grid: refused */
	if (x->first + x->count * x->step <= 0xFF)
		EXPECT(osd_page_value(x->row, (uint8_t)(x->first + x->count * x->step)) == E_ARG,
		       "%s", "walk: past the last value");
	if (x->step > 1u)
		EXPECT(osd_page_value(x->row, (uint8_t)(x->first + 1u)) == E_ARG, "%s",
		       "walk: off the value grid");
	if (edit) {
		EXPECT(osd_page_edit(x->row, false) == E_OK, "%s", "walk: edit off");
		(void)play(&most);
	}
}

/*
 * fill_px() (the pixel the fill ends at) against the rule of osd_design.py bar_px, k x width / span
 * rounded half up on the straight part between the round ends, 0 and the whole width at the ends,
 * for every k of every span and track width the generator lets through (2 span width + span in 16
 * bits)
 */
static void test_fill_px(void)
{
	unsigned int span;
	unsigned int width;
	unsigned int cap;
	unsigned int k;
	unsigned int want;
	unsigned int bad = 0u;

	vr[OSD_PG_VAL_AT_STEP] = 1u;
	for (span = 1u; span <= 255u; span++) {
		for (width = 36u; width <= 480u && 2u * span * width + span <= 0xFFFFu;
		     width += 12u) {
			cap = width / 12u % 5u + 2u;
			vr[OSD_PG_VAL_AT_SPAN] = (uint8_t)span;
			br[OSD_PG_BAR_AT_CAP] = (uint8_t)cap;
			bw.width = (uint16_t)width;
			for (k = 0u; k <= span; k++) {
				want = cap + (2u * k * (width - 2u * cap) + span) / (2u * span);
				if (k == 0u)
					want = 0u;
				if (k == span)
					want = width;
				fill_px((uint8_t)k);
				if (bw.to != want)
					bad++;
			}
		}
	}
	EXPECT(bad == 0u, "fill_px: %u wrong positions", bad);
}

/* windows with the enable bit and an empty box: the chip draws them */
static unsigned int empty_on(void)
{
	const uint8_t *r = &win[OSD_PG_WIN_BASE * OSD_WORD_BYTES];
	unsigned int bad = 0u;
	unsigned int n;

	for (n = 0u; n < 10u; n++, r += OSD_PG_WIN_WORDS * OSD_WORD_BYTES) {
		unsigned int x0 = (unsigned int)(r[3] >> 4) << 8 | r[4];
		unsigned int y0 = (unsigned int)(r[3] & 0xFu) << 8 | r[5];
		unsigned int x1 = (unsigned int)(r[6] >> 4) << 8 | r[7];
		unsigned int y1 = (unsigned int)(r[6] & 0xFu) << 8 | r[8];

		bad += (r[11] & 1u) != 0u && (x1 <= x0 || y1 <= y0);
	}
	return bad;
}

/* the fill end a whole bar window record shows along the track, 0 = an empty box */
static unsigned int box_px(uint8_t n)
{
	const uint8_t *r = &win[(OSD_PG_WIN_BASE + n * OSD_PG_WIN_WORDS) * OSD_WORD_BYTES];
	unsigned int x0 = (unsigned int)(r[3] >> 4) << 8 | r[4];
	unsigned int x1 = (unsigned int)(r[6] >> 4) << 8 | r[7];

	return x1 > x0 ? x1 - x0 + br[OSD_PG_BAR_AT_CAP] : 0u;
}

/*
 * the glide (spec/osd/STYLE.md "Sliders"): from the least value to the greatest and back, one ease
 * step at a time: every step moves the fill end by a third of the way left, rounded up, writes one
 * record (and the two end cells only when a round end fills or empties), off without a box, else
 * with its blend bit, and ends at the state of the jump; a new value on the way turns it;
 * n steps in one call are n calls; a question moves nothing
 */
static void test_glide(void)
{
	const struct exp_walk *x = &exp_walk[0];
	uint8_t last = (uint8_t)(x->first + (x->count - 1u) * x->step);
	unsigned long most;
	unsigned long wr;
	unsigned int steps;
	unsigned int px;
	unsigned int to;
	unsigned int dir;
	unsigned int cap;
	unsigned int full;
	uint8_t due;
	uint8_t n;
	uint8_t i;
	uint32_t s1[2];
	uint32_t w1[2];

	EXPECT(exp_prog[x->prog].orient == OSD_ORIENT_0, "%s", "the first walk is at 0");
	reset_model();
	EXPECT(osd_page_open(exp_prog[x->prog].page, OSD_ORIENT_0) == E_OK, "%s", "open");
	EXPECT(osd_page_bars(1u) == 0u, "%s", "no step while the program plays");
	(void)play(&most);
	for (dir = 0u; dir < 2u; dir++) { /* the states the jumps show: least, greatest */
		EXPECT(value_jump(x->row, dir != 0u ? last : x->first) == E_OK, "%s", "jump");
		s1[dir] = crc32(sram, sizeof(sram));
		w1[dir] = crc32(win, sizeof(win));
	}
	(void)value_jump(x->row, x->first);
	i = pick_row(x->row);
	n = br[OSD_PG_BAR_AT_WIN];
	cap = br[OSD_PG_BAR_AT_CAP];
	full = bw.width;
	for (dir = 0u; dir < 2u; dir++) {
		px = dir == 0u ? 0u : full;
		to = dir == 0u ? full : 0u;
		EXPECT(osd_page_value(x->row, dir == 0u ? last : x->first) == E_OK, "%s", "value");
		wr = data_wr;
		EXPECT(osd_page_bars(0u) != 0u && data_wr == wr, "%s", "asked: under way");
		for (steps = 0u, due = 1u; due != 0u && steps < 100u; steps++) {
			wr = data_wr;
			due = osd_page_bars(1u);
			px = to > px ? px + (to - px + 2u) / 3u : px - (px - to + 2u) / 3u;
			EXPECT(bar_px[i] == px && (due != 0u) == (px != to), "step %u: %u px",
			       steps, px);
			EXPECT(box_px(n) == (px <= cap       ? 0u :
					     px > full - cap ? full - cap :
							       px),
			       "step %u: the box ends at %u px", steps, px);
			EXPECT(data_wr - wr == 9u || data_wr - wr == 9u + 2u, "step %u: %lu bytes",
			       steps, data_wr - wr);
			EXPECT(empty_on() == 0u, "step %u: an empty window is on", steps);
		}
		EXPECT(steps >= 8u && steps <= 16u, "%u steps over the whole track", steps);
		EXPECT(crc32(sram, sizeof(sram)) == s1[1u - dir] &&
			       crc32(win, sizeof(win)) == w1[1u - dir],
		       "%s", "the glide ends at the state of the jump");
		printf("glide: %u steps over %u px\n", steps, full);
	}
	/* turned on the way, several steps in one call */
	(void)osd_page_value(x->row, last);
	(void)osd_page_bars(2u);
	px = bar_px[i];
	to = (full + 2u) / 3u;
	EXPECT(px == to + (full - to + 2u) / 3u, "%s", "two steps in one call");
	EXPECT(osd_page_value(x->row, x->first) == E_OK && osd_page_bars(1u) != 0u &&
		       bar_px[i] < px,
	       "%s", "a new value on the way turns the glide");
	/* whole-OSD fade on the way: the blend bit of pill, bar and handle follows, boxes stay */
	osd_blend(0x40u, OSD_BLEND_WHOLE);
	EXPECT(win[(OSD_PG_WIN_BASE + (n + 1u) * OSD_PG_WIN_WORDS) * OSD_WORD_BYTES - 1u] ==
			       OSD_PG_WIN_ON_BLEND &&
		       win[(OSD_PG_WIN_BASE + (OSD_PG_WIN_PILL + 1u) * OSD_PG_WIN_WORDS) *
				   OSD_WORD_BYTES -
			   1u] == OSD_PG_WIN_ON_BLEND,
	       "%s", "a fade mixes the bar and the pill");
	(void)osd_page_bars(1u);
	EXPECT(win[(OSD_PG_WIN_BASE + (n + 1u) * OSD_PG_WIN_WORDS) * OSD_WORD_BYTES - 1u] ==
		       OSD_PG_WIN_ON_BLEND,
	       "%s", "a glide step keeps the blend bit");
	/* value-edit state entered in the fade: the handle has the bit too; the fade ends meanwhile
	 */
	EXPECT(osd_page_edit(x->row, true) == E_OK, "%s", "edit on");
	osd_blend(0x26u, OSD_BLEND_CARD);
	(void)play(&most);
	for (dir = 0u; dir < 3u; dir++) {
		static const uint8_t wn[3] = { OSD_PG_WIN_PILL, OSD_PG_BAR_HANDLE, 0u };
		uint8_t k = dir == 2u ? n : wn[dir];

		/* the value-edit state has no pill, the least value no fill: their windows are off
		 */
		EXPECT(win[(OSD_PG_WIN_BASE + (k + 1u) * OSD_PG_WIN_WORDS) * OSD_WORD_BYTES - 1u] ==
			       (k == OSD_PG_BAR_HANDLE ? OSD_PG_WIN_ON : 0u),
		       "window %u at rest after a fade that ended while the list played", k);
	}
	EXPECT(osd_page_bars(0u) == 0u, "%s", "a state change ends the glide");
	EXPECT(outside == 0u, "%s", "outside == 0u");

	/*
	 * a cursor move made ready holds the round ends as they are: the bars wait for it, and the
	 * page ends as with the value first and the move after it
	 */
	for (dir = 0u; dir < 2u; dir++) {
		reset_model();
		EXPECT(osd_page_open(exp_prog[x->prog].page, OSD_ORIENT_0) == E_OK, "%s", "open");
		(void)play(&most);
		(void)value_jump(x->row, x->first);
		/* another row of the menu's cursor (one with a select record) */
		px = osd_page_selected() == x->row ? OSD_PG_ROW_PICTURE_SHARPNESS : x->row;
		if (dir == 0u) {
			(void)value_jump(x->row, last);
			EXPECT(osd_page_select((uint8_t)px) == E_OK, "%s", "move");
		} else {
			EXPECT(osd_page_value(x->row, last) == E_OK, "%s", "value");
			EXPECT(osd_page_select_prep((uint8_t)px) == E_OK, "%s", "prep");
			wr = data_wr;
			EXPECT(osd_page_bars(1u) != 0u && data_wr == wr, "%s",
			       "no bar moves before the move is written");
			EXPECT(osd_page_select_lists() == E_OK, "%s", "lists");
			osd_page_select_put();
			EXPECT(osd_page_bars(OSD_PAGE_BARS_JUMP) == 0u, "%s", "the bars go on");
		}
		s1[dir] = crc32(sram, sizeof(sram));
		w1[dir] = crc32(win, sizeof(win));
	}
	EXPECT(s1[0] == s1[1] && w1[0] == w1[1], "%s", "the same page either way");
}

/* the origin (h in position steps, v in lines) the position registers hold now */
static void origin_now(uint16_t *h, uint16_t *v)
{
	*h = (uint16_t)((uint16_t)REG_VGET(OSD_POS_STEP_HPOS_TOP,
					   reg_mem[OSD_POS_STEP_HPOS_TOP_REG])
				<< (OSD_POS_EN_HPOS_LO_WIDTH + OSD_POS_H_HPOS_MID_WIDTH) |
			(uint16_t)REG_VGET(OSD_POS_H_HPOS_MID, reg_mem[OSD_POS_H_HPOS_MID_REG])
				<< OSD_POS_EN_HPOS_LO_WIDTH |
			REG_VGET(OSD_POS_EN_HPOS_LO, reg_mem[OSD_POS_EN_HPOS_LO_REG]));
	*v = (uint16_t)((uint16_t)REG_VGET(OSD_POS_V_VPOS_HI, reg_mem[OSD_POS_V_VPOS_HI_REG])
				<< OSD_POS_EN_VPOS_LO_WIDTH |
			REG_VGET(OSD_POS_EN_VPOS_LO, reg_mem[OSD_POS_EN_VPOS_LO_REG]));
}

/*
 * program @i placed and moved to every preset: the position registers take the generator's origin
 * of that preset (STYLE.md "Position"), and nothing else of the page changes
 */
static void test_moves(unsigned int i)
{
	const uint8_t p_shift = 7u; /* 1280x720 50 Hz on 2048x1536 */
	uint8_t p;
	uint16_t h;
	uint16_t v;
	uint32_t s0 = crc32(sram, sizeof(sram));
	uint32_t w0 = crc32(win, sizeof(win));

	osd_page_place();
	EXPECT(reg_mem[OSD_GLOBAL_VOFF_REG] == OSD_FIX_GLOBAL_VOFF, "%s",
	       "no shift of the display timing: the offset of the free run");
	osd_shift(p_shift);
	for (p = 0u; p < OSD_PG_PLACES; p++) {
		EXPECT(osd_page_move(p) == E_OK, "%s", "osd_page_move(p) == E_OK");
		origin_now(&h, &v);
		EXPECT(h == exp_place[i][p][0] && v == exp_place[i][p][1], "program %u preset %u",
		       i, p);
		EXPECT(reg_mem[OSD_GLOBAL_VOFF_REG] == OSD_FIX_GLOBAL_VOFF + p_shift, "%s",
		       "a move keeps the shift of the display timing");
	}
	osd_shift(0u);
	EXPECT(reg_mem[OSD_GLOBAL_VOFF_REG] == OSD_FIX_GLOBAL_VOFF, "%s", "the shift ends at once");
	EXPECT(osd_page_move(OSD_PG_PLACES) == E_ARG, "%s",
	       "osd_page_move(OSD_PG_PLACES) == E_ARG");
	EXPECT(crc32(sram, sizeof(sram)) == s0 && crc32(win, sizeof(win)) == w0, "%s",
	       "a move writes no SRAM or window word");
}

/* the pages on the menu's card, as MENU_CARD() of svc/svc_osd.c */
static bool menu_card(uint8_t page)
{
	return page < OSD_PG_PAGE_NOSIG && page != OSD_PG_PAGE_QUICK && page != OSD_PG_PAGE_SIGNAL;
}

/* the page shown before @page: the next one on the menu's card */
static uint8_t page_before(uint8_t page)
{
	do
		page = (uint8_t)((page + 1u) % OSD_PG_PAGES);
	while (!menu_card(page));
	return page;
}

/*
 * a page change behind the card (osd_page_shut, BL-623): after another menu page the card alone is
 * left, the next page's program, a value and a row of it reach neither a window record nor the
 * first row command. osd_page_ready() moves the windows but leaves them off and the text away, and
 * osd_page_unshut() gives the same OSD memory, windows, palette and corners as the page shown the
 * plain way
 */
static void test_shut(void)
{
	static uint8_t was[EXP_WIN_BYTES];
	static uint8_t plain_sram[EXP_SRAM_BYTES];
	static uint8_t plain_win[EXP_WIN_BYTES];
	const unsigned int rec = OSD_PG_WIN_WORDS * OSD_WORD_BYTES;
	const unsigned int card = OSD_PG_WIN_BASE * OSD_WORD_BYTES;
	unsigned long most;
	unsigned int b;
	unsigned int i;
	unsigned int j;
	unsigned int k;
	uint8_t row;
	uint8_t rows;

	for (i = 0u; i < N_PROG; i++) {
		const struct exp_prog *e = &exp_prog[i];

		if (!menu_card(e->page))
			continue;
		for (j = 0u; j < N_VAL && exp_val[j].prog != i; j++)
			;
		for (k = 0u; k < 2u; k++) {
			reset_model();
			/* the page before, both ways: what it leaves in the unused records stays */
			EXPECT(osd_page_open(page_before(e->page), e->orient) == E_OK, "%s",
			       "the page before");
			(void)play(&most);
			osd_page_place();
			memset(sram, 0, sizeof(sram));
			if (k != 0u) {
				osd_page_shut();
				EXPECT(osd_page_is_shut() != 0u, "%s", "shut");
				memcpy(was, win, sizeof(was));
				rows = 0u;
				for (b = card + rec; b < card + OSD_PG_WINDOWS * rec; b++)
					rows |= win[b];
				EXPECT(rows == 0u, "%s", "every window but the card is off");
				EXPECT(sram[0] == 0u && reg_mem[OSD_REMAP_ROWS_REG] == 0u, "%s",
				       "no row of text");
			}
			EXPECT(osd_page_open(e->page, e->orient) == E_OK, "%s", "open");
			(void)play(&most);
			osd_page_place();
			if (j < N_VAL)
				EXPECT(value_jump(exp_val[j].row, exp_val[j].value) == E_OK, "%s",
				       "a value behind the card");
			for (row = 0u; row < 32u; row++)
				if (row != osd_page_selected() && osd_page_select(row) == E_OK)
					break;
			if (k == 0u) {
				memcpy(plain_sram, sram, sizeof(sram));
				memcpy(plain_win, win, sizeof(win));
				continue;
			}
			EXPECT(!memcmp(was, win, sizeof(was)), "program %u: a window changed", i);
			EXPECT(sram[0] == 0u && sram[1] == 0u && sram[2] == 0u, "program %u: text",
			       i);
			EXPECT(reg_mem[OSD_REMAP_ROWS_REG] == 0u, "program %u: turned text", i);
			osd_page_unshut();
			EXPECT(osd_page_is_shut() != 0u, "%s", "not before it is ready");
			EXPECT(osd_page_ready(e->page) == 1u && osd_page_move(0u) == E_OK, "%s",
			       "ready");
			EXPECT(osd_page_ready(e->page) == 0u, "%s", "once");
			EXPECT(osd_dir.s.line.have == 0u, "%s", "no text of a bottom line yet");
			if (j < N_VAL) {
				EXPECT(value_jump(exp_val[j].row, exp_val[j].value) == E_OK, "%s",
				       "the value again");
				EXPECT(osd_page_ready(e->page) == 1u && osd_page_move(0u) == E_OK,
				       "%s", "a value takes it back");
			}
			rows = 0u;
			for (b = card + rec; b < card + OSD_PG_WINDOWS * rec; b += rec)
				rows |= win[b + rec - 1u];
			EXPECT(rows == 0u, "program %u: a window went on", i);
			EXPECT(!memcmp(&was[card], &win[card], rec), "program %u: the card", i);
			EXPECT(sram[0] == 0u && reg_mem[OSD_REMAP_ROWS_REG] == 0u,
			       "program %u: text before its time", i);
			osd_page_unshut();
			EXPECT(osd_page_is_shut() == 0u, "%s", "open again");
			EXPECT(!memcmp(plain_sram, sram, sizeof(sram)), "program %u: memory", i);
			EXPECT(!memcmp(plain_win, win, sizeof(win)), "program %u: windows", i);
			EXPECT(crc32(lut, sizeof(lut)) == e->lut, "program %u: palette", i);
			osd_page_unshut();
			EXPECT(!memcmp(plain_win, win, sizeof(win)), "%s", "once is enough");
		}
	}
}

/* the pill of a pressed row: one byte of its window, and back */
static void test_press(void)
{
	const unsigned int at = (OSD_PG_WIN_BASE + (OSD_PG_WIN_PILL + 1u) * OSD_PG_WIN_WORDS - 1u) *
					OSD_WORD_BYTES +
				1u;
	unsigned long most;
	uint32_t w;

	reset_model();
	EXPECT(osd_page_open(OSD_PG_PAGE_MENU, OSD_ORIENT_0) == E_OK, "%s", "open");
	osd_page_press(1u);
	EXPECT(win[at] == 0u, "%s", "not while the program plays");
	(void)play(&most);
	w = crc32(win, sizeof(win));
	EXPECT(win[at] == OSD_PG_PILL_COL, "%s", "the pill at rest");
	osd_page_press(1u);
	EXPECT(win[at] == OSD_PG_PILL_DOWN_COL, "%s", "pressed");
	osd_page_press(0u);
	EXPECT(crc32(win, sizeof(win)) == w, "%s", "as before");
}

static void test_programs(void)
{
	unsigned int i;
	unsigned int j;
	unsigned int steps;
	unsigned long most;
	unsigned long worst = 0u;

	for (i = 0u; i < N_PROG; i++) {
		const struct exp_prog *e = &exp_prog[i];

		reset_model();
		EXPECT(osd_page_open(e->page, e->orient) == E_OK, "%s",
		       "osd_page_open(e->page, e->orient) == E_OK");
		steps = play(&most);
		EXPECT(osd_page_err() == E_OK, "%s", "osd_page_err() == E_OK");
		/* svc_osd rebuild(): a program never ends in its first step */
		EXPECT(steps >= 2u, "%s", "steps >= 2u");
		EXPECT(outside == 0u, "%s", "outside == 0u");
		EXPECT(crc32(sram, sizeof(sram)) == e->sram, "%s",
		       "crc32(sram, sizeof(sram)) == e->sram");
		EXPECT(crc32(win, sizeof(win)) == e->win, "%s",
		       "crc32(win, sizeof(win)) == e->win");
		EXPECT(crc32(lut, sizeof(lut)) == e->lut, "%s",
		       "crc32(lut, sizeof(lut)) == e->lut");
		EXPECT(crc32(&reg_mem[OSD_PG_REGS_FIRST], OSD_PG_REGS_BYTES) == e->regs, "%s",
		       "crc32(&reg_mem[OSD_PG_REGS_FIRST], OSD_PG_REGS_BYTES) == e->regs");
		if (most > worst)
			worst = most;
		for (j = 0u; j < N_VAL; j++) {
			if (exp_val[j].prog != i)
				continue;
			EXPECT(value_jump(exp_val[j].row, exp_val[j].value) == E_OK, "%s",
			       "osd_page_value(exp_val[j].row, exp_val[j].value) == E_OK");
			EXPECT(crc32(sram, sizeof(sram)) == exp_val[j].sram, "%s",
			       "crc32(sram, sizeof(sram)) == exp_val[j].sram");
			EXPECT(crc32(win, sizeof(win)) == exp_val[j].win,
			       "program %u row %u value %u: the bar window", i, exp_val[j].row,
			       exp_val[j].value);
		}
		for (j = 0u; j < N_WALK; j++) {
			if (exp_walk[j].prog == i)
				test_walk(&exp_walk[j], false, exp_walk[j].list);
		}
		for (j = 0u; j < N_EDIT; j++) {
			if (exp_edit[j].prog != i)
				continue;
			test_edit(&exp_edit[j], &most);
			worst = most > worst ? most : worst;
			/* the row keeps its last value: the built values again for the next one */
			EXPECT(osd_page_open(e->page, e->orient) == E_OK, "%s", "open again");
			(void)play(&most);
		}
		for (j = 0u; j < N_WALK; j++) {
			if (exp_walk[j].prog == i && exp_walk[j].edit != 0u)
				test_walk(&exp_walk[j], true, exp_walk[j].edit);
		}
		test_moves(i);
		printf("program %u (page %u, orient %u): %u steps, most %lu data writes per step\n",
		       i, e->page, e->orient, steps, most);
	}
	/*
	 * a step writes at most OSD_PG_STEP_BYTES at the price of plain bytes (four for one) and
	 * one run past them, or OSD_PG_STEP_TILES tiles of a text
	 */
	EXPECT(worst <= OSD_PG_STEP_TILES * OSD_TILE_BYTES, "%lu data writes in one step", worst);
	EXPECT(4u * OSD_PG_STEP_BYTES + OSD_TILE_ZR_RUN <= OSD_PG_STEP_TILES * OSD_TILE_BYTES, "%s",
	       "the plain bytes of a step are fewer than its tiles");
}

/*
 * the info page at 0 with every section of sink @sink given sink @to and target @addr, played from
 * its first section: the player refuses those sections and osd_page_err() says E_ARG
 */
static void refuse_sec(uint8_t sink, uint8_t to, uint16_t addr)
{
	unsigned long most;
	uint8_t *what;
	uint8_t s;
	uint16_t at;

	reset_model();
	EXPECT(osd_page_open(OSD_PG_PAGE_MENU, OSD_ORIENT_0) == E_OK, "%s",
	       "osd_page_open(OSD_PG_PAGE_MENU, OSD_ORIENT_0) == E_OK");
	for (s = 0u; s < osd_dir.b[OSD_PG_AT_NSEC]; s++) {
		at = (uint16_t)(OSD_PG_DIR_HEAD + s * OSD_PG_SEC_BYTES);
		what = &osd_dir.b[at + OSD_PG_SEC_AT_WHAT];
		if ((*what & OSD_PG_SEC_SINK_MASK) == sink) {
			*what = (uint8_t)((*what & (uint8_t)~OSD_PG_SEC_SINK_MASK) | to);
			osd_dir.b[at + OSD_PG_SEC_AT_ADDR] = HI8(addr);
			osd_dir.b[at + OSD_PG_SEC_AT_ADDR + 1u] = LO8(addr);
		}
	}
	osd_st.sec = 0u;
	sec_begin();
	(void)play(&most);
	EXPECT(osd_page_err() == E_ARG, "%s", "osd_page_err() == E_ARG");
}

/*
 * a section list of a compact card that does not read whole: E_ARG, then E_ORDER until open (the
 * lists of a row's change are empty)
 */
static void test_edit_broken(void)
{
	const struct exp_edit *x = &exp_edit[0];
	const uint8_t card = exp_comp[0].row | OSD_PG_ROW_COMPACT;
	uint8_t page = (uint8_t)(x->prog / OSD_PG_ORIENTS);
	uint8_t orient = (uint8_t)(x->prog % OSD_PG_ORIENTS);
	unsigned long most;
	uint32_t list_sram;

	EXPECT(exp_comp[0].prog == x->prog, "%s", "a card and a change of one program");

	reset_model();
	EXPECT(osd_page_open(page, orient) == E_OK, "%s", "osd_page_open(page, orient) == E_OK");
	(void)play(&most);
	list_sram = crc32(sram, sizeof(sram));
	cut_armed = true;
	EXPECT(osd_page_edit(card, true) == E_ARG, "%s", "osd_page_edit(card, true) == E_ARG");
	cut_armed = false;
	EXPECT(osd_page_step() && crc32(sram, sizeof(sram)) == list_sram, "%s",
	       "osd_page_step() && crc32(sram, sizeof(sram)) == list_sram");
	EXPECT(osd_page_edit(x->row, true) == E_ORDER, "%s",
	       "osd_page_edit(x->row, true) == E_ORDER");
	EXPECT(osd_page_edit(x->row, false) == E_ORDER, "%s",
	       "osd_page_edit(x->row, false) == E_ORDER");
	EXPECT(osd_page_edit_ask(x->row, true) == E_ORDER, "%s", "ask after a broken list");
	EXPECT(osd_page_open(page, orient) == E_OK, "%s", "osd_page_open(page, orient) == E_OK");
	(void)play(&most);
	EXPECT(osd_page_edit(x->row, true) == E_OK, "%s", "osd_page_edit(x->row, true) == E_OK");
	(void)play(&most);
	EXPECT(crc32(sram, sizeof(sram)) == x->sram_on, "%s",
	       "crc32(sram, sizeof(sram)) == x->sram_on");
}

static void test_guards(void)
{
	uint8_t s;
	unsigned long most;
	uint16_t at;

	/* a value change while a program plays: E_ORDER, nothing written */
	reset_model();
	EXPECT(osd_page_open(OSD_PG_PAGE_PICTURE, OSD_ORIENT_0) == E_OK, "%s",
	       "osd_page_open(OSD_PG_PAGE_PICTURE, OSD_ORIENT_0) == E_OK");
	EXPECT(osd_page_value(1u, 40u) == E_ORDER, "%s", "osd_page_value(1u, 40u) == E_ORDER");
	/* a register section aimed outside the corner profile window writes no register */
	reset_model();
	EXPECT(osd_page_open(OSD_PG_PAGE_MENU, OSD_ORIENT_0) == E_OK, "%s",
	       "osd_page_open(OSD_PG_PAGE_MENU, OSD_ORIENT_0) == E_OK");
	for (s = 0u; s < osd_dir.b[OSD_PG_AT_NSEC]; s++) {
		at = (uint16_t)(OSD_PG_DIR_HEAD + s * OSD_PG_SEC_BYTES);
		if ((osd_dir.b[at + OSD_PG_SEC_AT_WHAT] & OSD_PG_SEC_SINK_MASK) ==
		    OSD_PG_SINK_REGS) {
			osd_dir.b[at + OSD_PG_SEC_AT_ADDR] = HI8(OSD_PG_REGS_FIRST - 1u);
			osd_dir.b[at + OSD_PG_SEC_AT_ADDR + 1u] = LO8(OSD_PG_REGS_FIRST - 1u);
		}
	}
	(void)play(&most);
	EXPECT(osd_page_err() == E_ARG, "%s", "osd_page_err() == E_ARG");
	for (at = 0u; at < OSD_PG_REGS_BYTES + 1u; at++)
		EXPECT(reg_mem[OSD_PG_REGS_FIRST - 1u + at] == 0u, "%s",
		       "reg_mem[OSD_PG_REGS_FIRST - 1u + at] == 0u");
	/*
	 * each refusal branch of sec_begin(): register target past the window, colour table start
	 * past the last entry, unknown sink
	 */
	refuse_sec(OSD_PG_SINK_REGS, OSD_PG_SINK_REGS, OSD_PG_REGS_FIRST + OSD_PG_REGS_BYTES);
	refuse_sec(OSD_PG_SINK_LUT, OSD_PG_SINK_LUT, REG_FMAX(OSD_LUT_ADDR_INDEX) + 1u);
	for (at = 0u; at < sizeof(lut); at++)
		EXPECT(lut[at] == 0u, "%s", "lut[at] == 0u");
	refuse_sec(OSD_PG_SINK_REGS, OSD_PG_SEC_SINK_MASK, OSD_PG_REGS_FIRST);
	/* a directory with more sections than the generator makes: refused */
	EXPECT(osd_page_open(OSD_PG_PAGES, OSD_ORIENT_0) == E_ARG, "%s",
	       "osd_page_open(OSD_PG_PAGES, OSD_ORIENT_0) == E_ARG");
}

/*
 * compact card of a picture item (USER Amendment 15) over a changed value of another range row:
 * on, a value change of the item in the card, off; the `off` list writes the list page at the menu
 * values and values_back() gives every range row its shown value again, so SRAM and windows equal
 * the list page with both changes made in place (the focus row's windows unchanged)
 */
static void test_compact_back(void)
{
	unsigned int i;
	unsigned int j;
	unsigned long most;
	const struct exp_val *a;
	const struct exp_val *b;
	uint32_t want_sram;
	uint32_t want_win;
	unsigned int seen = 0u;

	for (i = 0u; i < N_PROG; i++) {
		/* every orientation holds the compact cards (gen_osd_page.py page_program) */
		if (exp_prog[i].page != OSD_PG_PAGE_PICTURE)
			continue;
		a = NULL;
		b = NULL;
		for (j = 0u; j < N_VAL; j++) {
			if (exp_val[j].prog != i)
				continue;
			if (!a)
				a = &exp_val[j];
			else if (!b && exp_val[j].row != a->row)
				b = &exp_val[j];
		}
		EXPECT(a && b, "%s", "two range rows with value changes on the picture page");
		if (!a || !b)
			continue;
		reset_model();
		EXPECT(osd_page_open(exp_prog[i].page, exp_prog[i].orient) == E_OK, "%s", "open");
		(void)play(&most);
		EXPECT(value_jump(a->row, a->value) == E_OK, "%s", "value a in place");
		EXPECT(value_jump(b->row, b->value) == E_OK, "%s", "value b in place");
		want_sram = crc32(sram, sizeof(sram));
		want_win = crc32(win, sizeof(win));

		reset_model();
		EXPECT(osd_page_open(exp_prog[i].page, exp_prog[i].orient) == E_OK, "%s", "open");
		(void)play(&most);
		EXPECT(value_jump(a->row, a->value) == E_OK, "%s", "value a before the card");
		EXPECT(osd_page_edit((uint8_t)(b->row | OSD_PG_ROW_COMPACT), true) == E_OK, "%s",
		       "compact card of row b on");
		(void)play(&most);
		EXPECT(osd_page_err() == E_OK, "%s", "osd_page_err() == E_OK");
		EXPECT(value_jump(b->row, b->value) == E_OK, "%s", "value b inside the card");
		EXPECT(osd_page_edit((uint8_t)(b->row | OSD_PG_ROW_COMPACT), false) == E_OK, "%s",
		       "compact card of row b off");
		(void)play(&most);
		EXPECT(osd_page_err() == E_OK, "%s", "osd_page_err() == E_OK");
		EXPECT(outside == 0u, "%s", "outside == 0u");
		EXPECT(crc32(sram, sizeof(sram)) == want_sram, "%s",
		       "values_back: every range row at its shown value");
		EXPECT(crc32(win, sizeof(win)) == want_win, "%s",
		       "values_back: the list windows, focus row kept");
		seen++;
	}
	EXPECT(seen == OSD_PG_ORIENTS, "%s", "the picture page at every orientation");
}

/*
 * every compact card on, from the opened page at its menu values: SRAM and windows equal the
 * generator's compact scene: the item's row in its not-selected look, no pill (spec/osd/STYLE.md
 * "Highlight only in the menu"; the row's value cells drawn by the player, vrec_look)
 */
static void test_compact_look(void)
{
	unsigned int i;
	unsigned long most;
	const struct exp_comp *x;

	/* the picture items of the pages Picture, Colour settings and White balance */
	EXPECT(N_COMP == (5u + 4u + 7u) * OSD_PG_ORIENTS, "%s",
	       "every picture item at every orientation");
	for (i = 0u; i < N_COMP; i++) {
		x = &exp_comp[i];
		reset_model();
		EXPECT(osd_page_open(exp_prog[x->prog].page, exp_prog[x->prog].orient) == E_OK,
		       "%s", "open");
		(void)play(&most);
		EXPECT(osd_page_edit((uint8_t)(x->row | OSD_PG_ROW_COMPACT), true) == E_OK, "%s",
		       "compact card on");
		(void)play(&most);
		EXPECT(osd_page_err() == E_OK && outside == 0u, "%s", "played inside the page");
		EXPECT(crc32(sram, sizeof(sram)) == x->sram, "%s", "compact: SRAM of its scene");
		EXPECT(crc32(win, sizeof(win)) == x->win, "%s", "compact: windows, the pill off");
		/*
		 * the service turns the page again after the list: at 270 the remap walks the map
		 * down to the card's end, after `off` and on a page opened anew every row
		 * (0x3A3E; a wrong total draws nothing or another place)
		 */
		osd_orientation(exp_prog[x->prog].orient);
		EXPECT(reg_mem[OSD_REMAP_ROWS_REG] == x->total, "card: row total %u of %u",
		       reg_mem[OSD_REMAP_ROWS_REG], x->total);
		EXPECT(osd_page_edit((uint8_t)(x->row | OSD_PG_ROW_COMPACT), false) == E_OK, "%s",
		       "compact card off");
		(void)play(&most);
		osd_orientation(exp_prog[x->prog].orient);
		EXPECT(reg_mem[OSD_REMAP_ROWS_REG] == x->all, "list: row total %u of %u",
		       reg_mem[OSD_REMAP_ROWS_REG], x->all);
		/* as the menu opens it: from its own row selected (the unit's cells left that look)
		 */
		EXPECT(osd_page_select(x->row) == E_OK, "%s", "the card's row selected");
		EXPECT(osd_page_edit((uint8_t)(x->row | OSD_PG_ROW_COMPACT), true) == E_OK, "%s",
		       "compact card on again");
		(void)play(&most);
		EXPECT(crc32(sram, sizeof(sram)) == x->sram, "row %u: %s", x->row,
		       "SRAM of the card from its row selected");
		EXPECT(osd_page_open(exp_prog[x->prog].page, exp_prog[x->prog].orient) == E_OK,
		       "%s", "open over a card");
		osd_orientation(exp_prog[x->prog].orient);
		EXPECT(reg_mem[OSD_REMAP_ROWS_REG] == x->all, "opened page: row total %u of %u",
		       reg_mem[OSD_REMAP_ROWS_REG], x->all);
	}
}

/*
 * osd_page_select() (BL-185 item 3): every select record but the built row's, from the built page:
 * SRAM and windows equal a fresh layout with that row selected, back to the built row = the built
 * program again, and a range item's last value in its selected look = that layout at that value.
 * Guards: E_ORDER while a program plays and in a change state; E_ARG for a row without a record; a
 * change state and a compact card give the selection back
 */
static void test_select(void)
{
	unsigned int i;
	unsigned long most;
	const struct exp_sel *x;
	const struct exp_prog *pr;
	uint8_t page;
	uint8_t orient;
	unsigned int edits = 0u;

	EXPECT(N_SEL != 0u, "%s", "select records in the stream");
	for (i = 0u; i < N_SEL; i++) {
		x = &exp_sel[i];
		pr = &exp_prog[x->prog];
		page = pr->page;
		orient = pr->orient;
		reset_model();
		EXPECT(osd_page_open(page, orient) == E_OK, "%s", "open");
		EXPECT(osd_page_select(x->row) == E_ORDER, "%s", "select while the program plays");
		(void)play(&most);
		EXPECT(osd_st.sel == x->built, "%s", "opens built");
		EXPECT(osd_page_select(0u) == E_ARG, "%s", "the title row has no select record");
		EXPECT(osd_page_select(x->built) == E_OK, "%s", "the row shown: nothing to do");
		EXPECT(osd_page_select(x->row) == E_OK && osd_st.sel == x->row, "%s", "select");
		EXPECT(outside == 0u, "%s", "select writes inside the memories");
		EXPECT(crc32(sram, sizeof(sram)) == x->sram,
		       "prog %u row %u: SRAM of the fresh layout", x->prog, x->row);
		EXPECT(crc32(win, sizeof(win)) == x->win,
		       "prog %u row %u: windows of the fresh layout", x->prog, x->row);
		if (osd_page_edit_ask(x->row, true) == E_OK) {
			EXPECT(osd_page_edit(x->row, true) == E_OK, "%s", "change on");
			(void)play(&most);
			EXPECT(osd_page_edit(x->row, false) == E_OK, "%s", "change off");
			(void)play(&most);
			EXPECT(osd_st.sel == x->row && crc32(sram, sizeof(sram)) == x->sram &&
				       crc32(win, sizeof(win)) == x->win,
			       "prog %u row %u: selected again after its change", x->prog, x->row);
			edits++;
		}
		EXPECT(osd_page_select(x->built) == E_OK, "%s", "back to the built row");
		EXPECT(crc32(sram, sizeof(sram)) == pr->sram && crc32(win, sizeof(win)) == pr->win,
		       "prog %u row %u: back = the built page", x->prog, x->row);
		EXPECT(osd_page_select(x->row) == E_OK, "%s", "select again");
		if (x->value != 0xFFu) {
			EXPECT(value_jump(x->row, x->value) == E_OK, "%s", "value in the new look");
			EXPECT(crc32(win, sizeof(win)) == x->win_val,
			       "prog %u row %u: the bar in the selected look", x->prog, x->row);
			EXPECT(crc32(sram, sizeof(sram)) == x->sram_val,
			       "prog %u row %u: the value drawn in the selected look", x->prog,
			       x->row);
		}
	}
	EXPECT(edits != 0u, "%s", "rows with a change state");

	/* change state up: no select */
	x = &exp_sel[0];
	while (exp_prog[x->prog].page != OSD_PG_PAGE_PICTURE)
		x++;
	pr = &exp_prog[x->prog];
	reset_model();
	EXPECT(osd_page_open(pr->page, pr->orient) == E_OK, "%s", "open");
	(void)play(&most);
	EXPECT(osd_page_edit(x->built, true) == E_OK, "%s", "edit on");
	(void)play(&most);
	EXPECT(osd_page_select(x->row) == E_ORDER, "%s", "no select in value-edit state");
	EXPECT(osd_page_edit(x->built, false) == E_OK, "%s", "edit off");
	(void)play(&most);
	EXPECT(osd_page_select(x->row) == E_OK, "%s", "select after the edit state");
	EXPECT(osd_page_edit((uint8_t)(x->row | OSD_PG_ROW_COMPACT), true) == E_OK, "%s",
	       "compact card of the selected row");
	(void)play(&most);
	EXPECT(osd_page_edit((uint8_t)(x->row | OSD_PG_ROW_COMPACT), false) == E_OK, "%s",
	       "compact card off");
	(void)play(&most);
	EXPECT(osd_st.sel == x->row && crc32(sram, sizeof(sram)) == x->sram &&
		       crc32(win, sizeof(win)) == x->win,
	       "%s", "after the card: its row selected again, the fresh layout");
}

/*
 * the cursor move in three calls (osd3 p4b): osd_page_select_prep / _lists write nothing (no port
 * data), the put gives the fresh layout of osd_page_select()
 * (there and back for every record); while a move is made ready the verbs that share the tile
 * buffer answer E_ORDER; out-of-order calls and osd_page_open() drop nothing they should not
 */
static void test_select_split(void)
{
	unsigned int i;
	unsigned long most;
	unsigned long wr;
	const struct exp_sel *x;
	const struct exp_prog *pr;

	for (i = 0u; i < N_SEL; i++) {
		x = &exp_sel[i];
		pr = &exp_prog[x->prog];
		reset_model();
		EXPECT(osd_page_open(pr->page, pr->orient) == E_OK, "%s", "open");
		(void)play(&most);
		EXPECT(osd_page_select_lists() == E_ORDER, "%s", "lists without the rows");
		wr = data_wr;
		osd_page_select_put(); /* nothing made ready: nothing written */
		EXPECT(osd_page_select_prep(x->built) == E_OK && osd_st.mv == MV_NONE, "%s",
		       "the row shown: no move");
		EXPECT(osd_page_select_prep(x->row) == E_OK && osd_page_selected() == x->row, "%s",
		       "rows made ready");
		EXPECT(osd_page_value(x->row, 0u) == E_ORDER &&
			       osd_page_select(x->row) == E_ORDER &&
			       osd_page_select_prep(x->built) == E_ORDER &&
			       osd_page_edit_ask(x->built, true) == E_ORDER,
		       "%s", "a move made ready: the tile buffer is taken");
		osd_page_select_put(); /* lists not read yet: nothing written */
		EXPECT(osd_page_select_lists() == E_OK, "%s", "lists read");
		EXPECT(data_wr == wr, "prog %u row %u: nothing written before the put", x->prog,
		       x->row);
		EXPECT(osd_page_select_lists() == E_ORDER, "%s", "lists read once");
		osd_page_select_put();
		EXPECT(data_wr > wr && outside == 0u, "%s", "the put writes inside the memories");
		EXPECT(crc32(sram, sizeof(sram)) == x->sram && crc32(win, sizeof(win)) == x->win,
		       "prog %u row %u: the put = the fresh layout", x->prog, x->row);
		wr = data_wr;
		osd_page_select_put();
		EXPECT(data_wr == wr, "%s", "written once");
		EXPECT(osd_page_select_prep(x->built) == E_OK && osd_page_select_lists() == E_OK,
		       "%s", "the move back made ready");
		osd_page_select_put();
		EXPECT(crc32(sram, sizeof(sram)) == pr->sram && crc32(win, sizeof(win)) == pr->win,
		       "prog %u row %u: back = the built page", x->prog, x->row);
		/* osd_page_open() drops a move made ready */
		EXPECT(osd_page_select_prep(x->row) == E_OK, "%s", "rows again");
		EXPECT(osd_page_open(pr->page, pr->orient) == E_OK && osd_st.mv == MV_NONE, "%s",
		       "open drops the move");
	}
}

/* one SRAM word of the model equals @w (OSD_WORD_BYTES bytes) */
static bool sram_word_is(uint16_t addr, const uint8_t *w)
{
	return (uint32_t)addr * OSD_WORD_BYTES + OSD_WORD_BYTES <= sizeof(sram) &&
	       memcmp(&sram[(uint32_t)addr * OSD_WORD_BYTES], w, OSD_WORD_BYTES) == 0;
}

/*
 * osd_page_digits() of a live row of the details page: each cell's SRAM word takes the word of
 * its code (the digit table's words and codes, read through bank 2); refusals: a program still
 * playing, a row without a digit record, a code past the table
 */
static void test_digits(void)
{
	uint8_t codes[OSD_PG_DIGIT_CELLS];
	unsigned long most;
	uint8_t k;
	uint8_t n;
	uint8_t want[OSD_WORD_BYTES];
	uint16_t wa;
	uint16_t at;

	reset_model();
	EXPECT(osd_page_open(OSD_PG_PAGE_DETAILS, OSD_ORIENT_0) == E_OK, "%s", "open details");
	memset(codes, 0, sizeof(codes));
	EXPECT(osd_page_digits(OSD_PG_ROW_DETAILS_RESOLUTION, codes) == E_ORDER, "%s",
	       "digits while the program plays: E_ORDER");
	(void)play(&most);
	for (k = 0u; k < OSD_PG_SPAN_DETAILS_RESOLUTION; k++)
		codes[k] = (uint8_t)((k * 3u + 1u) % OSD_PG_DIGIT_STRIP);
	EXPECT(osd_page_digits(OSD_PG_ROW_DETAILS_RESOLUTION, codes) == E_OK, "%s",
	       "digits of the resolution row");
	n = osd_rd.buf[OSD_PG_DIG_AT_CELLS];
	EXPECT(n == OSD_PG_SPAN_DETAILS_RESOLUTION, "%s", "the record's cells = the row's span");
	for (k = 0u; k < n; k++) {
		wa = U16(osd_rd.tile[DIG_WORDS_AT + k * OSD_PG_VAL_WORD_BYTES],
			 osd_rd.tile[DIG_WORDS_AT + k * OSD_PG_VAL_WORD_BYTES + 1u]);
		at = U16(osd_rd.buf[OSD_PG_DIG_AT_CODES], osd_rd.buf[OSD_PG_DIG_AT_CODES + 1u]);
		osd_cells(want, at + codes[k], 1u, OSD_PG_ROLE_VALUE);
		EXPECT(sram_word_is(wa, want), "cell %u: the SRAM word of its code", k);
	}
	EXPECT(outside == 0u, "%s", "outside == 0u");
	EXPECT(osd_page_digits(OSD_PG_ROW_DETAILS_POLARITY, codes) == E_ARG, "%s",
	       "a row without a digit record: E_ARG");
	codes[0] = OSD_PG_DIGIT_CODES;
	EXPECT(osd_page_digits(OSD_PG_ROW_DETAILS_RESOLUTION, codes) == E_ARG, "%s",
	       "a code past the digit table: E_ARG");
}

/* a page opened while a text entry of another program is half put: only the new page's tiles come
 */
static void test_text_cut(void)
{
	unsigned int cut = 0u;
	unsigned long most;
	uint8_t k;

	reset_model();
	EXPECT(osd_page_open(OSD_PG_PAGE_PICTURE, OSD_ORIENT_0) == E_OK, "%s", "open picture");
	for (k = 0u; k < 100u && osd_st.left < 2u; k++)
		(void)osd_page_step();
	cut = osd_st.left;
	EXPECT(cut >= 2u, "%s", "a text entry with tiles left");
	EXPECT(osd_page_open(exp_prog[0].page, exp_prog[0].orient) == E_OK, "%s", "open");
	memset(sram, 0, sizeof(sram));
	(void)play(&most);
	EXPECT(crc32(sram, sizeof(sram)) == exp_prog[0].sram, "%s", "the new page alone");
}

/* the pool readers end with their bank's part: fewer bytes at its end, none past it */
static void test_pool_ends(void)
{
	osd_rd.n = OSD_PG_READ_BYTES;
	osd_rd.off = OSD_TILE_POOL_SIZE - 1u;
	EXPECT(osd_pool_read() == 1u && osd_rd.buf[0] == osd_tile_pool[OSD_TILE_POOL_SIZE - 1u],
	       "%s", "bank 3: the last byte");
	osd_rd.off = OSD_TILE_POOL_SIZE;
	EXPECT(osd_pool_read() == 0u, "%s", "bank 3: past the part");
	osd_rd.off = OSD_TILE_POOL4_SIZE - 1u;
	EXPECT(osd_pool4_read() == 1u, "%s", "bank 4: the last byte");
	osd_rd.off = OSD_TILE_POOL4_SIZE;
	EXPECT(osd_pool4_read() == 0u, "%s", "bank 4: past the part");
	osd_rd.off = OSD_TILE_POOL7_SIZE - 1u;
	EXPECT(osd_pool7_read() == 1u, "%s", "bank 7: the last byte");
	osd_rd.off = OSD_TILE_POOL7_SIZE;
	EXPECT(osd_pool7_read() == 0u, "%s", "bank 7: past the part");
}

/* a text the stream does not have and a piece behind a text's last letter are clear tiles */
static void test_text_clear(void)
{
	static const uint8_t none[OSD_TILE_BYTES];
	uint8_t turn;

	for (turn = 0u; turn < 2u; turn++) {
		osd_rd.orient = turn != 0u ? OSD_ORIENT_180 : OSD_ORIENT_0;
		memset(osd_rd.tile, 0xA5, sizeof(osd_rd.tile));
		osd_rd.text = OSD_TEXT_COUNT - 1u;
		osd_rd.piece = 0u;
		osd_text_tile();
		EXPECT(memcmp(osd_rd.tile, none, sizeof(none)) != 0, "%s",
		       "a piece with a letter has ink");
		osd_rd.piece = 31u;
		osd_text_tile();
		EXPECT(memcmp(osd_rd.tile, none, sizeof(none)) == 0, "%s",
		       "a piece behind the text");
		memset(osd_rd.tile, 0xA5, sizeof(osd_rd.tile));
		osd_rd.text = OSD_TEXT_COUNT;
		osd_rd.piece = 0u;
		osd_text_tile();
		EXPECT(memcmp(osd_rd.tile, none, sizeof(none)) == 0, "%s",
		       "a text the stream lacks");
	}
}

/*
 * the sections of every program name a code bank the stream has bytes in (a pool bank without any
 * is named by no section), the letters come through bank 2 sections; a
 * section entry with another bank byte reads nothing: the program writes no data of it
 */
static void test_banks(void)
{
	unsigned int i;
	uint8_t s;
	uint16_t at;
	unsigned int pool = 0u;
	unsigned int text = 0u;
	unsigned long most;
	unsigned long before;
	uint8_t what;
	uint8_t b;

	for (i = 0u; i < N_PROG; i++) {
		EXPECT(osd_page_open(exp_prog[i].page, exp_prog[i].orient) == E_OK, "%s", "open");
		for (s = 0u; s < osd_dir.b[OSD_PG_AT_NSEC]; s++) {
			what = osd_dir.b[OSD_PG_DIR_HEAD + s * OSD_PG_SEC_BYTES +
					 OSD_PG_SEC_AT_WHAT];
			b = what >> OSD_PG_SEC_BANK_SHIFT;
			EXPECT(b == OSD_TILE_STREAM_BANK || b == OSD_TILE_POOL_BANK ||
				       (b != 0u &&
					(b == OSD_TILE_POOL4_BANK || b == OSD_TILE_POOL7_BANK)),
			       "program %u section %u: bank %u", i, s, b);
			pool += b == OSD_TILE_POOL_BANK;
			b = what & OSD_PG_SEC_SINK_MASK;
			text += b == OSD_PG_SINK_TEXT || b == OSD_PG_SINK_TEXT_TURN;
		}
		(void)play(&most);
	}
	EXPECT(pool > 0u, "%s", "some section reads the tile pool of bank 3");
	EXPECT(text >= N_PROG, "%s", "every program puts text together from letters");
	reset_model();
	/* a page with no pill and no slider: the end of a program writes nothing of its own */
	EXPECT(osd_page_open(OSD_PG_PAGE_SIGNAL, OSD_ORIENT_0) == E_OK, "%s", "open signal");
	for (s = 0u; s < osd_dir.b[OSD_PG_AT_NSEC]; s++) {
		at = (uint16_t)(OSD_PG_DIR_HEAD + s * OSD_PG_SEC_BYTES);
		osd_dir.b[at + OSD_PG_SEC_AT_WHAT] |= (uint8_t)~OSD_PG_SEC_SINK_MASK;
	}
	osd_st.sec = 0u;
	sec_begin();
	before = data_wr;
	(void)play(&most);
	/* the sections end unread: no write, and the player reports no error (open item) */
	EXPECT(outside == 0u && data_wr == before, "%s", "a bad bank byte writes nothing");
}

/*
 * osd3 p5g: no window without a box is on, with every range item at its least value too, through a
 * fade and a cursor move
 */
static void test_empty_off(void)
{
	unsigned long most = 0u;
	unsigned int i;
	uint8_t row;
	uint8_t k;

	for (i = 0u; i < ARRAY_LEN(exp_walk); i++) {
		const struct exp_walk *x = &exp_walk[i];

		reset_model();
		EXPECT(osd_page_open(exp_prog[x->prog].page, exp_prog[x->prog].orient) == E_OK,
		       "%s", "open");
		(void)play(&most);
		EXPECT(empty_on() == 0u, "walk %u: built", i);
		EXPECT(osd_page_value(x->row, x->first) == E_OK, "%s", "least value");
		(void)osd_page_bars(OSD_PAGE_BARS_JUMP);
		EXPECT(empty_on() == 0u, "walk %u: least value", i);
		for (k = 0u; k < 2u; k++) {
			osd_blend(0x40u, k == 0u ? OSD_BLEND_WHOLE : OSD_BLEND_CARD);
			EXPECT(empty_on() == 0u, "walk %u: blend %u", i, k);
			for (row = 0u; row < 16u; row++) {
				if (osd_page_select(row) == E_OK)
					EXPECT(empty_on() == 0u, "walk %u: row %u", i, row);
			}
		}
	}
	EXPECT(i > 0u, "%s", "range items");
}

/*
 * osd3 p5g: the pill window is on only where the page shows a pill: on a page built without one it
 * stays off at rest and in a fade, also after a page whose pill left its corner bits on
 */
static void test_pill_off(void)
{
	static const uint8_t what[2] = { OSD_BLEND_CARD, OSD_BLEND_WHOLE };
	unsigned long most = 0u;
	unsigned int none = 0u;
	unsigned int i;
	uint8_t k;

	for (i = 0u; i < ARRAY_LEN(exp_prog); i++) {
		reset_model();
		EXPECT(osd_page_open(OSD_PG_PAGE_PICTURE, exp_prog[i].orient) == E_OK, "%s",
		       "open picture");
		(void)play(&most);
		EXPECT(osd_page_open(exp_prog[i].page, exp_prog[i].orient) == E_OK, "%s", "open");
		(void)play(&most);
		none += osd_page_selected() == OSD_PG_SELECT_NONE;
		for (k = 0u; k < 2u; k++) {
			osd_blend(0x40u, what[k]);
			EXPECT(win[(OSD_PG_WIN_BASE + (OSD_PG_WIN_PILL + 1u) * OSD_PG_WIN_WORDS) *
					   OSD_WORD_BYTES -
				   1u] == (osd_page_selected() == OSD_PG_SELECT_NONE ? 0u :
					   k == 0u ? OSD_PG_WIN_ON :
						     OSD_PG_WIN_ON_BLEND),
			       "program %u, blend %u: the pill window", i, k);
		}
	}
	EXPECT(none > 0u && none < i, "%s", "pages with and without a pill");
}

/* opens program @p and plays it, the name of @want loaded at its end */
static void open_choice(const struct exp_prog *p, uint8_t want)
{
	unsigned long most;

	(void)osd_page_choice(want);
	EXPECT(osd_page_open(p->page, p->orient) == E_OK, "%s", "open");
	EXPECT(osd_page_choice(want) == 0u, "%s", "the program loads the name: no build asked");
	(void)play(&most);
	EXPECT(osd_page_err() == E_OK && outside == 0u, "%s", "played inside the page");
}

/*
 * the row with loaded names (spec/osd/README.md "Loaded names"), every choice at every orientation:
 * the page program ends with the choice's name, the row's compact card shows every choice by map
 * writes alone, and the end of a card or of a value-edit state brings the list page with the name
 * of the choice then wanted; the page asks for a build only when it stands with another name
 */
static void test_colour_names(void)
{
	const uint8_t card = OSD_PG_LOAD_ROW | OSD_PG_ROW_COMPACT;
	const struct exp_load *x;
	const struct exp_load *y;
	const struct exp_prog *p;
	unsigned long most;
	unsigned long wr;
	unsigned int i;
	unsigned int k;
	uint8_t other;

	EXPECT(N_LOAD / OSD_PG_ORIENTS == OSD_PG_LOAD_COUNT, "%s",
	       "every choice, every orientation");
	for (i = 0u; i < N_LOAD; i++) {
		x = &exp_load[i];
		p = &exp_prog[x->prog];
		reset_model();
		open_choice(p, x->choice);
		EXPECT(crc32(sram, sizeof(sram)) == x->list, "prog %u choice %u: list page",
		       x->prog, x->choice);
		EXPECT(crc32(win, sizeof(win)) == p->win, "%s", "a name changes no window");
		/* on the list page the name is its tiles: a value writes nothing */
		wr = data_wr;
		EXPECT(osd_page_value(OSD_PG_LOAD_ROW, 0u) == E_OK && data_wr == wr, "%s",
		       "no map write on the list page");
		EXPECT(osd_page_choice(OSD_PG_LOAD_COUNT) == 0u && osd_st.want == x->choice, "%s",
		       "no such choice: kept");
		/* the card opens at the choice; every other one is map writes */
		EXPECT(osd_page_edit(card, true) == E_OK, "%s", "card on");
		(void)play(&most);
		EXPECT(crc32(sram, sizeof(sram)) == x->card, "prog %u choice %u: card", x->prog,
		       x->choice);
		for (k = 0u; k < OSD_PG_LOAD_COUNT; k++) {
			other = (uint8_t)((x->choice + 1u + k) % OSD_PG_LOAD_COUNT);
			EXPECT(osd_page_choice(other) == 0u, "%s", "on the card: no build");
			wr = data_wr;
			EXPECT(osd_page_value(OSD_PG_LOAD_ROW, other) == E_OK, "%s", "value");
			EXPECT(data_wr - wr <= OSD_PG_VALUE_CELLS * OSD_WORD_BYTES, "%s",
			       "cells only");
			/* the round ends at the card as it opened */
			if (other == x->choice)
				EXPECT(crc32(sram, sizeof(sram)) == x->card, "%s", "round");
		}
		/* off with the next choice wanted: the list page with its name */
		other = (uint8_t)((x->choice + 1u) % OSD_PG_LOAD_COUNT);
		y = &exp_load[i - x->choice + other];
		(void)osd_page_choice(other);
		EXPECT(osd_page_edit(card, false) == E_OK, "%s", "card off");
		EXPECT(osd_page_choice(other) == 0u, "%s", "the off list loads it: no build");
		(void)play(&most);
		/* the card may have used words behind the page's last tile: no cell shows them */
		memset(sram + (size_t)x->end * OSD_WORD_BYTES, 0,
		       sizeof(sram) - (size_t)x->end * OSD_WORD_BYTES);
		EXPECT(crc32(sram, sizeof(sram)) == y->list && crc32(win, sizeof(win)) == p->win,
		       "prog %u choice %u: the list page after the card", x->prog, other);
		/* a change with nothing playing: the owner builds again */
		EXPECT(osd_page_choice(x->choice) == 1u, "%s", "another name wanted: a build");
		EXPECT(osd_page_choice(other) == 0u, "%s", "the shown name wanted: none");
		/* a value-edit state of another row: its end loads the name */
		if (osd_page_edit_ask(osd_page_selected(), true) == E_OK) {
			EXPECT(osd_page_edit(osd_page_selected(), true) == E_OK, "%s",
			       "value-edit on");
			(void)play(&most);
			EXPECT(osd_page_choice(x->choice) == 0u, "%s", "in the state: no build");
			EXPECT(osd_page_edit(osd_page_selected(), false) == E_OK, "%s", "off");
			(void)play(&most);
			EXPECT(crc32(sram, sizeof(sram)) == x->list, "%s",
			       "the list page after the value-edit state");
		}
		EXPECT(osd_page_err() == E_OK && outside == 0u, "%s", "no error, no stray write");
	}
	/* a page without the row never asks for a build */
	for (i = 0u; i < N_PROG; i++) {
		if (exp_prog[i].page == exp_prog[exp_load[0].prog].page)
			continue;
		reset_model();
		open_choice(&exp_prog[i], OSD_PG_LOAD_BUILT);
		EXPECT(osd_page_choice(0u) == 0u, "prog %u: no such row, no build", i);
	}
	(void)osd_page_choice(OSD_PG_LOAD_BUILT);
}

/* the text of the line made and shown: only its glyph slots and its cells change; steps in *steps
 */
static void line_check(const struct exp_line *x, unsigned int *steps, unsigned long *most)
{
	static uint8_t was[EXP_SRAM_BYTES];
	uint32_t at =
		(uint32_t)U16(osd_dir.b[OSD_PG_AT_FONT_BASE], osd_dir.b[OSD_PG_AT_FONT_BASE + 1u]) *
		OSD_WORD_BYTES;
	uint32_t n = (uint32_t)x->n * OSD_TILE_BYTES;
	uint32_t map = (uint32_t)x->word * OSD_WORD_BYTES;
	unsigned long before;
	uint32_t w = crc32(win, sizeof(win));

	memcpy(was, sram, sizeof(was));
	*steps = 0u;
	do {
		before = data_wr;
		(*steps)++;
		if (*steps > 100u)
			break;
		n = osd_line_step();
		if (data_wr - before > *most)
			*most = data_wr - before;
	} while (n == 0u);
	n = (uint32_t)x->n * OSD_TILE_BYTES;
	EXPECT(crc32(&sram[at], n) == x->slots, "prog %u row %u edit %u choice %u: its tiles",
	       x->prog, x->row, x->edit, x->choice);
	memcpy(&was[at], &sram[at], n);
	EXPECT(memcmp(was, sram, sizeof(was)) == 0, "%s", "no other word while it is made");
	EXPECT(osd_page_line() == OSD_LINE_SAME, "%s", "made: the slots hold it");
	before = data_wr;
	osd_line_put(1u);
	EXPECT(data_wr - before == (unsigned long)OSD_WORD_BYTES * x->n, "%s", "a word a cell");
	EXPECT(crc32(&sram[map], (size_t)x->n * OSD_WORD_BYTES) == x->cells,
	       "prog %u row %u edit %u: its cells", x->prog, x->row, x->edit);
	osd_line_put(0u);
	EXPECT(memcmp(was, sram, sizeof(was)) == 0 && crc32(win, sizeof(win)) == w, "%s",
	       "off again: the page without its line");
	EXPECT(outside == 0u, "%s", "outside == 0u");
}

/*
 * the bottom line of every menu page (ip/osd/osd_line.c): the text of every row, of every choice in
 * its change state and on its compact card, in all four orientations against the generator's cells,
 * the glyphs at 90 and 270 degrees in the form the font library has after its turn
 */
static void test_lines(void)
{
	const struct exp_line *x;
	const struct exp_line *last = NULL;
	unsigned int steps;
	unsigned int most_steps = 0u;
	unsigned long most = 0uL;
	unsigned long m;
	unsigned int i;
	uint8_t v;
	bool same;

	for (i = 0u; i < N_LINE; i++) {
		x = &exp_line[i];
		same = last && x->prog == last->prog && x->edit == last->edit &&
		       (x->edit == 0u || x->row == last->row);
		if (!same) {
			reset_model();
			EXPECT(osd_page_open(exp_prog[x->prog].page, exp_prog[x->prog].orient) ==
				       E_OK,
			       "%s", "open");
			(void)play(&m);
			osd_page_place(); /* as svc_osd build() */
		}
		if (x->edit == 0u)
			osd_st.sel = x->row;
		if (x->edit != 0u && !same) {
			EXPECT(osd_page_edit((uint8_t)(x->row |
						       (x->edit == 2u ? OSD_PG_ROW_COMPACT : 0u)),
					     true) == E_OK,
			       "%s", "edit on");
			EXPECT(osd_page_line() == OSD_LINE_NONE, "%s", "not while the page plays");
			(void)play(&m);
		}
		if (x->edit != 0u) {
			v = value_rec(x->row);
			if (x->choice != 0u && v < OSD_PG_VALUE_ROWS) {
				if (vrec_loads() != 0u)
					osd_st.want = x->choice;
				else
					osd_st.vcur[v] = x->choice;
			} else if (v < OSD_PG_VALUE_ROWS && vrec_loads() != 0u) {
				osd_st.want = 0u;
			} else if (v < OSD_PG_VALUE_ROWS) {
				osd_st.vcur[v] = 0u;
			}
		}
		EXPECT(osd_page_line() == OSD_LINE_NEW, "prog %u row %u edit %u choice %u: a text",
		       x->prog, x->row, x->edit, x->choice);
		line_check(x, &steps, &most);
		if (steps > most_steps)
			most_steps = steps;
		last = x;
	}
	osd_st.want = OSD_PG_LOAD_BUILT;
	EXPECT(N_LINE != 0u && most <= OSD_TILE_BYTES, "%s", "a tile a step at most");
	/* a page without a line, and a row without a text */
	reset_model();
	EXPECT(osd_page_open(OSD_PG_PAGE_NOSIG, OSD_ORIENT_0) == E_OK, "%s", "open");
	(void)play(&m);
	EXPECT(osd_page_line() == OSD_LINE_NONE, "%s", "the no signal card has none");
	EXPECT(osd_page_open(OSD_PG_PAGE_PICTURE, OSD_ORIENT_0) == E_OK, "%s", "open");
	(void)play(&m);
	osd_st.sel = 0u;
	EXPECT(osd_page_line() == OSD_LINE_NONE, "%s", "the title has none");
	osd_st.sel = EDIT_NONE;
	EXPECT(osd_page_line() == OSD_LINE_NONE, "%s", "nor has no row");
	printf("%u bottom lines, %u steps at most\n", (unsigned int)N_LINE, most_steps);
}

int main(void)
{
	(void)osd_page_choice(OSD_PG_LOAD_BUILT); /* svc_osd at EV_START */
	test_programs();
	test_shut();
	test_press();
	test_guards();
	test_edit_broken();
	test_fill_px();
	test_glide();
	test_compact_back();
	test_compact_look();
	test_select();
	test_select_split();
	test_digits();
	test_banks();
	test_text_clear();
	test_text_cut();
	test_lines();
	test_pool_ends();
	test_pill_off();
	test_empty_off();
	test_colour_names();
	return expect_summary("test_osd_player");
}
