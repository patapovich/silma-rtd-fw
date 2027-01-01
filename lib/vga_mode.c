// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Timing search of an analog input (lib/vga_mode.h). A row of the table is a candidate when line
 * rate, frame rate and lines agree; among the candidates the one whose polarity and sync widths
 * are nearest wins (a distance in place of a list of pairs, so that a new row needs no new
 * rule). A distance no sync of that row explains sends the search to the formulas first.
 */
#include "lib/vga_mode.h"
#include "lib/xcopy.h" /* XDATA_COPY */
#include "lib/video_timing.h"

/**
 * struct vga_row - one known timing
 * @width: active pixels of a line
 * @height: active lines of a frame
 * @h_total: clocks of a line
 * @v_total: lines of a frame
 * @hf: line rate in 100 Hz
 * @vf: frame rate in 0.1 Hz
 * @h_start: first active pixel behind the leading edge of H sync
 * @v_start: first active line behind the leading edge of V sync
 * @h_sync: H sync width in clocks of VGA_COUNT_KHZ
 * @v_sync: V sync width in lines
 * @polarity: VIDEO_HSYNC_POSITIVE | VIDEO_VSYNC_POSITIVE
 */
struct vga_row {
	uint16_t width;
	uint16_t height;
	uint16_t h_total;
	uint16_t v_total;
	uint16_t hf;
	uint16_t vf;
	uint16_t h_start;
	uint8_t v_start;
	uint8_t h_sync;
	uint8_t v_sync;
	uint8_t polarity;
};

#include "lib/vga_rows.h"

/*
 * a row matches within these: 1.0 kHz (the factory files take 1.0 to 1.3), 1.0
 * Hz and 2 lines (the factory files take more lines too)
 */
#define HF_SLACK    10u
#define VF_SLACK    10u
#define LINES_SLACK 2u

/*
 * (distance of a row): a clock of the H sync width counts 1, a line of the V sync width so
 * much that two of them raise a doubt, a wrong polarity more than any width alone. The nearest pair
 * of the table, 1280x960 and 1600x900 at 60 Hz, is 8 clocks apart
 */
#define COST_V_LINE   12u
#define COST_POLARITY 64u
#define COST_LINE     2u
/* from this distance on a formula may explain the syncs better than the row */
#define COST_DOUBT 24u
#define COST_NONE  0xFFFFu

/* the formulas are not asked below 15 kHz, where the blank of GTF has no end */
#define HF_MIN 150u

/* (unit conversion): a rate of 100 Hz steps over the lines of a frame, in 0.1 Hz */
#define VF_PER_HF 1000ul

/*
 * The formulas (public): blank of a line in 1/10000 of the line =
 * 3000 - 3 x line time in ns / 10, at least 2000 for CVT; CVT's V sync width names the aspect
 */
#define DUTY_ONE      10000u
#define DUTY_OFFSET   3000u
#define DUTY_SLOPE    300000ul /* over the line rate in 100 Hz */
#define DUTY_MIN      2000u
#define BLANK_CELL    16u /* both halves of a blank are whole characters */
#define SYNC_PER_LINE 8u  /* H sync in percent of the line */
#define PERCENT       100u
#define BLANK_MASK    0xFFF0u
#define CELL          8u      /* pixels of a character */
#define CELL_MASK     0xFFF8u /* whole characters */
#define BACK_US       550u    /* V sync and back porch */
#define US_PER_HF     10000u  /* line time in us = this / rate in 100 Hz */
#define HALF          2u      /* half a step is added to round */
#define CVT_FRONT     3u
#define GTF_FRONT     1u
#define GTF_SYNC      3u
#define RB_BLANK_US   460u /* shortest V blank with reduced blanking */
#define RB_H_BLANK    160u
#define RB_H_START    112u /* sync 32, back porch 80 */

/*
 * V sync width in lines and the aspect it stands for. 7 lines are 15:9, but 5:4 with
 * 1024 lines: that row follows and is reached by its height only
 */
#define ASPECTS \
	{ { 4u, 4u, 3u }, { 5u, 16u, 9u }, { 6u, 16u, 10u }, { 7u, 15u, 9u }, { 7u, 5u, 4u } }
