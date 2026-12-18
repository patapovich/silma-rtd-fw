// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the brightness boundary svc/svc_bl.c (spec/backlight.md "Release slice", BLD.CURVE),
 * built with SILMA_BL_PWM=1: every value 0-255 reaches bl_pwm_level() once, with the lit state of
 * the panel service, as the CIE luminance of the lightness within one level step; above
 * 100 clamped; 0 = level 0 (the lowest steady light, not off), 100 = BL_PWM_LEVEL_FULL (steady on);
 * every step up gives more light (no dead step), and the dark end steps finer than a linear map.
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

bool svc_panel_bl_lit(void)
{
	return lit_now;
}

/* relative luminance of the lightness l (0-100) */
static double lstar_y(double l)
{
	double t = (l + 16.0) / 116.0;

	return l <= 8.0 ? l * 27.0 / 24389.0 : t * t * t;
}

int main(void)
{
	unsigned int v;
	uint16_t lv[101];

	for (v = 0u; v <= 0xFFu; v++) {
		unsigned int pct = v > 100u ? 100u : v;
		double want = lstar_y((double)pct) * BL_PWM_LEVEL_FULL;

		lit_now = (v & 1u) != 0u;
		calls = 0u;
		svc_bl_brightness((uint8_t)v);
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
	return expect_summary("test_svc_bl");
}
