// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the brightness boundary svc/svc_bl.c (spec/backlight.md "Release slice", BLD.CURVE),
 * built with SILMA_BL_PWM=1: every value 0-255 reaches bl_pwm_level() once, with the lit state of
 * the panel service, as the CIE luminance of the lightness within one level step; above
 * 100 clamped; 0 = level 0 (the lowest steady light, not off), 100 = BL_PWM_LEVEL_FULL (steady on);
 * every step up gives more light (no dead step), and the dark end steps finer than a linear map.
 * test_ramp: the ramp to a new value (BLD.RAMP), its length at every frame rate, a new goal during
 * it, a stall, the backlight going off, a value at once.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "port/compiler.h"
#include "tests/host/expect.h"

#include "svc/svc_bl.c"

static unsigned int calls;
static uint16_t level_got;
static bool lit_got, lit_now;

void bl_pwm_level(uint16_t level, bool lit)
{
	calls++;
	level_got = level;
	lit_got = lit;
}

#if SILMA_BL_PWM /* else a macro of svc.h */
bool svc_panel_bl_lit(void)
{
	return lit_now;
}
#endif

/* relative luminance of the lightness l (0-100) */
static double lstar_y(double l)
{
	double t = (l + 16.0) / 116.0;

	return l <= 8.0 ? l * 27.0 / 24389.0 : t * t * t;
}

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static uint16_t now_ms;
static unsigned int posts;

uint16_t k_now16(void)
{
	return now_ms;
}

void k_post(uint8_t svc, uint8_t ev)
{
	EXPECT(svc == SVC_OSD && ev == EV_OSD_RAMP, "post %u:%u", svc, ev);
	posts++;
}

#define RAMP_STEPS_MAX 200u

/*
 * a ramp to its end, a step every @frame_ms: every level between the start and the goal, in order,
 * each lightness step within three eighths of a per cent of the even way; returns the time it took
 */
static unsigned int ramp_run(unsigned int frame_ms, double from, double to)
{
	unsigned int t = 0u, n = 0u;
	uint8_t more = 1u;
	uint16_t prev = level_got;

	while (more != 0u && n < RAMP_STEPS_MAX) {
		double at, lo, hi;

		now_ms = (uint16_t)(now_ms + frame_ms);
		t += frame_ms;
		n++;
		more = svc_bl_frame();
		at = t >= BL_RAMP_MS ? to : from + (to - from) * t / BL_RAMP_MS;
		/* the rounding of each step is shared out over the rest of the way */
		lo = lstar_y(at - 0.375 < 0.0 ? 0.0 : at - 0.375) * BL_PWM_LEVEL_FULL - 1.0;
		hi = lstar_y(at + 0.375) * BL_PWM_LEVEL_FULL + 1.0;
		EXPECT(level_got >= lo && level_got <= hi,
		       "%g -> %g at %u ms: level %u, want %.1f..%.1f", from, to, t, level_got, lo,
		       hi);
		EXPECT(to > from ? level_got >= prev : level_got <= prev, "%s", "never back");
		prev = level_got;
	}
	EXPECT(level_got == (uint16_t)(lstar_y(to) * BL_PWM_LEVEL_FULL + 0.5), "ends at %g", to);
	return t;
}

/* a brightness taken at once, lit, as the start of a ramp */
static void settled(uint8_t pct)
{
	lit_now = true;
	svc_bl_now(pct);
	posts = 0u;
	calls = 0u;
}

