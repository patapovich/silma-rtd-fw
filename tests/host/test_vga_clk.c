// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/vga_clk: worked numbers of three modes, then every timing of
 * spec/vga/modes.tsv against the PLL's formula in doubles (VCO, reach of the digital loop, its
 * codes for three delay units), the limits, a running clock that moves, and the H latch edge at all
 * 64 phases.
 */
#include <math.h>
#include <stdio.h>

#include "lib/vga_clk.h"
#include "chip/chip.h"
#include "tests/host/expect.h"

static struct vga_clk c;

struct worked {
	unsigned int hf, ht, m, k, n, slow, res, icp, lock, i, p, scale, edge31;
};

/* at a delay unit of 80 ps (463 in one clock of 26.983 MHz) */
static const struct worked worked[] = {
	{ 315u, 800u, 14u, 1u, 2u, 1u, 6u, 1u, 4u, 4u, 21u, 4u, 0u },
	{ 484u, 1344u, 18u, 2u, 1u, 1u, 2u, 9u, 4u, 9u, 31u, 5u, 2u },
	{ 675u, 2200u, 21u, 11u, 1u, 0u, 2u, 11u, 3u, 14u, 17u, 6u, 3u },
};

static void set(unsigned int hf, unsigned int ht)
{
	c.hf = (uint16_t)hf;
	c.h_total = (uint16_t)ht;
	vga_clk_div(&c);
}

static void test_worked(void)
{
	unsigned int j;

	for (j = 0u; j < ARRAY_LEN(worked); j++) {
		const struct worked *w = &worked[j];

		set(w->hf, w->ht);
		EXPECT(vga_clk_loop(&c, 463u), "loop");
		EXPECT(c.m == w->m && c.k == w->k && c.n == w->n && c.slow == w->slow &&
			       c.res == w->res && c.icp == w->icp && c.lock == w->lock,
		       "%u: M %u K %u N %u slow %u res %u icp %u lock %u", w->hf, c.m, c.k, c.n,
		       c.slow, c.res, c.icp, c.lock);
		EXPECT(c.i == w->i && c.p == w->p && c.p_scale == w->scale, "%u: I %u P %u x%u",
		       w->hf, c.i, c.p, c.p_scale);
		EXPECT(vga_clk_edge(&c, 31u) == w->edge31, "%u: edge %u", w->hf,
		       vga_clk_edge(&c, 31u));
	}
}

static const unsigned int scale_of[] = { 0u, 1u, 4u, 16u, 64u, 128u, 256u, 512u };

/* one clock against the formula; @unit = the chip's measure */
static void check(const char *key, unsigned int hf, unsigned int ht, unsigned int unit)
{
	double f = hf * (double)ht / 10.0, vco, want, ps, i, p;
	int k;

	set(hf, ht);
	k = c.k > 7u ? (int)c.k - 16 : (int)c.k;
	want = f * (c.slow ? 4.0 : 2.0);
	vco = (double)CHIP_XTAL_KHZ * (c.m + k / 16.0) / c.n;
	EXPECT(want >= 60000.0 && want <= 450000.0, "%s: VCO %.0f", key, want);
	/* one step of K below at most: the digital loop reaches 16 */
	EXPECT(vco <= want + 1.0 && want - vco < 14318.0 / 16.0 / c.n + 1.0,
	       "%s: VCO %.0f for %.0f", key, vco, want);
	EXPECT(c.icp <= 31u && c.lock >= 2u && c.lock <= 5u, "%s: icp %u lock %u", key, c.icp,
	       c.lock);
	EXPECT(vga_clk_loop(&c, (uint16_t)unit), "%s: loop", key);
	ps = 1e9 / (unit * (double)CHIP_SYNCP_KHZ);
	/* the code is made with whole M: up to 1 / M less */
	i = hf * ps * (c.m + k / 16.0) / 1192.0 / 64.0;
	EXPECT(c.i <= i + 1.0 && c.i + 1.0 > i * (1.0 - 1.0 / c.m), "%s: I %u, want %.2f", key, c.i,
	       i);
	p = 191.0 * c.i * CHIP_XTAL_KHZ / (c.n * hf / 10.0) / 128.0;
	EXPECT(c.p_scale >= 1u && c.p_scale <= 7u, "%s: scale %u", key, c.p_scale);
	if (c.p_scale >= 1u && c.p_scale <= 7u)
		EXPECT(fabs(c.p * (double)scale_of[c.p_scale] / p - 1.0) < 0.06,
		       "%s: P %u x%u, want %.0f", key, c.p, scale_of[c.p_scale], p);
}

