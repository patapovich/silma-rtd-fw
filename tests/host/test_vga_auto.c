// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the analog input's adjustment (ip/vga/vga_auto.c) against a source made of sums: its
 * clocks in a line, its place, the phase of the step between two pixels, its white. The measuring
 * block answers after the frames the chip takes. A mode that is not known is found, a known one is
 * left alone; a dark, a moving and a part of a picture; the levels; the values by hand; every wait
 * ends.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

/* kernel/kshared.h declares SDCC bit variables the host compiler has no type for (unused here) */
#define SILMA_KERNEL_KSHARED_H
/* the build with the analog input (also for the style gate's cppcheck, which has no -D) */
#define SILMA_VGA 1

#include "ip/vga/vga_auto.c"

#define FRAME 17

/* 1024x768 at 60 Hz as this source sends it */
static struct {
	int total;       /* its clocks in a line */
	int left, width; /* the lit part, in its own clocks */
	int top, height;
	int step;   /* phase of the step between two pixels, the next ones are bad too */
	int detail; /* share of the lines with a sharp picture, percent */
	int white;  /* code of its white at gain code 128 */
	bool dark, moves, stuck;
} src;

static uint16_t now;
static int frame_at;    /* ms of the running frame */
static unsigned int fn; /* frames so far */
static bool seen, busy;
static unsigned int done_at, go_at;
static bool going, peak_bright, sweep_ready;
static int sweep_step, clock_wait, total, v_late, h_start;
static unsigned int sweeps, moves, levels_set;
static uint8_t phase, gain, offset;
struct vga_sync XDATA vga_sync;
struct vga_box XDATA vga_meter_area;

uint16_t k_now16(void)
{
	return now;
}

void vga_adc_clamp(uint16_t porch)
{
	(void)porch;
}

void vga_adc_levels(const uint8_t XDATA *v)
{
	EXPECT(v[0] == v[1] && v[1] == v[2] && v[3] == v[4] && v[4] == v[5], "three equal colours");
	gain = v[0];
	offset = v[3];
	levels_set++;
}

uint8_t vga_adc_clamp_end(void)
{
	return 24u;
}

void vga_pll_move(uint16_t h_total)
{
	EXPECT(vga_clk_fits(vga_now.m.hf, h_total), "a clock it can make: %u", h_total);
	total = h_total;
	clock_wait = 20;
	moves++;
}

uint8_t vga_pll_moved(void)
{
	return clock_wait > 0 || src.stuck ? VGA_STEP_BUSY : VGA_STEP_OK;
}

uint8_t vga_pll_slow(void)
{
	return 1u;
}

uint8_t vga_pll_phase(uint8_t p)
{
	phase = p;
	return 0u;
}

void vga_cap_h_edge(uint8_t code)
{
	(void)code;
}

void vga_cap_h_place(uint16_t h)
{
	h_start = h;
}

void vga_cap_v_place(uint8_t lines)
{
	EXPECT(abs((int)lines - v_late) == 1, "V moves by a line: %d to %u", v_late, lines);
	v_late = lines;
}

void vga_cap_frame_clear(void)
{
	seen = false;
}

uint8_t vga_cap_frame_seen(void)
{
	return seen;
}

void vga_meter_stop(void)
{
	busy = false;
	going = false;
}

void vga_meter_edges(void)
{
	EXPECT(vga_meter_area.right < total && vga_meter_area.bottom < vga_now.m.lines &&
		       vga_meter_area.left < vga_now.mode.h_start && vga_meter_area.top > 3u,
	       "the area of the edges: %u-%u, %u-%u", vga_meter_area.left, vga_meter_area.right,
	       vga_meter_area.top, vga_meter_area.bottom);
	busy = true;
	done_at = fn + 4u;
}

uint8_t vga_meter_busy(void)
{
	return busy || src.stuck;
}

static int at(int clocks)
{
	return (clocks * total + src.total / 2) / src.total;
}

uint8_t vga_meter_box(struct vga_box XDATA *b)
{
	if (src.dark)
		return 0u;
	b->left = (uint16_t)(at(src.left) + (src.moves ? (int)(fn * 7u % 50u) : 0));
	b->right = (uint16_t)(at(src.left + src.width) - 1);
	b->top = (uint16_t)src.top;
	b->bottom = (uint16_t)(src.top + src.height - 1);
	return 1u;
}

