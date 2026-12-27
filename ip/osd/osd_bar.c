// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The slider bars and the value-edit handle (ip/osd/osd_bar.h): windows over the characters
 *, drawn from the bar records of the page stream (tools/gen_osd_page.py
 * BAR_FIELDS; bar_words is the model of this file, proven on every value). The map holds an empty
 * track and its round ends; a fill end moves by window words alone, so it needs no tile and works
 * at every orientation. Code bank 5, bank 6 in DEBUG images without DP (spec/build/modules.tsv):
 * the records are in the bank 2 part of the stream, so every stream byte comes through
 * osd_tile_read (the bank trampoline) into XDATA.
 */

#include "ip/osd/osd_bar.h"
#include "ip/osd/osd_port.h"
#include "ip/osd/osd_tables.h"
#include "ip/osd/osd_tiles.h"
#include "lib/work_arena.h" /* WORK_OWN */

/* what a bar shows */
#define SHOW_OFF    0u
#define SHOW_FILL   1u
#define SHOW_HANDLE 2u
#define SHOW_CARD   3u /* SHOW_FILL at the box of the row's compact card (OSD_PG_BAR_AT_K0) */

/* rounding of fill_px: the half of the divisor 2 x span is span */
#define PX_TWICE 2u /* (rounding): numerator and divisor doubled, to round half up */

/* high bits of a window's colour [spec/osd/style_palette.tsv every entry is below 32] */
#define WIN_COLOUR_HI 0u

/* L12: the bars of the opened page (XDATA: the debug image's internal RAM is full) */
static uint16_t XDATA bar_val[OSD_PG_BARS]; /* stream offset of the value record, 0 = no bar */
static uint16_t XDATA bar_px[OSD_PG_BARS];  /* filled pixels shown */
static uint16_t XDATA bar_to[OSD_PG_BARS];  /* filled pixels of the value */
static uint8_t XDATA bar_alt[OSD_PG_BARS];  /* the row's other look (OSD_PG_VAL_AT_ALT) */
static uint8_t XDATA bar_show[OSD_PG_BARS]; /* SHOW_* */
/* a cursor move made ready (osd_bars_select_prep): the look after it, its window and colour */
static uint8_t XDATA bar_new[OSD_PG_BARS];
static uint8_t XDATA bar_win[OSD_PG_BARS];
static uint8_t XDATA bar_ink[OSD_PG_BARS];
static uint8_t XDATA bar_on[OSD_PG_BARS]; /* nonzero: its fill window is on */

/* last byte of a drawn window record now: with the blend bit while the whole OSD fades */
static uint8_t XDATA win_on;

/*
 * the bar worked on (pick): copies of its two stream records, and the window being written; every
 * verb writes them before it reads them (lib/work_arena.h WORK_OWN)
 */
WORK_OWN uint8_t XDATA vr[OSD_PG_VALUE_REC];
WORK_OWN uint8_t XDATA br[OSD_PG_BAR_REC];
WORK_OWN struct bar_work {
	uint16_t px;
	uint16_t to;
	uint16_t width;
	uint16_t at; /* SRAM or window-control word, stream offset */
	uint16_t a;  /* first and end pixel of the box along the track */
	uint16_t b;
	/*
	 * scratch of one verb (L12: XDATA is full): win_put's box along the track as window
	 * coordinates, end_put's stream bytes of a round end's cell (word address, then glyph word)
	 */
	union {
		struct {
			uint16_t lo;
			uint16_t hi;
		} w;
		uint8_t sb[OSD_WORD_BYTES];
	} u;
	uint16_t c0; /* the box across the track */
	uint16_t c1;
	uint8_t alt;
	uint8_t win;
	uint8_t col;
	uint8_t on;  /* the last byte of the record */
	uint8_t row; /* pick_row(): the row looked for and the bar looked at (no registers to */
	uint8_t i;   /* save round its calls: the key way through them is deep in the stack) */
} XDATA bw;
STATIC_ASSERT(sizeof(vr) <= WORK_ABS_VR && sizeof(br) <= WORK_ABS_BR &&
		      WORK_ABS_FITS(struct bar_work, WORK_ABS_BW),
	      "the bar's work fits its places in kernel/work_arena_abs.s");

