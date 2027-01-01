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
#define UP_10     4u
#define DOWN_10   5u
#define UP_12     2u
#define DOWN_12   3u
#define TMDS_BITS 8u  /* bits of a component in one TMDS clock */
#define REF_MIN   70u /* 100 kHz */
/*
 * below 35 MHz at 10 bits one row: N = 4 with 2 x S = 20 holds the 5 (640x480 at 60 Hz has a TMDS
 * clock of 31.5 MHz), down to a VCO of 300 MHz
 */
#define LOW_M 64u
#define LOW_N 4u
#define LOW_S 10u /* also the largest S of any clock */
/*
 * the VCO runs from 300 to 600 MHz: the smallest S that reaches the lower end. As TMDS clocks of
 * S = 1: 300 MHz / 2 x DOWN / UP
 */
#define VCO_MIN_10 1875u /* 100 kHz */
#define VCO_MIN_12 2250u /* 100 kHz */

/* the clock that leaves the PLL is the VCO over this and S */
#define OUT_DIV 2u

struct deep_clk XDATA deep_clk;

/* the numbers are made in deep_clk itself: release DP images have no XDATA to spare */
uint8_t deep_clk_plan(uint16_t rate_100khz, uint8_t bpc) BANKED
{
	uint16_t s = (bpc == DEEP_BPC_10 ? VCO_MIN_10 - 1u : VCO_MIN_12 - 1u) / rate_100khz;

	if (s >= LOW_S)
		return 0u;
	deep_clk.pll.div_s = (uint8_t)(LO8(s) + 1u);
	/* how many times the ratio's own N */
	deep_clk.n = (uint8_t)(rate_100khz / REF_MIN) / (bpc == DEEP_BPC_10 ? DOWN_10 : DOWN_12);
	if (deep_clk.n == 0u) { /* 10 bits only: S has refused so slow a clock of 12 */
		deep_clk.pll.m = LOW_M - SCLK_CODE_LESS;
		deep_clk.n = LOW_N - SCLK_CODE_LESS;
		deep_clk.pll.div_s = LOW_S;
		return 1u;
	}
	deep_clk.pll.m = (uint8_t)(deep_clk.n * deep_clk.pll.div_s);
	if (bpc == DEEP_BPC_10) {
		deep_clk.pll.m *= OUT_DIV * UP_10;
		deep_clk.n *= DOWN_10;
	} else {
		deep_clk.pll.m *= OUT_DIV * UP_12;
		deep_clk.n *= DOWN_12;
	}
	deep_clk.pll.m -= SCLK_CODE_LESS;
	deep_clk.n -= SCLK_CODE_LESS;
	return 1u;
}

/* tmds x 8 / bits, rounded up: as tmds less a fifth or a third of it */
uint16_t deep_pixel(uint16_t tmds, uint8_t bits) BANKED
{
	if (bits == 0u)
		return tmds;
	LDIV.n = (uint32_t)tmds * TMDS_BITS + bits - 1u;
	LDIV.d = bits;
	long_div_far();
	return (uint16_t)LDIV.q;
}
