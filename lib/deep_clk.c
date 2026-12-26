// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Pixel clock of an HDMI deep colour input (lib/deep_clk.h). The rules are facts read from the
 * factory firmware's register values over 15 modes; the arithmetic is
 * Silma's.
 */
#include "lib/deep_clk.h"
#include "lib/long_div.h"

/*
 * Pixel clock = TMDS clock x 4 / 5 or x 2 / 3. N is a multiple of the 5 or 3, so the ratio is
 * exact, and as large as leaves the PLL a reference of 7 MHz or a little more: one multiple for
 * each 35 or 21 MHz of the TMDS clock
 */
#define UP_10   4u
#define DOWN_10 5u
#define STEP_10 350u /* 100 kHz */
#define UP_12   2u
#define DOWN_12 3u
#define STEP_12 210u /* 100 kHz */
/*
 * below 35 MHz at 10 bits one row: N = 4 with 2 x S = 20 holds the 5 (640x480 at 60 Hz has a TMDS
 * clock of 31.5 MHz), down to a VCO of 300 MHz
 */
#define LOW_M   64u
#define LOW_N   4u
#define LOW_S   10u
#define LOW_MIN 187u /* 18.7 MHz x 16 */
/* the VCO runs from 300 to 600 MHz: the smallest S that reaches the lower end */
#define VCO_MIN 3000u /* 100 kHz */

bool deep_clk_plan(uint16_t rate_100khz, uint8_t bpc, struct deep_clk XDATA *c) BANKED
{
	bool ten = bpc == DEEP_BPC_10;
	uint8_t k = (uint8_t)(rate_100khz / (ten ? STEP_10 : STEP_12));
	uint16_t twice;
	uint16_t vco;
	uint8_t s = 1u;

	if (k == 0u) {
		if (!ten || rate_100khz < LOW_MIN)
			return false;
		c->m = LOW_M;
		c->n = LOW_N;
		c->s = LOW_S;
		return true;
	}
	twice = deep_pixel(rate_100khz, bpc) << 1u;
	for (vco = twice; vco < VCO_MIN; vco += twice)
		s++;
	c->s = s;
	c->n = (uint8_t)(k * (ten ? DOWN_10 : DOWN_12));
	k = (uint8_t)(k * (ten ? UP_10 : UP_12));
	c->m = (uint8_t)((uint8_t)(k * s) << 1u);
	return true;
}

/*
 * the factory's code from M and the VCO's gain at each calibration code, in 64ths: a fixed line
 * through its values, which end at 7
 */
#define GAIN_CAL0  112u
#define GAIN_CAL1  65u
#define GAIN_CAL2  46u
#define GAIN_SHIFT 6u
#define PUMP_SUB   5u
#define PUMP_DIV   10u
#define PUMP_MAX   7u /* three bits */

uint8_t deep_clk_pump(uint8_t m, uint8_t cal) BANKED
{
	uint8_t gain = GAIN_CAL2;
	uint8_t n;

	if (cal == 0u)
		gain = GAIN_CAL0;
	else if (cal == 1u)
		gain = GAIN_CAL1;
	n = (uint8_t)((uint16_t)((uint16_t)m * gain) >> GAIN_SHIFT);
	if (n < PUMP_SUB)
		return 0u;
	n = (uint8_t)((uint8_t)(n - PUMP_SUB) / PUMP_DIV);
	return n > PUMP_MAX ? PUMP_MAX : n;
}

/* the part of the TMDS clock above the pixel clock: a fifth or a third; 0 = none */
static uint8_t part(uint8_t bpc)
{
	if (bpc == DEEP_BPC_10)
		return DOWN_10;
	return bpc == DEEP_BPC_12 ? DOWN_12 : 0u;
}

uint16_t deep_pixel(uint16_t tmds, uint8_t bpc) BANKED
{
	uint8_t d = part(bpc);

	return d == 0u ? tmds : tmds - tmds / d;
}

uint32_t deep_pixel_khz(uint32_t khz, uint8_t bpc) BANKED
{
	uint8_t d = part(bpc);

	if (d == 0u)
		return khz;
	LDIV.n = khz;
	LDIV.d = d;
	long_div_far();
	return khz - LDIV.q;
}
