// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the display clock stop of the power saving (svc/svc_disp_sleep.c,
 * spec/power/power.md P7, P8): it stops only with the clock running, the panel held off by the
 * saving and the OSD at rest; it starts only when it is stopped and the boot had set a clock; the
 * DCLK_UP gate follows, closed before the clock stops and opened after it runs.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* kernel/kirq.h needs the core's interrupt enables: the masks as plain functions here */
#define SILMA_KERNEL_KIRQ_H
static uint8_t masked;
static void k_int1_off(void)
{
	masked = 1u;
}

static void k_int1_on(void)
{
	masked = 0u;
}

/* kernel/kshared.h holds SDCC bits and interrupt vectors: the one bit this module uses */
#define SILMA_KERNEL_KSHARED_H
static bool k_dclk_up;

#include "svc/svc_disp_sleep.c"
#include "tests/host/expect.h"

static bool held;
static bool rest;
static bool code_set;
static uint8_t sleeps;
static uint8_t wakes;
static bool gate_at_call; /* k_dclk_up as the DPLL verb saw it */
static uint8_t clk_wakes; /* RUN clock asked for, before the DPLL */

bool pnl_psave_held(void)
{
	return held;
}

bool svc_osd_at_rest(void)
{
	return rest;
}

void dpll_sleep(void)
{
	sleeps++;
	gate_at_call = k_dclk_up;
}

bool svc_clk_wake(void)
{
	clk_wakes++;
	return true;
}

bool dpll_wake(void)
{
	EXPECT(clk_wakes == 1u, "%s", "start: the RUN clock comes first");
	if (!code_set)
		return false;
	wakes++;
	gate_at_call = k_dclk_up;
	return true;
}

/* all eight cases of the stop: only running + held + at rest stops */
static void test_stop(void)
{
	uint8_t c;
	bool dark;

	for (c = 0u; c < 8u; c++) {
		k_dclk_up = (c & 1u) != 0u;
		held = (c & 2u) != 0u;
		rest = (c & 4u) != 0u;
		sleeps = 0u;
		gate_at_call = true;
		dark = svc_disp_sleep();
		EXPECT(sleeps == (c == 7u ? 1u : 0u), "stop case %u: %u stops", c, sleeps);
		EXPECT(k_dclk_up == (c != 7u && (c & 1u) != 0u), "stop case %u: gate %u", c,
		       k_dclk_up);
		EXPECT(masked == 0u, "stop case %u: INT1 on again", c);
		EXPECT(dark == !k_dclk_up, "stop case %u: says %u", c, dark);
	}
	EXPECT(!gate_at_call, "%s", "stop: the gate closes before the clock stops");
}

static void test_start(void)
{
	uint8_t c;

	for (c = 0u; c < 4u; c++) {
		k_dclk_up = (c & 1u) != 0u;
		code_set = (c & 2u) != 0u;
		wakes = 0u;
		clk_wakes = 0u;
		gate_at_call = true;
		svc_disp_wake();
		EXPECT(wakes == (c == 2u ? 1u : 0u), "start case %u: %u starts", c, wakes);
		EXPECT(clk_wakes == 1u, "start case %u: the RUN clock", c);
		EXPECT(k_dclk_up == (c != 0u), "start case %u: gate %u", c, k_dclk_up);
		EXPECT(masked == 0u, "start case %u: INT1 on again", c);
		if (c == 2u)
			EXPECT(!gate_at_call, "%s", "start: the gate opens after the clock runs");
	}
}

int main(void)
{
	test_stop();
	test_start();
	return expect_summary("test_disp_sleep");
}
