// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The backlight level as an ON time and a period (lib/bl_duty.h). One operation a statement on
 * module scratch: the compiler would keep the parts of a 32-bit expression in IRAM, which is full.
 */
#include "lib/bl_duty.h"

/*
 * shares of the light in 1/8 counts of a period at the set frequency, 0.13 % of the light
 * at the floor: the finest in which the longest period (7308 counts, 1000 Hz) fits 16 bits
 */
#define SHARE_PARTS 8u

struct bl_duty XDATA bl_duty;

#define D bl_duty

static uint32_t XDATA big;
static uint16_t XDATA share;
static uint16_t XDATA base;     /* period at the set frequency */
static uint16_t XDATA share_hz; /* frequency that gives the share with the shortest ON time */
/*
 * clear_of(): the frequency before the round and the rate looked at. Here, not in registers saved
 * round the calls: the key way to a new level is among the deepest in the stack
 */
static uint16_t XDATA round_hz;
static uint8_t XDATA rate;

/* big / @by, rounded: the half is a bit of the quotient, no 32-bit sum of two variables */
static uint16_t big_div(uint16_t by)
{
	big <<= 1u;
	big /= by;
	big += 1u;
	big >>= 1u;
	return (uint16_t)big;
}

/* a frequency within BL_BEAT_HZ of a multiple of @hz goes down to the next one that is not */
static void clear_of(uint8_t hz)
{
	uint8_t rest;

	rate = hz;
	rest = (uint8_t)(D.hz % rate);
	if (rest < BL_BEAT_HZ)
		rest += BL_BEAT_HZ;
	else if ((uint8_t)(rate - rest) < BL_BEAT_HZ)
		rest -= (uint8_t)(rate - BL_BEAT_HZ);
	else
		return;
	D.hz -= rest;
}

/*
 * the next frequency down that is clear of every rate, in a few rounds: one Hz a round took 3 ms
 *, too long for a step of the brightness ramp
 */
static void clear_of_all(void)
{
	do {
		round_hz = D.hz;
		clear_of(BL_RATE_A_HZ);
		clear_of(BL_RATE_B_HZ);
		clear_of(BL_RATE_C_HZ);
	} while (D.hz != round_hz);
}

/*
 * BLD.DARK: share asks for less than the shortest ON time at the set frequency: that ON time and a
 * longer period. A frequency that could beat against the display goes down to the next good one;
 * the ON time grows with its period, so the light stays
 */
static void glide(void)
{
	D.on = D.low;
	big = D.low;
	big *= SHARE_PARTS;
	big *= base;
	D.period = big_div(share);
	big = D.clk;
	D.hz = big_div(D.period);
	share_hz = D.hz;
	clear_of_all();
	if (D.hz == share_hz)
		return;
	big = D.clk;
	D.period = big_div(D.hz);
	big = share;
	big *= D.period;
	big /= SHARE_PARTS;
	D.on = big_div(base);
}

void bl_duty_level(void) BANKED
{
	base = D.period;
	/* the light of level 0: the shortest ON time at the lowest frequency */
	big = D.low;
	big *= SHARE_PARTS;
	big *= D.floor_hz;
	big /= D.hz;
	share = (uint16_t)big;
	/* and the part of the way up from it */
	big = (uint16_t)(D.high * SHARE_PARTS - share);
	big *= D.level;
	big += (BL_LEVEL_FULL >> 1);
	big /= BL_LEVEL_FULL;
	share += (uint16_t)big;
	D.on = (uint16_t)(share + (SHARE_PARTS >> 1)) / SHARE_PARTS;
	if (D.on < D.low)
		glide();
}