/* BLD.RAMP */
static void test_ramp(void)
{
	static const uint8_t way[][2] = { { 100u, 0u }, { 0u, 100u }, { 50u, 55u }, { 55u, 50u },
					  { 3u, 4u },   { 4u, 3u },   { 7u, 12u },  { 99u, 100u } };
	static const uint8_t frame[] = { 7u, 16u, 17u, 33u, 42u };
	unsigned int i, f, t, n;
	uint16_t mid;

	for (i = 0u; i < ARRAY_SIZE(way); i++)
		for (f = 0u; f < ARRAY_SIZE(frame); f++) {
			settled(way[i][0]);
			svc_bl_brightness(way[i][1]);
			EXPECT(posts == 1u && calls == 0u, "%s", "a ramp begins with no jump");
			t = ramp_run(frame[f], way[i][0], way[i][1]);
			EXPECT(t >= BL_RAMP_MS && t < BL_RAMP_MS + frame[f], "ramp of %u ms", t);
			EXPECT(svc_bl_frame() == 0u, "%s", "no step after the end");
		}

	/* the store hands the same value on during the ramp: nothing changes */
	settled(20u);
	svc_bl_brightness(60u);
	now_ms += 60u;
	(void)svc_bl_frame();
	mid = level_got;
	svc_bl_brightness(60u);
	EXPECT(level_got == mid && posts == 1u, "%s", "the same goal again");
	now_ms += 60u;
	EXPECT(svc_bl_frame() != 0u, "%s", "runs on");
	now_ms += 40u;
	EXPECT(svc_bl_frame() == 0u, "%s", "ends at the first ramp's time");

	/* a new goal during a ramp: on from the light of now, no jump */
	settled(20u);
	svc_bl_brightness(60u);
	now_ms += 75u;
	(void)svc_bl_frame();
	mid = level_got;
	EXPECT(fabs(mid - lstar_y(40.0) * BL_PWM_LEVEL_FULL) <= 1.0, "%s", "half the way");
	svc_bl_brightness(10u);
	EXPECT(level_got == mid, "%s", "no jump at a new goal");
	EXPECT(ramp_run(16u, 40.0, 10.0) >= BL_RAMP_MS, "%s", "a whole ramp to it");

	/* a stall counts as BL_STEP_MS_MAX: the light goes on from where it is */
	settled(0u);
	svc_bl_brightness(100u);
	now_ms += 1000u;
	EXPECT(svc_bl_frame() != 0u, "%s", "a stall does not end the ramp");
	EXPECT(fabs(level_got - lstar_y(50.0) * BL_PWM_LEVEL_FULL) <= 1.0, "%s", "half the way");

	/* the backlight goes off during a ramp: the value waits for its next start */
	lit_now = false;
	now_ms += 16u;
	EXPECT(svc_bl_frame() == 0u, "%s", "off ends the ramp");
	EXPECT(level_got == BL_PWM_LEVEL_FULL && !lit_got, "%s", "at the goal, not lit");

	/* a value at once ends a running ramp (the updater's steady light) */
	settled(30u);
	svc_bl_brightness(10u);
	now_ms += 16u;
	(void)svc_bl_frame();
	svc_bl_now(100u);
	EXPECT(level_got == BL_PWM_LEVEL_FULL, "%s", "steady at once");
	n = calls;
	now_ms += 16u;
	EXPECT(svc_bl_frame() == 0u && calls == n, "%s", "the ramp is over");
	/* the value the light has: to the PWM again, no ramp (a raw debug duty before it) */
	svc_bl_brightness(100u);
	EXPECT(calls == n + 1u && posts == 1u, "%s", "no way to go: no ramp");
}

int main(void)
{
	unsigned int v;
	uint16_t lv[101];

	/* the first brightness of a boot ramps from the PWM's own 100 % */
	lit_now = true;
	level_got = BL_PWM_LEVEL_FULL;
	svc_bl_brightness(90u);
	EXPECT(posts == 1u && calls == 0u, "%s", "the first value ramps");
	(void)ramp_run(16u, 100.0, 90.0);
	for (v = 0u; v <= 0xFFu; v++) {
		unsigned int pct = v > 100u ? 100u : v;
		double want = lstar_y((double)pct) * BL_PWM_LEVEL_FULL;

		lit_now = (v & 1u) != 0u;
		calls = 0u;
		if (lit_now)
			svc_bl_now((uint8_t)v);
		else
			svc_bl_brightness((uint8_t)v); /* not lit: at once too */
		EXPECT(calls == 1u, "value %u: one call", v);
		EXPECT(fabs(level_got - want) <= 1.0, "value %u -> level %u (CIE %.2f)", v,
		       level_got, want);
		EXPECT(lit_got == lit_now, "value %u: lit state passed", v);
		if (v <= 100u)
			lv[v] = level_got;
	}
	EXPECT(lv[0] == 0u, "0 %% = level 0, the lowest light (got %u)", lv[0]);
	EXPECT(lv[100] == BL_PWM_LEVEL_FULL, "100 %% = steady on (got %u)", lv[100]);
	for (v = 1u; v <= 100u; v++)
		EXPECT(lv[v] > lv[v - 1u], "step %u -> %u: more light (%u -> %u)", v - 1u, v,
		       lv[v - 1u], lv[v]);
	/* a linear map would step BL_PWM_LEVEL_FULL / 100 = 327 every time */
	for (v = 1u; v <= 20u; v++)
		EXPECT((unsigned int)(lv[v] - lv[v - 1u]) < BL_PWM_LEVEL_FULL / 100u / 4u,
		       "dark end step %u: %u levels, finer than a quarter of linear", v,
		       lv[v] - lv[v - 1u]);
	test_ramp();
	return expect_summary("test_svc_bl");
}