/* the count byte in front of a value table [tools/gen_osd_page.py value table] */
#define VALUES_COUNT_BYTES 1u

#define VR16(at) U16(vr[at], vr[(at) + 1u])
#define BR16(at) U16(br[at], br[(at) + 1u])

/* @n stream bytes from bw.at to @dst (bank 2, osd_tile_read), bw.at moves on */
static void copy(uint8_t XDATA *dst, uint8_t n)
{
	uint16_t at = bw.at;

	bw.at = at + n;
	(void)osd_tile_read(at, dst, n);
}

/* bar @i into vr, br and bw; returns 0 when the page has no such bar */
static uint8_t pick(uint8_t i)
{
	bw.at = bar_val[i];
	if (bw.at == 0u)
		return 0u;
	copy(vr, OSD_PG_VALUE_REC);
	bw.at = VR16(OSD_PG_VAL_AT_BAR);
	copy(br, OSD_PG_BAR_REC);
	bw.width = BR16(OSD_PG_BAR_AT_WIDTH);
	bw.px = bar_px[i];
	bw.to = bar_to[i];
	bw.alt = bar_alt[i];
	return 1u;
}

/* pick() the bar of menu row @row; returns its index, OSD_PG_BARS = none */
static uint8_t pick_row(uint8_t row)
{
	bw.row = row;
	for (bw.i = 0u; bw.i < OSD_PG_BARS; bw.i++) {
		if (pick(bw.i) != 0u && vr[OSD_PG_VAL_AT_ROW] == bw.row)
			break;
	}
	return bw.i;
}

/*
 * bw.to = filled pixels of the picked bar at value index @idx: none at the least value, the whole
 * width at the greatest, between them the round end + k x straight part / span rounded half up
 * [osd_design.py bar_px; gen_osd_page.py value_rows keeps 2 span width + span in 16 bits]
 */
static void fill_px(uint8_t idx)
{
	bw.to = (uint8_t)(idx * vr[OSD_PG_VAL_AT_STEP]);
	if (bw.to == 0u)
		return;
	if (bw.to == vr[OSD_PG_VAL_AT_SPAN]) {
		bw.to = bw.width;
		return;
	}
	bw.a = bw.width - br[OSD_PG_BAR_AT_CAP];
	bw.a -= br[OSD_PG_BAR_AT_CAP];
	bw.to *= bw.a;
	bw.to *= PX_TWICE;
	bw.to += vr[OSD_PG_VAL_AT_SPAN];
	bw.to /= (uint16_t)vr[OSD_PG_VAL_AT_SPAN] * PX_TWICE;
	bw.to += br[OSD_PG_BAR_AT_CAP];
}

void osd_bars_open(uint16_t values) BANKED
{
	uint8_t n = 0u;
	uint8_t i;

	if (values != 0u) {
		bw.at = values;
		copy(vr, VALUES_COUNT_BYTES); /* vr is loaded from the first record next */
		n = vr[0];
		values = bw.at;
	}
	for (i = 0u; i < OSD_PG_BARS; i++) {
		bar_val[i] = 0u;
		if (i >= n)
			continue;
		bw.at = values;
		copy(vr, OSD_PG_VALUE_REC);
		if (VR16(OSD_PG_VAL_AT_BAR) != 0u) {
			bar_val[i] = values;
			bar_alt[i] = 0u;
			bar_show[i] = SHOW_FILL;
			(void)pick(i);
			fill_px(vr[OSD_PG_VAL_AT_MENU]);
			bar_px[i] = bw.to;
			bar_to[i] = bw.to;
		}
		values += OSD_PG_VALUE_REC;
	}
}

void osd_bar_to(uint8_t row, uint8_t idx) BANKED
{
	uint8_t i = pick_row(row);

	if (i < OSD_PG_BARS) {
		fill_px(idx);
		bar_to[i] = bw.to;
	}
}

/* OSD_BAR_CAP_* of the picked bar at the pixels it shows */
static uint8_t caps(void)
{
	if (bw.px == 0u)
		return 0u;
	if (bw.px == bw.width)
		return OSD_BAR_CAP_L | OSD_BAR_CAP_R;
	return OSD_BAR_CAP_L;
}