void vga_meter_sweep(uint8_t phases, uint8_t step, uint8_t diff)
{
	EXPECT(phases << (step - 1u) == 64 && diff != 0u, "all phases: %u of %u", phases, step);
	sweep_step = 1 << (step - 1u);
	sweep_ready = true;
	sweeps++;
}

void vga_meter_sweep_go(void)
{
	EXPECT(sweep_ready, "made ready before");
	sweep_ready = false;
	going = true;
	go_at = fn;
}

uint32_t vga_meter_sum(void)
{
	int k = (int)(fn - go_at) - 2, p = k * sweep_step;
	double n = 3.0 * 255.0 * src.width * src.height * src.detail / 100.0;

	EXPECT(going && k >= 0, "a sum before there is one");
	if (total != src.total)
		return (uint32_t)(n * 0.9 + p * 10);
	return (uint32_t)(((p - src.step) & 63) < 8 ? n * 0.4 : n);
}

void vga_meter_peak(uint8_t bright)
{
	peak_bright = bright != 0u;
	busy = true;
	done_at = fn + 1u;
}

void vga_meter_colours(uint8_t XDATA *c)
{
	int v = 0, i;

	/* the porch ends before the picture; only there, or without it, is black */
	if (vga_meter_area.right > (unsigned int)src.left && !src.dark && peak_bright)
		v = src.white * (128 + 252) / (gain + 252);
	v += offset - 128 + (peak_bright ? 1 : -1) - 3; /* noise, and a source 3 codes too low */
	v = v < 0 ? 0 : v > 255 ? 255 : v;
	for (i = 0; i < 3; i++)
		c[i] = (uint8_t)v;
}

static bool described;

static void run(int ms)
{
	while (ms-- > 0) {
		now++;
		if (clock_wait > 0)
			clock_wait--;
		if (++frame_at == FRAME) {
			frame_at = 0;
			fn++;
			seen = true;
			if (busy && fn == done_at)
				busy = false;
		}
		if (vga_auto_step() != 0u)
			described = true;
	}
}

/* the source as the table has it, but for the arguments */
static void source(int ht, int left, int top, int step)
{
	memset(&src, 0, sizeof(src));
	src.total = ht;
	src.left = left;
	src.width = 1024;
	src.top = top;
	src.height = 768;
	src.step = step;
	src.detail = 60;
	src.white = 200;
}

/* the mode is found again: what in_vga.c does */
static void mode(void)
{
	vga_auto_stop();
	memset(&vga_now.m, 0, sizeof(vga_now.m));
	vga_now.m.hf = 484u;
	vga_now.m.lines = 806u;
	vga_now.m.v_sync = 6u;
	vga_sync.period = 558u;
	vga_sync.pulse = 56u;
	vga_now.mode.width = 1024u;
	vga_now.mode.height = 768u;
	vga_now.mode.h_total = 1344u;
	vga_now.mode.h_start = 296u;
	vga_now.mode.v_start = 35u;
	vga_auto_mode();
	total = vga_now.mode.h_total;
	v_late = vga_now.v_late;
	h_start = vga_now.mode.h_start;
	phase = vga_now.phase;
	described = false;
	sweeps = 0u;
	moves = 0u;
	vga_auto_new();
}

static void fresh(void)
{
	memset(&vga_store, 0, sizeof(vga_store));
	mode();
}

static bool good_phase(void)
{
	/* the middle of the 56 good ones after the step, within 2 */
	return abs((((int)phase - src.step - 8 - 28 + 96) & 63) - 32) <= 2;
}

static bool in_place(void)
{
	return total == src.total && vga_now.mode.h_total == src.total && h_start == src.left &&
	       vga_now.v_window + v_late == src.top && good_phase();
}

