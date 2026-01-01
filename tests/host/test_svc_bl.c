// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the brightness boundary svc/svc_bl.c (spec/backlight.md "Release slice", BLD.CURVE
 * slice 1), built with SILMA_BL_PWM=1: every value 0-255 reaches bl_pwm_set() as duty 1-100
 * (0 = the lowest duty, not off; above 100 clamped), with the lit state of the panel service.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "port/compiler.h"
#include "tests/host/expect.h"

#include "svc/svc_bl.c"

static unsigned int calls;
static uint8_t duty_got;
static bool lit_got, lit_now;

void bl_pwm_set(uint8_t percent, bool lit)
{
	calls++;
	duty_got = percent;
	lit_got = lit;
}

bool svc_panel_bl_lit(void)
{
	return lit_now;
}

int main(void)
{
	unsigned int v;

	for (v = 0u; v <= 0xFFu; v++) {
		uint8_t want = v == 0u ? 1u : (v > 100u ? 100u : (uint8_t)v);

		lit_now = (v & 1u) != 0u;
		calls = 0u;
		svc_bl_brightness((uint8_t)v);
		EXPECT(calls == 1u, "value %u: one call", v);
		EXPECT(duty_got == want, "value %u -> duty %u (want %u)", v, duty_got, want);
		EXPECT(lit_got == lit_now, "value %u: lit state passed", v);
	}
	return expect_summary("test_svc_bl");
}