static const struct {
	uint8_t v_sync;
	uint8_t w;
	uint8_t h;
} CODE aspects[] = ASPECTS;

/* the row of 15:9 in it, and the lines that make it 5:4 */
#define ASPECT_15_9 3u
#define LINES_5_4   1024u

/*
 * the picture heights of computers and the width GTF, which names no aspect, stands for. A
 * height from the formula is taken to the nearest of them; HEIGHT_SLACK is what a line time
 * measured to 0.3 % can be off
 */
#define HEIGHT_SLACK 3u
#define SIZES                                                                           \
	{                                                                               \
		{ 480u, 640u },   { 600u, 800u },   { 720u, 1280u },  { 768u, 1024u },  \
		{ 800u, 1280u },  { 864u, 1152u },  { 900u, 1440u },  { 960u, 1280u },  \
		{ 1024u, 1280u }, { 1050u, 1400u }, { 1080u, 1920u }, { 1200u, 1600u }, \
		{ 1440u, 1920u }, { 1536u, 2048u },                                     \
	}
static const struct {
	uint16_t height;
	uint16_t width;
} CODE sizes[] = SIZES;

/* the search's scratch: XDATA members cost no internal RAM */
static struct {
	struct vga_meas m; /* a copy: direct addresses */
	struct vga_mode o; /* the result as it grows */
	uint32_t l;
	uint16_t vf;
	uint16_t best;
	uint16_t cost;
	uint16_t blank;
	uint16_t h_sync;
	uint8_t row;
	uint8_t i;
	bool gtf;
} XDATA vm;

static uint16_t apart(uint16_t a, uint16_t b)
{
	return a > b ? a - b : b - a;
}

/* the distance of a row's syncs from the measured ones; COST_NONE: not this timing */
static uint16_t row_cost(const struct vga_row CODE *r)
{
	uint16_t lines = apart(r->v_total, vm.m.lines);

	if (lines > LINES_SLACK || apart(r->hf, vm.m.hf) > HF_SLACK ||
	    apart(r->vf, vm.vf) > VF_SLACK)
		return COST_NONE;
	vm.cost = lines * COST_LINE + apart(r->h_sync, vm.m.h_sync);
	vm.cost += apart(r->v_sync, vm.m.v_sync) * COST_V_LINE;
	if (r->polarity != vm.m.polarity)
		vm.cost += COST_POLARITY;
	return vm.cost;
}

/* the nearest row into vm.row, its distance into vm.best; the first of two equal rows stays */
static void nearest_row(void)
{
	vm.best = COST_NONE;
	for (vm.i = 0u; vm.i < ARRAY_LEN(vga_rows); vm.i++) {
		if (row_cost(&vga_rows[vm.i]) == COST_NONE || vm.cost >= vm.best)
			continue;
		vm.best = vm.cost;
		vm.row = vm.i;
	}
}

static uint8_t take_row(void)
{
	const struct vga_row CODE *r = &vga_rows[vm.row];

	vm.o.width = r->width;
	vm.o.height = r->height;
	vm.o.h_total = r->h_total;
	vm.o.h_start = r->h_start;
	vm.o.v_start = r->v_start;
	return VGA_FROM_TABLE;
}

/* lines that last @us at the measured line rate, cut */
static uint16_t lines_of(uint16_t us)
{
	vm.l = (uint32_t)vm.m.hf * us;
	return (uint16_t)(vm.l / US_PER_HF);
}

/* vm.o.width from vm.o.height for the aspect that CVT's V sync width names; false: it names none */
static bool cvt_width(void)
{
	for (vm.i = 0u; vm.i < ARRAY_LEN(aspects); vm.i++)
		if (vm.m.v_sync == aspects[vm.i].v_sync)
			break;
	if (vm.i == ARRAY_LEN(aspects))
		return false;
	if (vm.i == ASPECT_15_9 && vm.o.height == LINES_5_4)
		vm.i++;
	vm.l = (uint32_t)vm.o.height * aspects[vm.i].w / aspects[vm.i].h;
	vm.o.width = (uint16_t)vm.l & CELL_MASK;
	return vm.o.width != 0u;
}

