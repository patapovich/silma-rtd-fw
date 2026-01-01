// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/dp_clk: the register values the factory firmware's own routines give for five
 * modes, three link rates and the five colour depths, a sweep of the whole
 * clock range against the PLL's formula in doubles, and the refusals.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/dp_clk.h"
#include "tests/host/expect.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define RBR  6u
#define HBR  10u
#define HBR2 20u
/* the depth code of 8 bits per component */
#define CODE_8  1u
#define CODE_10 2u
/* the factory rounds the clock and its quotients: up to 13 ppm (28 steps of the offset) off */
#define OFFS_TOL  32
#define P_TOL     2
#define HALF_TOL  2
#define DELAY_TOL 4
/* its line of a field is up to 0.1 % off: this is under a hundredth of a line */
#define FIELD_TOL 20
#define PPM2      0.000002

/* a delay of the record with its third byte */
#define DELAY(d) (((uint32_t)(d##_hi) << 16) | (d))

struct golden {
	const char *name;
	uint32_t khz;
	uint16_t ht, vt, ha, va;
	uint8_t rate;
	uint32_t offs;
	uint8_t m, o, s, every, slow;
	uint16_t p, half, delay;
};

static const struct golden golden[] = {
	{ "2048x1536 RBR", 98550, 2128, 1560, 2048, 1536, RBR, 0x29B64, 0x19, 1, 1, 1, 0, 0x2B0C,
	  0x123, 0x1C2F },
	{ "1080p60 RBR", 148500, 2200, 1125, 1920, 1080, RBR, 0x33330, 0x12, 1, 0, 2, 0, 0x34D7,
	  0x0C8, 0x134F },
	{ "1080p60 HBR", 148500, 2200, 1125, 1920, 1080, HBR, 0x33330, 0x12, 1, 0, 2, 0, 0x34D7,
	  0x0C8, 0x202F },
	{ "640x480 RBR", 25110, 800, 525, 640, 480, RBR, 0x202D0, 0x1A, 1, 4, 0, 1, 0x2134, 0x1AC,
	  0x2BA7 },
	{ "1440p60 HBR", 241380, 2720, 1481, 2560, 1440, HBR, 0x2AD0C, 0x1F, 1, 0, 2, 0, 0x2C30,
	  0x098, 0x1858 },
	{ "1440p60 HBR2", 241380, 2720, 1481, 2560, 1440, HBR2, 0x2AD0C, 0x1F, 1, 0, 2, 0, 0x2C30,
	  0x098, 0x30B1 },
};

static struct video_timing t;
static struct dp_clk c;

static uint32_t offs(void)
{
	return ((uint32_t)c.pll.offs_hi << 16) | ((uint32_t)c.pll.offs_mid << 8) | c.pll.offs_lo;
}

static void set(uint32_t khz, uint16_t ht, uint16_t vt, uint16_t ha, uint16_t va)
{
	memset(&t, 0, sizeof(t));
	t.pixel_khz = khz;
	t.h_total = ht;
	t.v_total = vt;
	t.h_active = ha;
	t.v_active = va;
}

/*
 * the V delay by colour depth code: bits per component, 2048x1536 and 1080p60 on HBR; the second
 * five are YCbCr 4:2:2 (no 6 bits)
 */
static const struct {
	uint8_t depth;
	uint16_t n30, f60;
} depths[] = {
	{ 6, 0x2F6E, 0x207C },  { 8, 0x2EF9, 0x202F },  { 10, 0x2EB2, 0x1FFF },
	{ 12, 0x2E83, 0x1FE1 }, { 16, 0x2E4A, 0x1FBA }, { 0, 0u, 0u },
	{ 8, 0x2FA9, 0x20A3 },  { 10, 0x2F3F, 0x205D }, { 12, 0x2EF9, 0x202F },
	{ 16, 0x2EA2, 0x1FF5 },
};