static void test_table(void)
{
	char row_text[512], key[32];
	unsigned int w, h, ht, vt, khz, hf, n = 0u, u;
	static const unsigned int units[] = { 463u, 250u, 900u };
	FILE *f = fopen("spec/vga/modes.tsv", "r");

	EXPECT(f, "no table");
	if (!f)
		return;
	while (fgets(row_text, sizeof(row_text), f)) {
		if (sscanf(row_text, "%31s %u %u %u %u %u", key, &w, &h, &ht, &vt, &khz) != 6)
			continue;
		hf = (10u * khz + ht / 2u) / ht;
		EXPECT(vga_clk_fits((uint16_t)hf, (uint16_t)ht), "%s fits", key);
		for (u = 0u; u < 3u; u++) {
			check(key, hf, ht, units[u]);
			check("trial line", hf, vga_clk_trial((uint16_t)hf), units[u]);
		}
		n++;
	}
	fclose(f);
	EXPECT(n > 50u, "%u rows", n);
}

static void test_limits(void)
{
	EXPECT(vga_clk_trial(315u) == 3200u && vga_clk_trial(484u) == 3200u &&
		       vga_clk_trial(675u) == 3108u,
	       "trial %u %u %u", vga_clk_trial(315u), vga_clk_trial(484u), vga_clk_trial(675u));
	EXPECT(vga_clk_fits(750u, 2800u) && !vga_clk_fits(750u, 2801u), "210 MHz");
	EXPECT(vga_clk_fits(100u, 3200u) && !vga_clk_fits(100u, 3201u), "3200 clocks");
	EXPECT(!vga_clk_fits(1100u, 4095u), "far over");
	set(675u, 2200u);
	c.i = 77u;
	EXPECT(!vga_clk_loop(&c, 0u) && !vga_clk_loop(&c, 0xFFFu) && c.i == 77u, "no measure");
}

/*
 * The edge must stay 12 steps away from H and every phase must count H at the same clock: the
 * latch as a circuit (H is taken by the edge, then by the next rising one, bit 1 adds a clock)
 */
static void test_edge(void)
{
	static const unsigned int modes[][2] = {
		{ 315u, 800u }, { 484u, 1344u }, { 675u, 2200u }, { 750u, 2160u }, { 948u, 2208u }
	};
	unsigned int j, ph;

	for (j = 0u; j < ARRAY_LEN(modes); j++) {
		double path = 245.0 / 64.0 * modes[j][0] * 100.0 * modes[j][1] * 64.0 / 1e9;
		int first = -99;

		set(modes[j][0], modes[j][1]);
		for (ph = 0u; ph < 64u; ph++) {
			unsigned int e = vga_clk_edge(&c, (uint8_t)ph);
			double at = ph + (e & 1u ? 32.0 : 0.0);
			double far = fabs(fmod(at - path + 160.0, 64.0) - 32.0);
			int clocks = (int)ceil((path - at) / 64.0) + (int)(e >> 1);

			if (first == -99)
				first = clocks;
			EXPECT(far >= 11.0, "%u phase %u: edge %u, %.1f steps from H", modes[j][0],
			       ph, e, far);
			EXPECT(clocks == first, "%u phase %u: H at clock %d, not %d", modes[j][0],
			       ph, clocks, first);
		}
	}
}

/* what the PLL makes of its numbers, in crystal clocks / N: M, K with its sign, the loop's sum */
static double made(void)
{
	double sum = c.sum & 0x4000000ul ? (double)c.sum - 134217728.0 : (double)c.sum;

	return c.m + (c.k > 7u ? (int)c.k - 16 : (int)c.k) / 16.0 + sum / 67108864.0;
}

#define MOVED 0.000001 /* the largest error */

/* a running clock moves: the exact one that the loop found, times the new clocks of a line */
static void test_move(void)
{
	static const unsigned int modes[][2] = {
		{ 315u, 800u }, { 484u, 1344u }, { 675u, 2200u }, { 750u, 2160u }, { 948u, 2208u }
	};
	static const uint32_t sums[] = { 0u, 0x123456ul, 0x3FFFFFul, 0x7F00000ul, 0x4100000ul };
	static const int by[] = { 2, -2, 8, -24, 60, -60, 0 };
	unsigned int j, q, b;

	for (j = 0u; j < ARRAY_LEN(modes); j++)
		for (q = 0u; q < ARRAY_LEN(sums); q++)
			for (b = 0u; b < ARRAY_LEN(by); b++) {
				double want, got;

				set(modes[j][0], modes[j][1]);
				c.sum = sums[q];
				want = made() * ((int)modes[j][1] + by[b]) / modes[j][1];
				vga_clk_move(&c, (uint16_t)((int)modes[j][1] + by[b]));
				got = made();
				EXPECT(fabs(got / want - 1.0) < MOVED, "%u by %d: %f, want %f",
				       modes[j][0], by[b], got, want);
				EXPECT((int)c.h_total == (int)modes[j][1] + by[b] &&
					       c.sum < 0x400000ul,
				       "its line, a sum below one step of K");
			}
}

int main(void)
{
	test_move();
	test_worked();
	test_table();
	test_limits();
	test_edge();
	return expect_summary("vga_clk");
}
