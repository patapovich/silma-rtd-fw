// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the analog input's step machine (ip/vga/in_vga.c) with the register blocks and the
 * frame measure as fakes: a source is found and described, waits for the capture input, changes,
 * goes and comes back; what is no signal, what is refused and with which facts; every wait ends.
 * The blocks themselves run against a model of the chip in the emulator only.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

/* kernel/kshared.h declares SDCC bit variables the host compiler has no type for (unused here) */
#define SILMA_KERNEL_KSHARED_H
/* the build with the analog input (also for the style gate's cppcheck, which has no -D) */
#define SILMA_VGA 1

#include "ip/vga/in_vga.c"

/* the source: 1024x768 at 60 Hz of the VESA list, in clocks of the sync processor */
static struct {
	bool h, v, composite;
	bool no_look;       /* no level of H around V sync */
	uint8_t wrong_sign; /* the first look at H sees no pulse */
	uint16_t period, pulse, lines, v_sync;
	uint8_t polarity;
} src;

static uint16_t now;
static bool changed, pll_dead, adc_on, pll_on, meas_dead;
static uint16_t pll_total, clamp;
static unsigned int measures, measure_starts, frames, levels;
static uint8_t phase_set;
struct vga_sync XDATA vga_sync;
struct vga_now XDATA vga_now;
static unsigned int news, stops;
static uint8_t another_clock, asked;

uint16_t k_now16(void)
{
	return now;
}

void vga_sync_on(void)
{
}

static unsigned int sync_offs;

void vga_sync_off(void)
{
	sync_offs++;
}

void vga_sync_look(void)
{
}

uint8_t vga_sync_seen(void)
{
	return src.h;
}

void vga_sync_stable(uint8_t inv)
{
	vga_sync.inv = inv;
}

uint8_t vga_sync_is_stable(void)
{
	return src.h;
}

uint8_t vga_sync_read(void)
{
	vga_sync.period = src.period;
	vga_sync.pulse = src.pulse;
	vga_sync.positive = (src.polarity & VIDEO_HSYNC_POSITIVE) != 0u;
	return vga_sync.inv >= src.wrong_sign;
}

void vga_sync_type_start(void)
{
}

uint8_t vga_sync_type(void)
{
	if (src.composite)
		return VGA_STEP_BAD;
	return src.v ? VGA_STEP_OK : VGA_STEP_NONE;
}

uint8_t vga_sync_v(void)
{
	return src.h && src.v;
}

void vga_sync_clear(void)
{
	changed = false;
}

uint8_t vga_sync_changed(void)
{
	return changed || !src.h;
}

void vga_adc_on(void)
{
	adc_on = true;
}

void vga_adc_off(void)
{
	EXPECT(!pll_on, "the converter goes off behind the PLL");
	adc_on = false;
}

void vga_adc_clamp(uint16_t porch)
{
	clamp = porch;
}

void vga_pll_start(uint16_t hf, uint16_t h_total)
{
	EXPECT(adc_on, "the PLL starts with the converter on");
	EXPECT(vga_clk_fits(hf, h_total), "the PLL is asked for %u x %u", hf, h_total);
	pll_on = true;
	pll_total = h_total;
}

uint8_t vga_pll_step(void)
{
	return pll_dead ? VGA_STEP_BUSY : VGA_STEP_OK;
}

uint8_t vga_pll_phase(uint8_t phase)
{
	phase_set = phase;
	return vga_clk_edge(&(struct vga_clk){ .hf = vga_now.m.hf, .h_total = pll_total }, phase);
}

void vga_adc_levels(const uint8_t XDATA *v)
{
	EXPECT(adc_on && v == vga_store.level, "the kept levels, with the converter on");
	levels++;
}

/* the adjustment (ip/vga/vga_auto.c has a test of its own): it moves the window by two lines */
void vga_auto_mode(void)
{
	vga_now.phase = VGA_PHASE_START;
	vga_now.v_late = 2u;
	vga_now.v_window = (uint8_t)(vga_now.mode.v_start - 2u);
}

void vga_auto_new(void)
{
	news++;
}

void vga_auto_stop(void)
{
	stops++;
}

uint8_t vga_auto_step(void)
{
	uint8_t moved = another_clock;

	another_clock = 0u;
	return moved;
}

void vga_auto_ask(uint8_t what)
{
	asked = what;
}

uint8_t vga_auto_result(void)
{
	return asked != 0u ? IN_VGA_AUTO_RUNS : IN_VGA_AUTO_NONE;
}

uint8_t vga_auto_get(uint8_t what)
{
	return what == IN_VGA_PHASE ? vga_now.phase : 50u;
}

