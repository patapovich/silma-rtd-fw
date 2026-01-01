/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The backlight level as an ON time and a period (spec/backlight.md BLD.CURVE, BLD.DARK), for
 * hal/bl_pwm.c. Pure arithmetic, times in counts of the PWM's time base.
 */
#ifndef SILMA_LIB_BL_DUTY_H
#define SILMA_LIB_BL_DUTY_H

#include <stdint.h>

#include "port/compiler.h"

/* bl_duty_level(): steady on; every lower level is a point of the usable band */
/* 1/32768 steps: 8 x a band of up to 7308 counts (1000 Hz) times a level fits 32 bits */
#define BL_LEVEL_FULL 0x8000u

/*
 * 300 Hz with 75 us ON is steady light and dark enough for the lowest one;
 * the first frequency above it that keeps BL_BEAT_HZ from the multiples of BL_RATE_*_HZ on
 * both sides with room for the rounding (BLD.DARK)
 */
#define BL_FLOOR_HZ 318u
/*
 * BLD.DARK: how far the dark end's frequency stays from the multiples of the usual frame
 * rates 24, 25 and 30 Hz, and so from those of 48, 50 and 60 Hz
 */
#define BL_BEAT_HZ   4u
#define BL_RATE_A_HZ 30u
#define BL_RATE_B_HZ 25u
#define BL_RATE_C_HZ 24u

/**
 * struct bl_duty - the arguments and the result of bl_duty_level()
 * @clk: counts per second
 * @level: 0 to BL_LEVEL_FULL - 1
 * @low: shortest ON time
 * @high: longest ON time at @hz
 * @floor_hz: frequency of level 0, at most @hz; @hz = one frequency for every level
 * @hz: in: the set frequency; out: the one of the level
 * @period: in: the period at @hz; out: the one of the level
 * @on: out: ON time
 */
struct bl_duty {
	uint32_t clk;
	uint16_t level;
	uint16_t low;
	uint16_t high;
	uint16_t floor_hz;
	uint16_t hz;
	uint16_t period;
	uint16_t on;
};

/* one caller, hal/bl_pwm.c: a struct in place costs no pointer and no IRAM */
extern struct bl_duty XDATA bl_duty;

/**
 * bl_duty_level() - ON time and period of a level, in bl_duty
 *
 * The share of the ON time in the period is linear in the level, from @low at @floor_hz to @high at
 * @hz. Where it asks for less than @low at @hz, the ON time stays at @low and the period grows; a
 * frequency near a multiple of a frame rate moves down to the next good one with the share kept.
 * Context: main only (the one struct); BANKED: code bank 6.
 */
void bl_duty_level(void) BANKED;

#endif /* SILMA_LIB_BL_DUTY_H */