static void test_found(void)
{
	static const int cases[][4] = {
		{ 1344, 296, 35, 0 },  { 1344, 299, 35, 20 }, { 1344, 290, 28, 45 },
		{ 1352, 300, 37, 63 }, { 1336, 292, 33, 5 },  { 1364, 306, 35, 31 },
	};
	unsigned int i;

	for (i = 0u; i < ARRAY_LEN(cases); i++) {
		source(cases[i][0], cases[i][1], cases[i][2], cases[i][3]);
		fresh();
		run(900);
		EXPECT(sweeps == 0u && moves == 0u, "it waits a second");
		run(7000);
		EXPECT(in_place(), "case %u: %d clocks, H %d, V %d, phase %u", i, total, h_start,
		       vga_now.v_window + v_late, phase);
		EXPECT(described == (cases[i][0] != 1344), "case %u: another clock is told", i);
		EXPECT(va.job == VJ_IDLE && vga_now.kept != 0u, "case %u: it ended", i);
		/* the same source again: at once, and nothing is measured */
		mode();
		EXPECT(in_place(), "case %u again: %d clocks, H %d", i, total, h_start);
		run(5000);
		EXPECT(in_place() && sweeps == 0u && moves == 0u, "a known mode is left alone");
	}
}

static void test_no_answer(void)
{
	uint8_t kept = vga_now.kept;

	/* dark: every second a look, then light comes */
	source(1344, 300, 35, 10);
	src.dark = true;
	fresh();
	run(8000);
	EXPECT(sweeps == 0u && moves == 0u && h_start == 296 && phase == VGA_PHASE_START &&
		       vga_now.kept == kept,
	       "dark: nothing changes");
	src.dark = false;
	run(4000);
	EXPECT(in_place(), "then it is found: H %d", h_start);

	/* asked for in the dark */
	src.dark = true;
	kept = vga_now.kept;
	vga_auto_ask(IN_VGA_PICTURE);
	EXPECT(vga_auto_result() == IN_VGA_AUTO_RUNS, "it runs");
	run(300);
	EXPECT(vga_auto_result() == IN_VGA_AUTO_DARK && in_place() && vga_now.kept == kept,
	       "dark: the values stay");

	source(1344, 296, 35, 10);
	src.moves = true;
	fresh();
	run(4000);
	EXPECT(sweeps == 0u && h_start == 296, "a moving picture: no answer");
	vga_auto_stop();

	/* no detail: the width and the place are all there is */
	source(1344, 299, 35, 10);
	src.detail = 0;
	fresh();
	run(8000);
	EXPECT(total == 1344 && h_start == 299 && phase == VGA_PHASE_START, "no detail: %d H %d",
	       total, h_start);

	/* a part of the picture is lit, inside its frame, then all of it */
	source(1344, 296 + 200, 35 + 100, 10);
	src.width = 400;
	src.height = 300;
	fresh();
	kept = vga_now.kept;
	run(8000);
	EXPECT(total == 1344 && h_start == 296 && good_phase() && vga_now.kept == kept,
	       "a window in the dark: the phase only, and it is not kept");
	source(1352, 299, 35, 40);
	run(9000);
	EXPECT(in_place() && vga_now.kept != kept, "then the whole: %d H %d", total, h_start);

	/* the block or the PLL never answers */
	source(1352, 300, 35, 10);
	src.stuck = true;
	fresh();
	run(3000);
	src.stuck = false;
	run(9000);
	EXPECT(in_place(), "it goes on after a wait that ended");
}

