// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display PLL with an M / N divider (RL6432). STAND-IN: no verb writes a register and the clock
 * never runs, so the display service never gets past its clock. The registers and the order of the
 * writes are known from the first images of that chip (loader/first_dstream.c, spec/first.md);
 * they move here when the transmitter of the full firmware is made for it (BL-446).
 */
#include "ip/dpll/dpll.h"

void dpll_power(bool on) BANKED
{
	(void)on;
}

uint8_t dpll_set_khz_step(uint32_t khz) BANKED
{
	(void)khz;
	return STEP_FAIL;
}

void dpll_trim(int16_t steps) BANKED
{
	(void)steps;
}

void dpll_sleep(void) BANKED
{
}

bool dpll_wake(void) BANKED
{
	return false;
}

uint32_t dpll_code(void) BANKED
{
	return 0u;
}

bool dpll_is_on(void) BANKED
{
	return false;
}