uint8_t osd_bar_caps(uint8_t row) BANKED
{
	return pick_row(row) < OSD_PG_BARS ? caps() : 0u;
}

/* the data port at word bw.at (ip/osd/osd_port.h) */
static void bar_port(uint8_t wopt)
{
	OSD_PORT_AT(wopt, bw.at);
}

/* one corner of a window record, 12 bits each [spec/osd/window_fields.tsv] */
static void corner(uint16_t x, uint16_t y)
{
	reg_fwr_rt(OSD_PORT_DATA_DATA, (uint8_t)((HI8(x) << OSD_PG_WIN_XHI_SHIFT) | HI8(y)));
	reg_fwr_rt(OSD_PORT_DATA_DATA, LO8(x));
	reg_fwr_rt(OSD_PORT_DATA_DATA, LO8(y));
}

/*
 * the record of the window of bw but its word 0 (shadow, border, gradient), which the page program
 * wrote as zero. A window without a box is off, all zero: with its enable bit on the chip draws an
 * empty box too
 */
static void win_put(void)
{
	bw.at = OSD_PG_WIN_BASE + 1u + (uint8_t)(bw.win * OSD_PG_WIN_WORDS);
	bar_port(OSD_PORT_WOPT_BYTESEL_ALL | OSD_PORT_WOPT_TARGET_WINCTRL);
	if (bw.a == bw.b) {
		corner(0u, 0u);
		corner(0u, 0u);
		bw.col = 0u;
		bw.on = 0u;
	} else {
		bw.u.w.lo = BR16(OSD_PG_BAR_AT_BASE);
		bw.u.w.hi = bw.u.w.lo;
		if ((br[OSD_PG_BAR_AT_AXIS] & OSD_PG_BAR_DOWN) != 0u) {
			bw.u.w.lo -= bw.b;
			bw.u.w.hi -= bw.a;
		} else {
			bw.u.w.lo += bw.a;
			bw.u.w.hi += bw.b;
		}
		if ((br[OSD_PG_BAR_AT_AXIS] & OSD_PG_BAR_VERTICAL) != 0u) {
			corner(bw.c0, bw.u.w.lo);
			corner(bw.c1, bw.u.w.hi);
		} else {
			corner(bw.u.w.lo, bw.c0);
			corner(bw.u.w.hi, bw.c1);
		}
	}
	reg_fwr_rt(OSD_PORT_DATA_DATA, WIN_COLOUR_HI);
	reg_fwr_rt(OSD_PORT_DATA_DATA, bw.col);
	reg_fwr_rt(OSD_PORT_DATA_DATA, bw.on);
}

/* window @win off */
static void win_off(uint8_t win)
{
	bw.win = win;
	bw.a = 0u;
	bw.b = 0u;
	win_put();
}

/* the last byte of the record of the picked bar's fill: off while no more than its round end fills
 */
static uint8_t fill_on(void)
{
	return bw.px > br[OSD_PG_BAR_AT_CAP] ? win_on : 0u;
}

/* the fill colour of the picked bar in its look */
static uint8_t ink(void)
{
	return br[bw.alt != 0u ? OSD_PG_BAR_AT_ALTCOL : OSD_PG_BAR_AT_COL];
}