uint8_t vga_auto_put(uint8_t what, uint8_t v)
{
	if (what == IN_VGA_PHASE)
		vga_now.phase = v;
	return E_OK;
}

void vga_pll_off(void)
{
	pll_on = false;
}

void vga_cap_on(void)
{
}

void vga_cap_signs(uint8_t v_positive)
{
	EXPECT((v_positive != 0u) == ((src.polarity & VIDEO_VSYNC_POSITIVE) != 0u), "V sign");
}

void vga_cap_window(const struct vga_mode XDATA *m, uint8_t late)
{
	EXPECT(m == &vga_now.mode && late == vga_now.v_late, "the window of the mode");
}

void vga_cap_h_edge(uint8_t code)
{
	(void)code;
}

void vga_cap_v_clear(void)
{
}

uint8_t vga_cap_v_seen(void)
{
	return src.h && src.v;
}

uint8_t vga_cap_v_edge(uint8_t last)
{
	frames++;
	/* a source with H level where V comes gives an answer, another one never does */
	return last != 0u || !src.no_look;
}

void measure_input_vga(void)
{
	measure_starts++;
}

uint8_t measure_watch_poll(struct video_timing XDATA *t)
{
	if (meas_dead || !src.h || !src.v)
		return MEASURE_WATCH_NONE;
	measures++;
	memset(t, 0, sizeof(*t));
	t->v_total = src.lines;
	t->v_sync = src.v_sync;
	t->polarity = src.polarity;
	return MEASURE_WATCH_POP;
}

void measure_watch_dp(const struct video_timing XDATA *t, uint8_t vary)
{
	EXPECT(vary == 0u, "its V total stays");
	EXPECT(t->h_total == pll_total, "the watch gets the mode's timing");
}

void measure_watch_dp_go(void)
{
}

static void xga(void)
{
	memset(&src, 0, sizeof(src));
	src.h = true;
	src.v = true;
	src.period = 558u; /* 48.363 kHz */
	src.pulse = 56u;   /* 136 clocks of 65 MHz */
	src.lines = 806u;
	src.v_sync = 6u;
}

/* passes, one a millisecond, until the status is @want or @ms are over; -1: it never was */
static int until(uint8_t want, int ms)
{
	int i;

	for (i = 0; i < ms; i++) {
		now++;
		if (in_vga_lock_step() == want)
			return i;
	}
	return -1;
}

static void run(int ms)
{
	while (ms-- > 0) {
		now++;
		(void)in_vga_lock_step();
	}
}

static void start(void)
{
	memset(&vga, 0, sizeof(vga));
	memset(&vga_sync, 0, sizeof(vga_sync));
	memset(&vga_now, 0, sizeof(vga_now));
	news = 0u;
	stops = 0u;
	levels = 0u;
	asked = 0u;
	changed = false;
	pll_dead = false;
	adc_on = false;
	pll_on = false;
	meas_dead = false;
	measures = 0u;
	measure_starts = 0u;
	frames = 0u;
	in_vga_power_up();
}

static void test_found(void)
{
	struct video_timing t;
	struct video_window w;
	struct policy_in p;
	struct mode_decision d;
	struct in_info info;
	uint8_t gen;

	xga();
	start();
	run(300);
	EXPECT(in_vga_status() == IN_ST_LOCKED && measure_starts == 0u,
	       "without the capture input it waits: %u", in_vga_status());
	EXPECT(in_vga_path() == 0u && in_vga_error() == E_VIDEO, "no picture yet");
	gen = in_vga_gen();
	in_vga_path_hold(0u);
	EXPECT(until(IN_ST_VIDEO, 100) >= 0, "described: step %u", vga.step);
	EXPECT(in_vga_gen() == (uint8_t)(gen + 1u) && in_vga_path() == 1u, "one new description");
	EXPECT(in_vga_error() == E_OK && in_vga_timing(&t, &w), "a timing");
	EXPECT(t.h_total == 1344u && t.h_active == 1024u && t.v_active == 768u &&
		       pll_total == 1344u,
	       "XGA: %u of %u", t.h_active, t.h_total);
	EXPECT(t.pixel_khz > 64900u && t.pixel_khz < 65100u, "clock %u", (unsigned int)t.pixel_khz);
	EXPECT(frames == 1u, "one frame for the V edge: %u", frames);
	EXPECT(w.h_end - w.h_start == 1023u && w.v_end - w.v_start == 767u, "the window's size");
	EXPECT(clamp > 150u && clamp < 170u && phase_set == VGA_PHASE_START, "back porch %u",
	       clamp);
	EXPECT(in_vga_policy_in(&p, &d) == E_OK && p.h_total == 1344u && !p.interlaced, "policy");
	EXPECT(in_vga_info(&info) == E_OK && info.depth == 8u && info.colour == IN_COLOUR_RGB,
	       "RGB");
	EXPECT(!in_vga_refused(&t), "not refused");
	gen = in_vga_gen();
	run(1000);
	EXPECT(in_vga_gen() == gen && in_vga_status() == IN_ST_VIDEO, "it stays");
	in_vga_path_hold(1u);
	run(100);
	EXPECT(in_vga_path() == 1u && in_vga_gen() == gen, "the shown one keeps the input");
}