/* the height as a computer sends it, and GTF's width; false: no such height */
static bool size_near(void)
{
	for (vm.i = 0u; vm.i < ARRAY_LEN(sizes); vm.i++) {
		if (apart(sizes[vm.i].height, vm.o.height) > HEIGHT_SLACK)
			continue;
		vm.o.height = sizes[vm.i].height;
		vm.o.width = sizes[vm.i].width;
		return true;
	}
	return false;
}

/* H blank and H sync of CVT and GTF for vm.o.width: h_total and h_start */
static void long_blank(void)
{
	vm.blank = DUTY_OFFSET - (uint16_t)(DUTY_SLOPE / vm.m.hf);
	if (!vm.gtf && vm.blank < DUTY_MIN)
		vm.blank = DUTY_MIN;
	vm.l = (uint32_t)vm.o.width * vm.blank / (DUTY_ONE - vm.blank);
	if (vm.gtf)
		vm.l += BLANK_CELL / HALF;
	vm.blank = (uint16_t)vm.l & BLANK_MASK;
	vm.o.h_total = vm.o.width + vm.blank;
	vm.h_sync = (uint16_t)((uint32_t)vm.o.h_total * SYNC_PER_LINE / PERCENT);
	if (vm.gtf)
		vm.h_sync += CELL / HALF;
	vm.o.h_start = vm.blank / HALF + (vm.h_sync & CELL_MASK);
}

/*
 * CVT (V sync positive, H negative; its V sync width names the aspect), GTF (the same signs, V sync
 * of 3 lines) or CVT with reduced blanking (the signs turned). Another pair of signs is no formula
 */
static uint8_t from_formula(void)
{
	bool rb = vm.m.polarity == VIDEO_HSYNC_POSITIVE;
	uint8_t front = CVT_FRONT;

	if ((!rb && vm.m.polarity != VIDEO_VSYNC_POSITIVE) || vm.m.hf < HF_MIN)
		return VGA_FROM_NONE;
	vm.gtf = !rb && vm.m.v_sync == GTF_SYNC;
	if (rb) {
		vm.blank = lines_of(RB_BLANK_US) + 1u;
	} else if (vm.gtf) {
		front = GTF_FRONT;
		vm.l = (uint32_t)vm.m.hf * BACK_US + US_PER_HF / HALF;
		vm.blank = (uint16_t)(vm.l / US_PER_HF) + front;
	} else {
		vm.blank = lines_of(BACK_US) + 1u + front;
	}
	if (vm.m.lines <= vm.blank)
		return VGA_FROM_NONE;
	vm.o.height = vm.m.lines - vm.blank;
	if (!size_near())
		return VGA_FROM_NONE;
	if (!vm.gtf && !cvt_width())
		return VGA_FROM_NONE;
	if (rb) {
		vm.o.h_total = vm.o.width + RB_H_BLANK;
		vm.o.h_start = RB_H_START;
	} else {
		long_blank();
	}
	vm.o.v_start = vm.m.lines - vm.o.height - front;
	return VGA_FROM_FORMULA;
}

/**
 * vga_mode_find() - the timing an analog input sends
 * @m: what its syncs say
 * @out: the timing; @out->from is the result too, the other members count only with one
 *
 * A row of the table whose syncs agree, else a formula, else the nearest row in spite of its syncs
 * (a source that sends a known timing with other signs).
 *
 * Context: main.
 * Return: VGA_FROM_*.
 */
uint8_t vga_mode_find(const struct vga_meas XDATA *m, struct vga_mode XDATA *out) BANKED
{
	XDATA_COPY(vm.m, *m);
	vm.o.from = VGA_FROM_NONE;
	if (vm.m.lines) {
		vm.vf = (uint16_t)(vm.m.hf * VF_PER_HF / vm.m.lines);
		nearest_row();
		if (vm.best >= COST_DOUBT)
			vm.o.from = from_formula();
		if (vm.o.from == VGA_FROM_NONE && vm.best != COST_NONE)
			vm.o.from = take_row();
	}
	XDATA_COPY(*out, vm.o);
	return vm.o.from;
}