/* the windows of the picked bar at the pixels it shows */
static void bar_put(uint8_t show)
{
	if (show == SHOW_OFF) {
		win_off(br[OSD_PG_BAR_AT_WIN]);
		return;
	}
	/* the fill between the round ends, which are map cells */
	bw.win = br[OSD_PG_BAR_AT_WIN];
	bw.col = ink();
	bw.on = win_on;
	if (show == SHOW_CARD) {
		/* the card's hidden rows are folded at 180 / 270 (gen_osd_page.py compact_fold) */
		bw.c0 = BR16(OSD_PG_BAR_AT_K0);
		bw.c1 = BR16(OSD_PG_BAR_AT_K1);
	} else {
		bw.c0 = BR16(OSD_PG_BAR_AT_C0);
		bw.c1 = BR16(OSD_PG_BAR_AT_C1);
	}
	bw.a = br[OSD_PG_BAR_AT_CAP];
	bw.b = bw.width - bw.a;
	if (bw.px < bw.b)
		bw.b = bw.px;
	if (bw.b < bw.a)
		bw.b = bw.a;
	win_put();
	if (show != SHOW_HANDLE)
		return;
	/* centred on the fill end, kept inside the track */
	bw.win = OSD_PG_BAR_HANDLE;
	bw.col = br[OSD_PG_BAR_AT_HCOL];
	bw.on = win_on; /* a fill without a box was put as off */
	bw.c0 = BR16(OSD_PG_BAR_AT_H0);
	bw.c1 = BR16(OSD_PG_BAR_AT_H1);
	bw.b = bw.px + br[OSD_PG_BAR_AT_HALF];
	if (bw.b > bw.width)
		bw.b = bw.width;
	bw.a = br[OSD_PG_BAR_AT_HALF];
	bw.a += bw.a; /* its whole width */
	if (bw.b < bw.a)
		bw.b = bw.a;
	bw.a = bw.b - bw.a;
	win_put();
}

/* map cell @cell of the picked bar's track: glyph word @g of the row's look */
static void end_put(uint8_t cell, uint8_t g)
{
	bw.at = VR16(OSD_PG_VAL_AT_WORDS);
	bw.at += (uint8_t)(cell * OSD_PG_VAL_WORD_BYTES);
	copy(bw.u.sb, OSD_PG_VAL_WORD_BYTES);
	bw.at = U16(bw.u.sb[0], bw.u.sb[1]);
	bar_port(OSD_PORT_WOPT_BYTESEL_ALL | OSD_PORT_WOPT_TARGET_SRAM);
	bw.at = bw.alt != 0u ? VR16(OSD_PG_VAL_AT_ALT) : VR16(OSD_PG_VAL_AT_DATA);
	bw.at += (uint8_t)(g * OSD_WORD_BYTES);
	copy(bw.u.sb, OSD_WORD_BYTES);
	for (g = 0u; g < OSD_WORD_BYTES; g++)
		reg_fwr_rt(OSD_PORT_DATA_DATA, bw.u.sb[g]);
}

/* the two end cells of the picked bar's track, filled or not */
static void ends_put(void)
{
	uint8_t c = caps();

	end_put(0u, (c & OSD_BAR_CAP_L) != 0u ? OSD_PG_GLYPH_L1 : OSD_PG_GLYPH_L0);
	end_put((uint8_t)(vr[OSD_PG_VAL_AT_TRACK] - 1u),
		(c & OSD_BAR_CAP_R) != 0u ? OSD_PG_GLYPH_R1 : OSD_PG_GLYPH_R0);
}

/* @n ease steps of bw.px towards bw.to: fast at first, soft at the end */
static void ease(uint8_t n)
{
	if (n == OSD_BARS_JUMP)
		bw.px = bw.to;
	while (n != 0u && bw.px != bw.to) {
		/* rounded up: at least a pixel, never past the goal */
		if (bw.to > bw.px)
			bw.px += (uint16_t)(bw.to - bw.px + OSD_PG_GLIDE_DIV - 1u) /
				 OSD_PG_GLIDE_DIV;
		else
			bw.px -= (uint16_t)(bw.px - bw.to + OSD_PG_GLIDE_DIV - 1u) /
				 OSD_PG_GLIDE_DIV;
		n--;
	}
}

uint8_t osd_bars_step(uint8_t n) BANKED
{
	uint8_t due = 0u;
	uint8_t old;
	uint8_t i;

	for (i = 0u; i < OSD_PG_BARS; i++) {
		/* asked before pick(): its two records are the time of a step */
		if (bar_val[i] == 0u || bar_px[i] == bar_to[i])
			continue;
		(void)pick(i);
		old = caps();
		ease(n);
		if (bw.px != bw.to)
			due = 1u;
		if (bw.px == bar_px[i])
			continue; /* only asked */
		bar_px[i] = bw.px;
		if (bar_show[i] == SHOW_OFF)
			continue;
		bar_put(bar_show[i]);
		if (caps() != old)
			ends_put();
	}
	return due;
}