static void test_changes(void)
{
	uint8_t gen;

	/* no answer about the V edge in the first frame: a second one is looked at, not a third */
	xga();
	src.no_look = true;
	start();
	in_vga_path_hold(0u);
	EXPECT(until(IN_ST_VIDEO, 300) >= 0 && frames == 2u, "a second frame: %u", frames);

	xga();
	start();
	in_vga_path_hold(0u);
	EXPECT(until(IN_ST_VIDEO, 300) >= 0, "described");
	gen = in_vga_gen();
	src.h = false;
	EXPECT(until(IN_ST_NONE, 5) >= 0, "a loss is seen at once");
	EXPECT(in_vga_gen() == (uint8_t)(gen + 1u) && !pll_on && !adc_on, "off without a signal");
	run(500);
	EXPECT(in_vga_gen() == (uint8_t)(gen + 1u), "a loss is one change");
	src.h = true;
	EXPECT(until(IN_ST_VIDEO, 300) >= 0, "it comes back");

	/* V alone goes: no flag of the processor tells it */
	gen = in_vga_gen();
	src.v = false;
	run((int)V_LOST_MS + 5);
	EXPECT(in_vga_gen() != gen && in_vga_status() != IN_ST_VIDEO, "V alone goes");
	src.v = true;
	EXPECT(until(IN_ST_VIDEO, 500) >= 0, "and comes back");

	/* another count of lines at the same H sync: the measure alone sees it */
	gen = in_vga_gen();
	src.lines = 807u;
	run(100);
	EXPECT(in_vga_gen() == gen, "a line more is the same mode");
	src.lines = 625u;
	src.v_sync = 3u;
	run(5);
	EXPECT(in_vga_gen() != gen, "other lines are another mode");

	/* the capture input taken away while it is set up */
	xga();
	start();
	in_vga_path_hold(0u);
	while (vga.step != VS_LOCK)
		run(1);
	in_vga_path_hold(1u);
	in_vga_path_release();
	run(300);
	EXPECT(in_vga_status() == IN_ST_LOCKED && in_vga_path() == 0u, "it waits again");
}

static void test_refused(void)
{
	struct video_timing t;
	struct video_window w;
	struct policy_in p;
	struct mode_decision d;
	uint8_t gen;

	/* 1920x1200 at 75 Hz: 245.25 MHz */
	xga();
	src.period = 287u;
	src.pulse = 23u;
	src.lines = 1255u;
	src.polarity = VIDEO_VSYNC_POSITIVE;
	start();
	in_vga_path_hold(0u);
	EXPECT(until(IN_ST_VIDEO, 300) >= 0 && in_vga_error() == E_POLICY, "too fast a clock");
	EXPECT(in_vga_policy_in(&p, &d) == E_POLICY, "no plan");
	EXPECT(d.reason == (uint8_t)POLICY_REASON_LINK_BW && d.unit == POLICY_UNIT_KHZ &&
		       d.lim_hi == 210000u && d.meas > 244000u,
	       "its facts: reason %u", d.reason);
	EXPECT(in_vga_refused(&t) && t.h_active == 1920u && !in_vga_timing(&t, &w), "its timing");
	gen = in_vga_gen();
	run(1000);
	EXPECT(in_vga_gen() == gen, "a refusal stands");

	/* both syncs on one pin: no V edge ever */
	xga();
	src.v = false;
	src.composite = true;
	start();
	in_vga_path_hold(0u);
	EXPECT(until(IN_ST_VIDEO, 500) >= 0 && in_vga_error() == E_POLICY, "composite sync");
	EXPECT(in_vga_policy_in(&p, &d) == E_POLICY && d.reason == (uint8_t)POLICY_REASON_STREAM &&
		       !in_vga_refused(&t),
	       "no timing for it");
	gen = in_vga_gen();
	run(1000);
	EXPECT(in_vga_gen() == gen, "it stands without V edges");
	src.h = false;
	run(5);
	EXPECT(in_vga_gen() != gen && in_vga_status() == IN_ST_NONE, "and ends with H");
}