static void factory_values(void)
{
	const struct golden *g;
	unsigned int i;

	for (g = golden; g < golden + ARRAY_SIZE(golden); g++) {
		set(g->khz, g->ht, g->vt, g->ha, g->va);
		EXPECT(dp_clk_plan(&t, g->rate, CODE_8, &c), "%s: refused", g->name);
		EXPECT(labs((long)offs() - (long)g->offs) <= OFFS_TOL, "%s: offset %lX, not %lX",
		       g->name, (unsigned long)offs(), (unsigned long)g->offs);
		EXPECT(c.pll.m == g->m && c.div_o == g->o && c.pll.div_s == g->s,
		       "%s: M %02X O %u S %u", g->name, c.pll.m, c.div_o, c.pll.div_s);
		EXPECT(c.every == g->every && c.slow == g->slow, "%s: every %u slow %u", g->name,
		       c.every, c.slow);
		EXPECT(abs(c.track_p - g->p) <= P_TOL, "%s: P %04X, not %04X", g->name, c.track_p,
		       g->p);
		EXPECT(abs(c.half_line - g->half) <= HALF_TOL, "%s: half line %03X, not %03X",
		       g->name, c.half_line, g->half);
		EXPECT(abs(c.vs_delay - g->delay) <= DELAY_TOL, "%s: V delay %04X, not %04X",
		       g->name, c.vs_delay, g->delay);
	}
	for (i = 0u; i < ARRAY_SIZE(depths); i++) {
		if (depths[i].depth == 0u)
			continue;
		set(98550, 2128, 1560, 2048, 1536);
		EXPECT(dp_clk_plan(&t, HBR, (uint8_t)i, &c) &&
			       abs(c.vs_delay - depths[i].n30) <= DELAY_TOL,
		       "2048x1536, %u bits: V delay %04X, not %04X", depths[i].depth, c.vs_delay,
		       depths[i].n30);
		set(148500, 2200, 1125, 1920, 1080);
		EXPECT(dp_clk_plan(&t, HBR, (uint8_t)i, &c) &&
			       abs(c.vs_delay - depths[i].f60) <= DELAY_TOL,
		       "1080p60, %u bits: V delay %04X, not %04X", depths[i].depth, c.vs_delay,
		       depths[i].f60);
	}
	/* charge pump: the factory's codes for the M of N30, 640x480 and 1440p60, no gain step */
	EXPECT(sclk_pump(0x19, 0) == 1u && sclk_pump(0x1A, 1) == 2u && sclk_pump(0x1F, 1) == 2u,
	       "%s", "pump codes of the calibration codes 0 and 1");
	EXPECT(sclk_pump(0x11, 2) == 0u && sclk_pump(0x2B, 2) == 2u, "%s", "pump, code 2");
	EXPECT(sclk_pump(0x11, 3) == 0u && sclk_pump(0x2B, 3) == 1u, "%s", "pump, code 3");
}

/* the clock the codes make, over the whole range: within PPM2, the VCO in its range */
static void sweep(void)
{
	uint32_t khz;
	double vco;
	double out;
	double worst = 0.0;

	for (khz = 8500u; khz < 600000u; khz += 37u) {
		set(khz, 2200, 1125, 1920, 1080);
		if (!dp_clk_plan(&t, HBR, CODE_8, &c)) {
			EXPECT(0, "%lu kHz refused", (unsigned long)khz);
			return;
		}
		vco = 13500.0 * ((double)c.pll.m + 2.0) * (1.0 + offs() / 2097152.0);
		out = vco / (double)(1u << c.div_o) / (c.pll.div_s != 0u ? 2.0 * c.pll.div_s : 1.0);
		if (fabs(out / khz - 1.0) > worst)
			worst = fabs(out / khz - 1.0);
		EXPECT(vco > 269000.0 && vco < 600001.0 && offs() < 0x80000u,
		       "%lu kHz: VCO %.0f kHz, offset %lX", (unsigned long)khz, vco,
		       (unsigned long)offs());
	}
	EXPECT(worst < PPM2, "worst clock error %g", worst);
}

static void refusals(void)
{
	unsigned int blank;
	unsigned int start;

	set(8000, 800, 525, 640, 480);
	EXPECT(!dp_clk_plan(&t, RBR, CODE_8, &c), "%s", "8 MHz: below the PLL");
	set(600000, 4000, 2222, 3840, 2160);
	EXPECT(!dp_clk_plan(&t, HBR2, CODE_8, &c), "%s", "600 MHz: above the PLL");
	set(148500, 1936, 1125, 1920, 1080);
	EXPECT(!dp_clk_plan(&t, HBR, CODE_8, &c), "%s", "16 pixels of blanking");
	set(148500, 2200, 1083, 1920, 1080);
	EXPECT(!dp_clk_plan(&t, HBR, CODE_8, &c), "%s", "3 lines of blanking");
	set(148500, 4096, 1125, 1920, 1080);
	EXPECT(!dp_clk_plan(&t, HBR, CODE_8, &c), "%s", "4096 pixels a line");
	set(148500, 4095, 1125, 1920, 1080);
	EXPECT(dp_clk_plan(&t, HBR, CODE_8, &c), "%s", "4095 pixels a line");
	/* 4 to 6 lines: a made sync that ends before the made start */
	for (blank = 4u; blank <= 6u; blank++) {
		set(148500, 2200, 1080u + blank, 1920, 1080);
		EXPECT(dp_clk_plan(&t, HBR, CODE_8, &c), "%u lines of blanking", blank);
		start = blank - DP_CLK_V_LESS(blank);
		EXPECT(DP_CLK_V_SYNC_LINES(start) == blank - 3u, "%u lines of blanking: sync %u",
		       blank, DP_CLK_V_SYNC_LINES(start));
	}
	/* N30: 9 lines of blanking, the made V sync 2 lines after its start: 2 x 2128 + 264 pixels
	 */
	set(98550, 2128, 1545, 2048, 1536);
	EXPECT(dp_clk_plan(&t, RBR, CODE_8, &c), "%s", "N30: refused");
	EXPECT(c.vs_delay == 0x0E83u, "N30: V delay %04X", c.vs_delay);
	/* 1440x288p50 at HBR2: (4 x 1728 + 264) pixels in half link clocks need the third byte */
	set(27000, 1728, 312, 1440, 288);
	EXPECT(dp_clk_plan(&t, HBR2, CODE_8, &c) && c.vs_delay_hi == 1u && c.vs_delay == 0x1850u,
	       "1440x288 at HBR2: V delay %02X%04X", c.vs_delay_hi, c.vs_delay);
	set(8500, 4095, 65535, 1920, 1080);
	EXPECT(dp_clk_plan(&t, HBR2, CODE_8, &c) && c.half_line == 0xFFFu && c.every == 0u, "%s",
	       "the longest line: the half line stays in its 12 bits");
}