/*
 * bw.alt of the picked bar with row @sel selected on a page built with @built selected: its row's
 * selection differs from the built one = the row's other look (osd.c vrec_look)
 */
static void look(uint8_t sel, uint8_t built)
{
	uint8_t row = vr[OSD_PG_VAL_AT_ROW];

	bw.alt = 0u;
	if ((vr[OSD_PG_VAL_AT_ALT] | vr[OSD_PG_VAL_AT_ALT + 1u]) != 0u && sel != built &&
	    (row == sel || row == built))
		bw.alt = 1u;
}

void osd_bars_select_prep(uint8_t sel, uint8_t built) BANKED
{
	uint8_t i;

	for (i = 0u; i < OSD_PG_BARS; i++) {
		if (pick(i) == 0u)
			continue;
		look(sel, built);
		bar_new[i] = bw.alt;
		bar_win[i] = br[OSD_PG_BAR_AT_WIN];
		bar_ink[i] = ink();
		bar_on[i] = fill_on();
	}
}

void osd_bars_select_put(void) BANKED
{
	uint8_t i;

	for (i = 0u; i < OSD_PG_BARS; i++) {
		if (bar_val[i] == 0u || bar_new[i] == bar_alt[i])
			continue;
		bar_alt[i] = bar_new[i];
		bw.at = OSD_PG_WIN_BASE + OSD_PG_WIN_WORDS - 1u +
			(uint8_t)(bar_win[i] * OSD_PG_WIN_WORDS);
		bar_port(OSD_PORT_WOPT_BYTESEL_ALL | OSD_PORT_WOPT_TARGET_WINCTRL);
		reg_fwr_rt(OSD_PORT_DATA_DATA, WIN_COLOUR_HI);
		reg_fwr_rt(OSD_PORT_DATA_DATA, bar_ink[i]);
		/* a fade that began or ended since: the blend bit of now */
		bw.on = bar_on[i] != 0u ? win_on : 0u;
		reg_fwr_rt(OSD_PORT_DATA_DATA, bw.on);
	}
}

void osd_bars_draw(uint8_t sel, uint8_t built, uint8_t edit) BANKED
{
	uint8_t i;
	uint8_t row;

	if (bar_val[0] != 0u)
		win_off(OSD_PG_BAR_HANDLE);
	for (i = 0u; i < OSD_PG_BARS; i++) {
		if (pick(i) == 0u)
			continue;
		row = vr[OSD_PG_VAL_AT_ROW];
		look(sel, built);
		bar_alt[i] = bw.alt;
		bar_show[i] = SHOW_FILL;
		if (edit == row)
			bar_show[i] = SHOW_HANDLE;
		else if (edit == (row | OSD_PG_ROW_COMPACT))
			bar_show[i] = SHOW_CARD;
		else if ((edit & OSD_PG_ROW_COMPACT) != 0u)
			bar_show[i] = SHOW_OFF; /* a compact card shows its own row only */
		bar_put(bar_show[i]);
		if (bar_show[i] != SHOW_OFF)
			ends_put();
	}
}

/* the last byte of the record of window @win alone */
static void blend_put(uint8_t win)
{
	bw.at = OSD_PG_WIN_BASE + OSD_PG_WIN_WORDS - 1u + (uint8_t)(win * OSD_PG_WIN_WORDS);
	bar_port(OSD_PORT_WOPT_BYTESEL_B2 | OSD_PORT_WOPT_TARGET_WINCTRL);
	reg_fwr_rt(OSD_PORT_DATA_DATA, win_on);
}

void osd_windows_blend(uint8_t on, uint8_t pill) BANKED
{
	uint8_t i;

	win_on = on != 0u ? OSD_PG_WIN_ON_BLEND : OSD_PG_WIN_ON;
	if (pill != 0u)
		blend_put(OSD_PG_WIN_PILL);
	for (i = 0u; i < OSD_PG_BARS; i++) {
		if (pick(i) == 0u || bar_show[i] == SHOW_OFF)
			continue;
		if (fill_on() != 0u)
			blend_put(br[OSD_PG_BAR_AT_WIN]);
		if (bar_show[i] == SHOW_HANDLE)
			blend_put(OSD_PG_BAR_HANDLE);
	}
}