static void test_nothing(void)
{
	/* H alone, then the other sign of H, then a PLL and a measure that never answer */
	xga();
	src.v = false;
	start();
	in_vga_path_hold(0u);
	run(1000);
	EXPECT(in_vga_gen() == 0u && in_vga_status() == IN_ST_NONE, "H alone is no signal");
	xga();
	src.wrong_sign = 1u;
	start();
	in_vga_path_hold(0u);
	EXPECT(until(IN_ST_VIDEO, 500) >= 0 && vga_sync.inv == 1u, "the other sign is tried");
	xga();
	start();
	in_vga_path_hold(0u);
	pll_dead = true;
	run(1000);
	EXPECT(in_vga_gen() == 0u && in_vga_error() == E_CLK, "no lock: %u", in_vga_error());
	pll_dead = false;
	meas_dead = true;
	run((int)MEASURE_WAIT_MS + 300);
	EXPECT(in_vga_gen() == 0u && in_vga_error() == E_MEAS, "no measure: %u", in_vga_error());
	meas_dead = false;
	EXPECT(until(IN_ST_VIDEO, 1000) >= 0, "it goes on by itself");
}

/* what the adjustment has of this machine: when it begins and ends, another clock, its verbs */
/* the input group goes for the receiver's sleep: what says so, and the end of everything */
static void test_away(void)
{
	uint8_t gen;

	xga();
	src.h = false;
	start();
	run(20u);
	EXPECT(in_vga_away() == 1u, "no edges");
	src.h = true;
	src.v = false;
	run(12u);
	EXPECT(in_vga_away() == 0u, "edges may be a signal");
	run(1000u);
	EXPECT(in_vga_away() == 1u, "H alone is none, once tried");
	src.v = true;
	in_vga_path_hold(0u);
	run(1500u);
	EXPECT(in_vga_away() == 0u && in_vga_status() == IN_ST_VIDEO, "a source");
	gen = in_vga_gen();
	in_vga_power_down();
	EXPECT(!adc_on && !pll_on && sync_offs == 1u && in_vga_path() == 0u, "all off");
	EXPECT(in_vga_status() == IN_ST_NONE && in_vga_gen() != gen, "the description ends");
	run(50u);
	EXPECT(in_vga_status() == IN_ST_NONE && in_vga_away() == 1u, "and stays off");
	in_vga_power_up();
	in_vga_path_hold(0u);
	run(1500u);
	EXPECT(in_vga_status() == IN_ST_VIDEO, "found again");
}

static void test_adjust(void)
{
	struct video_timing t;
	struct video_window w;
	uint8_t gen;

	xga();
	start();
	in_vga_path_hold(0u);
	EXPECT(in_vga_put(IN_VGA_H, 40u) == E_VIDEO && in_vga_auto(IN_VGA_PICTURE) == E_VIDEO &&
		       in_vga_get(IN_VGA_H) == 0u && in_vga_adjustable() == 0u,
	       "nothing to adjust yet");
	EXPECT(until(IN_ST_VIDEO, 300) >= 0 && news == 1u && stops == 0u, "it hears of the mode");
	EXPECT(levels == 0u, "no levels are kept");
	EXPECT(in_vga_timing(&t, &w) && w.v_start == vga_now.v_window - 2u, "V start %u",
	       w.v_start);
	gen = in_vga_gen();
	vga_now.mode.h_total = 1352u;
	another_clock = 1u;
	run(2);
	EXPECT(in_vga_timing(&t, &w) && t.h_total == 1352u && t.pixel_khz > 65300u &&
		       t.v_total == 806u && in_vga_gen() == gen,
	       "another clock: %u kHz, no new description", (unsigned int)t.pixel_khz);
	EXPECT(in_vga_adjustable() == 1u && in_vga_put(IN_VGA_PHASE, 9u) == E_OK &&
		       in_vga_get(IN_VGA_PHASE) == 9u,
	       "by hand");
	EXPECT(in_vga_auto(IN_VGA_COLOUR) == E_OK && asked == IN_VGA_COLOUR &&
		       in_vga_auto_result() == IN_VGA_AUTO_RUNS,
	       "asked for");
	vga_now.kept = 5u;
	EXPECT(in_vga_kept() == 5u, "the counter for the settings");
	vga_store.level_ok = VGA_STORE_LEVELS_OK;
	src.h = false;
	run(5);
	EXPECT(stops == 1u && in_vga_adjustable() == 0u, "it ends with the signal");
	src.h = true;
	EXPECT(until(IN_ST_VIDEO, 300) >= 0 && levels == 1u && news == 2u, "the kept levels");
	vga_store.level_ok = 0u;
}

int main(void)
{
	test_adjust();
	test_away();
	now = 65000u; /* the tick wraps while it runs */
	test_found();
	test_changes();
	test_refused();
	test_nothing();
	return expect_summary("test_in_vga");
}
