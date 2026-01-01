// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
#include "chip/chip.h" /* CHIP_WORK_ABS */
#include "lib/phase_window.h"

#if !(defined(__SDCC) && CHIP_WORK_ABS) /* else kernel/mem_state_abs.s has it */
struct phase_window XDATA phase_window;
#endif

/**
 * phase_window_start() - before the first step of a sweep
 *
 * Context: main.
 */
void phase_window_start(void)
{
	phase_window.from = PHASE_NONE;
	phase_window.lo = 0u;
	phase_window.len = 0u;
	phase_window.first_lo = PHASE_NONE;
	phase_window.first_end = 0u;
	phase_window.zero = 0u;
}

/**
 * phase_window_add() - one step of the sweep, in rising order from 0
 * @at: the step, below PHASE_NONE
 * @good: 1: the memory answered right
 *
 * Context: main.
 */
void phase_window_add(uint8_t at, uint8_t good)
{
	uint8_t len;

	if (good) {
		if (at == 0u)
			phase_window.zero = 1u;
		if (phase_window.first_lo == PHASE_NONE)
			phase_window.first_lo = at;
		if (phase_window.from == PHASE_NONE)
			phase_window.from = at;
		return;
	}
	if (phase_window.from == PHASE_NONE)
		return;
	len = at - phase_window.from;
	if (len > phase_window.len) {
		phase_window.lo = phase_window.from;
		phase_window.len = len;
	}
	if (phase_window.first_end == 0u)
		phase_window.first_end = at;
	phase_window.from = PHASE_NONE;
}

/* the middle of the widest window that has ended, 0 without one */
static uint8_t window_middle(void)
{
	return phase_window.lo + (phase_window.len >> 1);
}

/*
 * the same with a window that is open at the end of the sweep: that one when it is wider than the
 * other one's middle is far from 0
 */
static uint8_t window_middle_open(uint8_t end)
{
	uint8_t mid = window_middle();

	if (phase_window.from != PHASE_NONE && end - phase_window.from > mid)
		mid = (uint8_t)((uint16_t)(end + phase_window.from) >> 1);
	return mid;
}

/**
 * phase_window_clock() - delay of the memory's clock
 * @end: the step behind the last one of the sweep
 *
 * Context: main.
 * Return: 0 when that is good, else the middle of the first window
 */
uint8_t phase_window_clock(uint8_t end)
{
	if (phase_window.zero || phase_window.first_lo == PHASE_NONE)
		return 0u;
	if (phase_window.first_end != 0u)
		end = phase_window.first_end;
	return (uint8_t)((uint16_t)(end + phase_window.first_lo) >> 1);
}

/**
 * phase_window_write() - delay of the write strobes
 * @half: steps of the delay line in half a clock, the last step of the sweep
 *
 * Context: main.
 * Return: the middle of the widest window, or half of it when the window fills most of the sweep;
 * 0 when that is good and the window is narrower
 */
uint8_t phase_window_write(uint8_t half)
{
	uint8_t mid = window_middle();

	if (mid > half >> 1 && phase_window.len > (half >> 1) + (half >> 2))
		return mid >> 1;
	return phase_window.zero ? 0u : mid;
}

/**
 * phase_window_gate() - delay of the window in which read strobes count
 * @end: the step behind the last one of the sweep
 *
 * Context: main.
 * Return: half of the middle: the gate has to be open before the first strobe
 */
uint8_t phase_window_gate(uint8_t end)
{
	return window_middle_open(end) >> 1;
}

/**
 * phase_window_read() - delay of a read strobe
 * @half: steps of the delay line in half a clock, the last step of the sweep
 *
 * Context: main.
 * Return: half of the middle, or a quarter when the middle is in the upper half of the sweep
 */
uint8_t phase_window_read(uint8_t half)
{
	uint8_t mid = window_middle_open(half);

	return mid >= half >> 1 ? mid >> 2 : mid >> 1;
}
