// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/deep_clk: the PLL numbers and charge pump codes the factory firmware gives for
 * its deep colour modes and the four calibration codes, and a sweep of every
 * TMDS clock the receiver takes: the exact ratio, the VCO and the reference in their ranges.
 */
#include <stdint.h>
#include <stdio.h>

#include "lib/deep_clk.h"
#include "tests/host/expect.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define RATE_MAX      3400u
#define VCO_LO        2980u /* 300 MHz; the pixel clock is rounded to 100 kHz, 2 x S = 20 of it */
#define VCO_HI        6000u
#define REF_LO        62u /* 6.2 MHz in 100 kHz */
#define REF_HI        140u

struct golden {
	uint16_t rate_100khz;
	uint8_t bpc, m, n, s;
};

static const struct golden golden[] = {
	{ 315, 10, 64, 4, 10 },  { 378, 12, 24, 3, 6 },   { 500, 10, 32, 5, 4 },
	{ 813, 10, 48, 10, 3 },  { 928, 10, 48, 10, 3 },  { 1114, 12, 60, 15, 3 },
	{ 1233, 10, 48, 15, 2 }, { 1479, 12, 56, 21, 2 }, { 1620, 12, 56, 21, 2 },
	{ 1856, 10, 80, 25, 2 }, { 2228, 12, 80, 30, 2 }, { 2616, 10, 56, 35, 1 },
	{ 3139, 12, 56, 42, 1 }, { 3019, 10, 64, 40, 1 },
};

/* the factory's code by M (columns) and calibration code (rows); NOT_RUN = no run of the pair */
#define NOT_RUN 0xFFu
static const uint8_t pump_m[] = { 24, 32, 48, 56, 64, 80 };
static const uint8_t pump[4][6] = {
	{ 3, 5, 7, 7, 7, 7 },
	{ 1, 2, 4, 5, NOT_RUN, 7 },
	{ 1, 1, NOT_RUN, NOT_RUN, NOT_RUN, 5 },
	{ 1, 1, 2, 3, NOT_RUN, 5 },
};

static void sweep(uint8_t bpc)
{
	uint16_t rate;

	for (rate = 1u; rate <= RATE_MAX; rate++) {
		uint8_t ok = deep_clk_plan(rate, bpc);
		uint32_t vco, ref;

		if (rate < (bpc == DEEP_BPC_10 ? 188u : 225u)) {
			EXPECT(!ok, "%u at %u bits: refused", rate, bpc);
			continue;
		}
		EXPECT(ok, "%u at %u bits: planned", rate, bpc);
		vco = (uint32_t)rate * (deep_clk.pll.m + 2u) / (deep_clk.n + 2u);
		ref = (uint32_t)rate / (deep_clk.n + 2u);
		EXPECT((uint32_t)(deep_clk.pll.m + 2u) * bpc ==
			       16u * (deep_clk.n + 2u) * deep_clk.pll.div_s,
		       "%u at %u bits: the ratio", rate, bpc);
		EXPECT(vco >= VCO_LO && vco <= VCO_HI, "%u at %u bits: VCO %u", rate, bpc, vco);
		EXPECT((ref >= REF_LO || (deep_clk.n + 2u) == 4u) && ref <= REF_HI,
		       "%u at %u bits: ref %u", rate, bpc, ref);
	}
}

int main(void)
{
	unsigned int i, k;

	for (i = 0u; i < ARRAY_SIZE(golden); i++) {
		const struct golden *g = &golden[i];

		EXPECT(deep_clk_plan(g->rate_100khz, g->bpc), "%u at %u bits", g->rate_100khz,
		       g->bpc);
		EXPECT((deep_clk.pll.m + 2u) == g->m && (deep_clk.n + 2u) == g->n &&
			       deep_clk.pll.div_s == g->s,
		       "%u at %u bits: M %u N %u S %u, factory %u %u %u", g->rate_100khz, g->bpc,
		       (deep_clk.pll.m + 2u), (deep_clk.n + 2u), deep_clk.pll.div_s, g->m, g->n,
		       g->s);
	}
	for (i = 0u; i < ARRAY_SIZE(pump); i++) {
		for (k = 0u; k < ARRAY_SIZE(pump_m); k++)
			EXPECT(pump[i][k] == NOT_RUN ||
				       sclk_pump((uint8_t)(pump_m[k] - 2u),
						 (uint8_t)(SCLK_PUMP_TMDS + i)) == pump[i][k],
			       "pump M %u cal %u: %u", pump_m[k], i,
			       sclk_pump((uint8_t)(pump_m[k] - 2u), (uint8_t)(SCLK_PUMP_TMDS + i)));
	}
	sweep(DEEP_BPC_10);
	sweep(DEEP_BPC_12);
	EXPECT(deep_pixel(2228u, 12u) == 1486u && deep_pixel(1856u, 10u) == 1485u, "%s",
	       "pixel rate");
	EXPECT(deep_pixel(1856u, 8u) == 1856u && deep_pixel(1856u, 0u) == 1856u, "%s",
	       "8 bits or no depth: as it is");
	EXPECT(deep_pixel(1856u, 16u) == 928u && deep_pixel(1856u, 32u) == 464u &&
		       deep_pixel(1856u, 20u) == 743u,
	       "%s", "pixels sent two or four times, with 10 bits too");
	EXPECT(deep_pixel(U16_MAX, 8u) == U16_MAX, "%s", "the top");
	for (uint32_t t = 0u; t <= U16_MAX; t += 7u)
		EXPECT(deep_pixel((uint16_t)t, 10u) == t - t / 5u &&
			       deep_pixel((uint16_t)t, 12u) == t - t / 3u,
		       "%u: a fifth or a third less", (unsigned int)t);
	return expect_summary("test_deep_clk");
}