/* the H sync delay of a source with variable refresh, in steps of two pixels */
static void vary(void)
{
	set(197266, 2128, 1545, 2048, 1536);
	EXPECT(dp_clk_vary(&t, CODE_8) == (80u + 256u - 18u) / 2u, "native: %u",
	       dp_clk_vary(&t, CODE_8));
	EXPECT(dp_clk_vary(&t, CODE_10) < dp_clk_vary(&t, CODE_8), "%s",
	       "deeper pixels: fewer of them in half the FIFO");
	set(8500, 800, 525, 400, 480); /* a short line: half of it */
	EXPECT(dp_clk_vary(&t, CODE_8) == (400u + 200u - 18u) / 2u, "short line: %u",
	       dp_clk_vary(&t, CODE_8));
}

#if POLICY_BOB
/*
 * The two V sync delays of an interlaced stream, the factory's own routine run on two field lengths
 *, RBR and HBR: the made V sync at the end of the source's and 4 lines after
 * the blank
 */
static void fields(void)
{
	static const struct {
		const char *name;
		uint32_t khz;
		uint16_t ht, vt, ha, va, start, sync;
		uint8_t less;
		uint32_t far[2][2], near[2][2]; /* by rate: the delay, and a line later */
	} f[] = {
		{ "1080i60",
		  74250,
		  2200,
		  562,
		  1920,
		  540,
		  20,
		  5,
		  7,
		  { { 17098, 19495 }, { 28497, 32497 } },
		  { { 9893, 12290 }, { 16490, 20490 } } },
		{ "1080i50",
		  74250,
		  2640,
		  562,
		  1920,
		  540,
		  20,
		  5,
		  7,
		  { { 20458, 23335 }, { 34098, 38898 } },
		  { { 11814, 14691 }, { 19691, 24491 } } },
		{ "480i",
		  13500,
		  858,
		  262,
		  720,
		  240,
		  18,
		  3,
		  7,
		  { { 37619, 42767 }, { 62699, 71279 } },
		  { { 22175, 27323 }, { 36959, 45539 } } },
		{ "576i",
		  13500,
		  864,
		  312,
		  720,
		  288,
		  22,
		  3,
		  5,
		  { { 27504, 32688 }, { 45840, 54480 } },
		  { { 22318, 27502 }, { 37196, 45836 } } },
	};
	static const uint8_t rates[] = { RBR, HBR };
	unsigned int i;
	unsigned int r;

	for (i = 0u; i < ARRAY_SIZE(f); i++) {
		set(f[i].khz, f[i].ht, f[i].vt, f[i].ha, f[i].va);
		EXPECT(f[i].start > f[i].sync + DP_CLK_FIELD_ROOM &&
			       DP_CLK_FIELD_LESS(f[i].vt, f[i].va, f[i].start, f[i].sync) ==
				       f[i].less,
		       "%s: %d lines", f[i].name,
		       DP_CLK_FIELD_LESS(f[i].vt, f[i].va, f[i].start, f[i].sync));
		for (r = 0u; r < 2u; r++) {
			const uint32_t *far = f[i].far[r];
			const uint32_t *near = f[i].near[r];

			EXPECT(dp_clk_plan(&t, rates[r], CODE_8, &c), "%s: refused", f[i].name);
			dp_clk_field(&t, rates[r], CODE_8, f[i].less, &c);
			EXPECT(labs((long)DELAY(c.vs_delay) - (long)far[0]) <= FIELD_TOL &&
				       labs((long)DELAY(c.vs_late) - (long)far[1]) <= FIELD_TOL,
			       "%s: delays %ld %ld, not %ld %ld", f[i].name,
			       (long)DELAY(c.vs_delay), (long)DELAY(c.vs_late), (long)far[0],
			       (long)far[1]);
			dp_clk_field(&t, rates[r], CODE_8, DP_CLK_V_LESS_LONG, &c);
			EXPECT(labs((long)DELAY(c.vs_delay) - (long)near[0]) <= FIELD_TOL &&
				       labs((long)DELAY(c.vs_late) - (long)near[1]) <= FIELD_TOL,
			       "%s, 4 lines: delays %ld %ld, not %ld %ld", f[i].name,
			       (long)DELAY(c.vs_delay), (long)DELAY(c.vs_late), (long)near[0],
			       (long)near[1]);
		}
	}
}
#else
#define fields() ((void)0)
#endif

int main(void)
{
	factory_values();
	fields();
	vary();
	sweep();
	refusals();
	return expect_summary("test_dp_clk");
}