static void test_levels(void)
{
	static const int whites[] = { 175, 200, 240, 255 };
	unsigned int i;
	uint8_t old;

	for (i = 0u; i < ARRAY_LEN(whites); i++) {
		int v;

		source(1344, 296, 35, 10);
		src.white = whites[i];
		fresh();
		run(3000);
		vga_auto_ask(IN_VGA_COLOUR);
		run(5000);
		v = whites[i] * 380 / (gain + 252) + offset - 128 - 3;
		EXPECT(vga_auto_result() == IN_VGA_AUTO_DONE && v >= 252 && v <= 258,
		       "white %d: %d with gain %u", whites[i], v, gain);
		EXPECT(offset == 131u, "black: %u", offset);
		EXPECT(vga_store.level_ok == VGA_STORE_LEVELS_OK && vga_store.level[0] == gain &&
			       vga_store.level[3] == offset,
		       "it is kept");
	}
	/* no white in the picture: as before */
	old = gain;
	src.dark = true;
	vga_auto_ask(IN_VGA_COLOUR);
	run(5000);
	EXPECT(vga_auto_result() == IN_VGA_AUTO_UNSURE && gain == old && offset == 131u,
	       "dark: %u, gain %u", vga_auto_result(), gain);
	/* a grey is no white: the gain that would make one of it is not there */
	src.dark = false;
	src.white = 140;
	vga_auto_ask(IN_VGA_COLOUR);
	run(5000);
	EXPECT(vga_auto_result() == IN_VGA_AUTO_UNSURE && gain == old && offset == 131u,
	       "grey: %u, gain %u", vga_auto_result(), gain);
	src.dark = true;
	(void)vga_store_clear();
	vga_auto_ask(IN_VGA_COLOUR);
	run(100);
	vga_auto_stop();
	EXPECT(vga_auto_result() == IN_VGA_AUTO_UNSURE, "a source that goes ends it");
	vga_auto_ask(IN_VGA_COLOUR);
	run(5000);
	EXPECT(gain == 128u && offset == 128u, "none kept: the start values: %u", gain);
}

static void test_hand(void)
{
	source(1344, 296, 35, 10);
	fresh();
	run(4000);
	EXPECT(vga_auto_get(IN_VGA_CLOCK) == 50u && vga_auto_get(IN_VGA_H) == 50u &&
		       vga_auto_get(IN_VGA_V) == 50u && vga_auto_get(IN_VGA_PHASE) == phase,
	       "the middle");
	EXPECT(vga_auto_put(IN_VGA_H, 53u) == E_OK && h_start == 293, "to the right: %d", h_start);
	EXPECT(vga_auto_put(IN_VGA_V, 45u) == E_OK, "down");
	run(200);
	EXPECT(vga_now.v_window + v_late == 30, "line by line: %d", vga_now.v_window + v_late);
	EXPECT(vga_auto_put(IN_VGA_PHASE, 7u) == E_OK && phase == 7u, "phase");
	EXPECT(vga_auto_put(IN_VGA_CLOCK, 60u) == E_OK && vga_auto_get(IN_VGA_CLOCK) == 60u,
	       "clock");
	run(200);
	EXPECT(total == 1354 && described, "clock: %d", total);
	EXPECT(vga_auto_put(IN_VGA_CLOCK, 101u) == E_ARG &&
		       vga_auto_put(IN_VGA_PHASE, 64u) == E_ARG,
	       "no such values");
	EXPECT(vga_auto_put(IN_VGA_CLOCK, 0u) == E_ARG, "too short a line for the picture");
	EXPECT(vga_auto_put(IN_VGA_V, 100u) == E_OK, "V as far as it goes");
	run(1000);
	EXPECT(vga_now.v_window + v_late == 38, "768 lines of 806 end: %d",
	       vga_now.v_window + v_late);
	EXPECT(vga_auto_put(IN_VGA_V, 0u) == E_OK, "and the other way");
	run(1000);
	EXPECT(v_late == 0, "to the window's start: %d", v_late);
	/* they are kept, with their middle */
	mode();
	EXPECT(total == 1354 && h_start == 293 && phase == 7u &&
		       vga_auto_get(IN_VGA_CLOCK) == 60u && vga_auto_get(IN_VGA_H) == 53u,
	       "again: %d clocks, H %d, phase %u", total, h_start, phase);
	/* the wish waits for the adjustment that runs, and undoes the hand's values */
	vga_auto_ask(IN_VGA_PICTURE);
	run(400);
	EXPECT(vga_auto_put(IN_VGA_H, 40u) == E_BUSY, "not while it runs");
	vga_auto_ask(IN_VGA_COLOUR);
	run(12000);
	EXPECT(in_place() && vga_auto_result() == IN_VGA_AUTO_DONE &&
		       vga_store.level_ok == VGA_STORE_LEVELS_OK,
	       "one after the other: %d clocks, H %d, phase %u", total, h_start, phase);
}

int main(void)
{
	now = 60000u; /* the tick wraps while it runs */
	test_found();
	test_no_answer();
	test_levels();
	test_hand();
	return expect_summary("vga_auto");
}
