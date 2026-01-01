// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test: the display plan of the input look (loader/first_dplan.c) gives line length, frame
 * and sync delay of the plan the other board proved (lib/mode_policy.c, lib/disp_plan.c), the PLL
 * registers of the factory firmware's rule, and a length and a correction that hold
 * against the same sums in floating point. The file is taken in whole, for its static parts.
 */
#include <math.h>
#include <string.h>

#include "loader/first_dplan.c"
#include "loader/first_dstream.c"

struct first_stream XDATA first_stream; /* loader/first_stream.c, which writes registers */

#include "chip_cfg.h"
#include "lib/disp_plan.h"
#include "lib/mode_policy.h"
#include "tests/host/expect.h"

#define COUNT_HZ      26984.0
#define XTAL_HZ       14318180.0
#define PLAN_CLK      70u /* input clocks two delays may differ by: what rounding makes of them */
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define MODES         ARRAY_SIZE(modes)

static const struct {
	const char *name;
	uint16_t ht, vt, w, h, hs, vs;
	uint32_t khz;
} modes[] = {
	{ "720p50", 1980, 750, 1280, 720, 219, 19, 74250 },
	{ "720p60", 1650, 750, 1280, 720, 219, 19, 74250 },
	{ "480p", 858, 525, 720, 480, 121, 35, 27000 },
	{ "576p", 864, 625, 720, 576, 131, 43, 27000 },
	{ "800x600", 1056, 628, 800, 600, 215, 26, 40000 },
	{ "1024x768", 1344, 806, 1024, 768, 295, 34, 65000 },
	{ "1280x1024", 1688, 1066, 1280, 1024, 359, 40, 108000 },
	{ "1080p60", 2200, 1125, 1920, 1080, 191, 40, 148500 },
	{ "1080p50", 2640, 1125, 1920, 1080, 191, 40, 148500 },
	{ "1080p24", 2750, 1125, 1920, 1080, 191, 40, 74250 },
	{ "2048x1536", 2208, 1580, 2048, 1536, 111, 36, 209250 },
	{ "640x480", 800, 525, 640, 480, 143, 34, 25175 },
};

/* what the factory firmware writes for a display clock (emulated) */
static const struct {
	uint32_t khz;
	uint8_t m, loop, div;
	uint16_t offset;
} rates[] = {
	{ 205343, 0x3B, 0x7B, 0, 0x7A0 },
	{ 176640, 0x33, 0x7B, 0, 0x8D2 },
	{ 211968, 0x3D, 0x7C, 0, 0x7AF },
	{ 150000, 0x2B, 0x7A, 0, 0x8CD },
};

#define in   first_dplan_in
#define plan first_dplan

static void from_mode(unsigned int i)
{
	in.clock = (uint16_t)lround(modes[i].khz * 1000.0 / COUNT_HZ);
	in.h_total = modes[i].ht;
	in.v_total = modes[i].vt;
	in.width = modes[i].w;
	in.height = modes[i].h;
	in.h_start = modes[i].hs;
	in.v_start = modes[i].vs;
}

static double pll_hz(void)
{
	return (plan.m + 2) * XTAL_HZ / 4.0 / (1 << plan.div) * (1.0 - plan.offset / 32768.0);
}

/* the display clock that makes both frames last the same */
static double exact_hz(uint32_t khz)
{
	return plan.frame * (khz * 1000.0) / ((double)in.h_total * in.v_total);
}

static void test_against_library(void)
{
	static struct policy_in pin;
	static struct policy_panel panel = { DPLAN_WIDTH, DPLAN_HEIGHT, DPLAN_V_START };
	static struct mode_decision dec;
	static struct video_timing tim;
	static struct video_window win;
	static struct disp_panel_geom geom;
	static struct disp_plan ref;
	unsigned int i;

	geom.width = DPLAN_WIDTH;
	geom.height = DPLAN_HEIGHT;
	geom.h_start = DPLAN_H_START;
	geom.v_start = DPLAN_V_START;
	geom.v_sync = DPLAN_V_SYNC;
	for (i = 0; i < MODES; i++) {
		const char *n = modes[i].name;
		uint32_t a, b;

		memset(&pin, 0, sizeof(pin));
		memset(&tim, 0, sizeof(tim));
		memset(&win, 0, sizeof(win));
		memset(&ref, 0, sizeof(ref));
		from_mode(i);
		pin.pixel_khz = modes[i].khz;
		pin.h_total = in.h_total;
		pin.v_total = in.v_total;
		pin.h_active = in.width;
		pin.v_active = in.height;
		pin.pixel_rep = 1;
		tim.pixel_khz = modes[i].khz;
		tim.h_total = in.h_total;
		tim.v_total = in.v_total;
		tim.h_active = in.width;
		tim.v_active = in.height;
		win.h_start = in.h_start;
		win.v_start = in.v_start;
		(void)mode_policy_decide(&pin, 0, &panel, &dec);
		EXPECT(dec.reason == 0, "%s: the library refuses, %u", n, dec.reason);
		EXPECT(disp_plan_scaled(&tim, &win, &geom, &dec, &ref) == 0, "%s: no plan", n);
		EXPECT(first_dplan_make(), "%s: refused", n);
		EXPECT(plan.dh == ref.dh_total, "%s: %u clocks a line, %u", n, plan.dh,
		       ref.dh_total);
		EXPECT(plan.dv == ref.dv_total, "%s: %u lines, %u", n, plan.dv, ref.dv_total);
		/*
		 * the input look keeps the 3 lines it ran with (spec/first.md); the library's own
		 * Dt of a height scale-up is another one (spec/video/disp_plan.tsv sync_dt_up)
		 */
		if (ref.win_h > ref.height)
			ref.dt = 3u * CHIP_SYNC_DT_PER_LINE;
		a = (uint32_t)plan.lines * in.h_total + plan.rest;
		b = disp_sync_delay(&ref, &tim, &geom); /* fills in the shift, too */
		EXPECT(plan.shift == ref.dv_shift, "%s: shift %u, %u", n, plan.shift, ref.dv_shift);
		EXPECT(a <= b + PLAN_CLK && b <= a + PLAN_CLK, "%s: delay %lu, %lu", n,
		       (unsigned long)a, (unsigned long)b);
		EXPECT(plan.rest < in.h_total, "%s: rest %u", n, plan.rest);
		EXPECT(fabs(pll_hz() / exact_hz(modes[i].khz) - 1.0) < 0.0015,
		       "%s: clock %.0f, %.0f", n, pll_hz(), exact_hz(modes[i].khz));
	}
}

static void test_pll(void)
{
	uint32_t hz;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(rates); i++) {
		dp_pll(rates[i].khz * 1000UL);
		EXPECT(plan.m == rates[i].m && plan.loop == rates[i].loop &&
			       plan.div == rates[i].div,
		       "%lu kHz: M %02X loop %02X div %u", (unsigned long)rates[i].khz, plan.m,
		       plan.loop, plan.div);
		EXPECT(plan.offset + 1 >= rates[i].offset && plan.offset <= rates[i].offset + 1,
		       "%lu kHz: offset %03X, %03X", (unsigned long)rates[i].khz, plan.offset,
		       rates[i].offset);
	}
	for (hz = 71000000UL; hz <= 240000000UL; hz += 12347UL) {
		dp_pll(hz);
		EXPECT(fabs(pll_hz() - hz) < hz / 25000.0, "%lu Hz: %.0f", (unsigned long)hz,
		       pll_hz());
		EXPECT(plan.offset > 1000 && plan.offset < 3100, "%lu Hz: offset %u, no room",
		       (unsigned long)hz, plan.offset);
	}
}

/* the loop closed: a clock off by up to 0.4 percent is right after one correction */
static void test_trim(void)
{
	static const double units[] = { XTAL_HZ, 179e6 }; /* what the counters may run on */
	unsigned int i, u;
	int off;

	for (i = 0; i < MODES; i++) {
		for (u = 0; u < 2; u++) {
			for (off = -40; off <= 40; off += 5) {
				double pix = modes[i].khz * 1000.0 * (1.0 + off / 10000.0);
				double ci, cd, w, last;
				uint32_t count, want;

				from_mode(i);
				(void)first_dplan_make();
				ci = ((in.height - 1.0) * in.h_total + in.width) / pix * units[u];
				w = (1535.0 * plan.dh + 2048.0) * in.h_total * in.v_total /
				    plan.frame / pix * units[u];
				count = (uint32_t)ci;
				if (count >= 1UL << 22)
					continue;
				want = first_dplan_want(count);
				EXPECT(fabs(want - w) <= 2.0 + w * 0.000003, "%s: wants %lu, %.1f",
				       modes[i].name, (unsigned long)want, w);
				cd = (1535.0 * plan.dh + 2048.0) / pll_hz() * units[u];
				EXPECT(first_dplan_trim((uint32_t)cd, want), "%s: no trim at %d",
				       modes[i].name, off);
				/* what is left of the short last line */
				last = pll_hz() / pix * in.h_total * in.v_total -
				       (plan.dv - 1.0) * plan.dh;
				EXPECT(fabs(last - (plan.dh - 150.0)) < 120.0,
				       "%s: last line %.0f of %u at %d", modes[i].name, last,
				       plan.dh, off);
			}
		}
	}
	/* no correction */
	from_mode(0);
	(void)first_dplan_make();
	EXPECT(!first_dplan_trim(278000UL, 275000UL), "one percent too long");
	EXPECT(!first_dplan_trim(0UL, 275000UL), "no count");
	EXPECT(!first_dplan_trim(275000UL, 0UL), "nothing wanted");
	EXPECT(!first_dplan_trim(0UL, 0UL), "neither");
	plan.offset = 3u;
	EXPECT(!first_dplan_trim(275100UL, 275000UL) && plan.offset == 3u, "below 0");
	plan.offset = DPLAN_OFFSET_MAX - 3u;
	EXPECT(!first_dplan_trim(275000UL, 275100UL) && plan.offset == DPLAN_OFFSET_MAX - 3u,
	       "above 12 bits");
}

static void test_refused(void)
{
	static const struct first_dplan_in bad[] = {
		{ 2752, 1980, 750, 0, 720, 219, 19 },
		{ 2752, 1980, 750, 1280, 0, 219, 19 },
		{ 2752, 1980, 750, 1980, 720, 219, 19 },
		{ 2752, 1980, 720, 1280, 720, 219, 19 },
		{ 2752, 1980, 750, 1280, 720, 219, 3 },
		{ 2752, 1980, 750, 1280, 720, 219, 800 },
		{ 10742, 2720, 1700, 2560, 1600, 300, 40 },
		{ 5503, 2200, 1125, 2100, 1080, 191, 40 },
		{ 10742, 1300, 750, 1280, 720, 219, 19 },
		{ 930, 1980, 750, 1280, 720, 219, 19 },
	};
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(bad); i++) {
		in = bad[i];
		EXPECT(!first_dplan_make(), "bad picture %u has a plan", i);
	}
}

/* the stream of a plan against the one the services put on such a link, and that of the colour look
 */
static void test_stream(void)
{
	static struct disp_plan ref;
	static struct dp_link link = { 0x0Au, 4u, 8u, 32u }; /* 2.7 Gb/s, 4 lanes, 8 bits, TU 32 */
	static struct dp_stream want;
	unsigned int i, tu;

	for (i = 0; i < MODES; i++) {
		const char *n = modes[i].name;

		from_mode(i);
		EXPECT(first_dplan_make(), "%s: refused", n);
		first_dstream_make();
		memset(&ref, 0, sizeof(ref));
		ref.dh_total = plan.dh;
		ref.dv_total = plan.dv;
		ref.dclk_hz = (uint32_t)lround(pll_hz());
		disp_stream(&ref, &link, &want);
		tu = want.tu_int * 8u + want.tu_frac;
		EXPECT(first_stream.h_total == want.h_total && first_stream.v_total == want.v_total,
		       "%s: totals %u x %u", n, first_stream.h_total, first_stream.v_total);
		EXPECT(first_stream.v_start == DPLAN_V_START + plan.shift, "%s: V start %u", n,
		       first_stream.v_start);
		/* the library counts in kHz with a link clock of 270 MHz: one of 25000 */
		EXPECT(first_stream.mvid + 1u >= want.mvid && first_stream.mvid <= want.mvid + 1u,
		       "%s: Mvid %u, %lu", n, first_stream.mvid, (unsigned long)want.mvid);
		EXPECT(first_stream.tu == tu, "%s: fill %u, %u", n, first_stream.tu, tu);
	}
	/* loader/first_colour.c: CO_MVID and CO_TU for 205.343 MHz */
	plan.m = 0x3Bu;
	plan.div = 0u;
	plan.offset = 1952u;
	first_dstream_make();
	EXPECT(first_stream.mvid == 24921u && first_stream.tu == 146u, "Mvid %u, fill %u",
	       first_stream.mvid, first_stream.tu);
	/* the divider halves it, and the largest M does not run over */
	plan.div = 1u;
	first_dstream_make();
	EXPECT(first_stream.mvid == 12461u, "Mvid %u with the divider", first_stream.mvid);
	plan.m = 0x4Bu;
	plan.div = 0u;
	plan.offset = 0u;
	first_dstream_make();
	EXPECT(first_stream.mvid == 33451u && first_stream.tu == 196u,
	       "Mvid %u, fill %u at the top", first_stream.mvid, first_stream.tu);
}

/* any size a source may send: a plan stays in the panel's range, no sum runs over */
static void test_sweep(void)
{
	unsigned int plans = 0;
	uint16_t w, h, c, bl;

	for (h = 300; h <= 1536; h += 37)
		for (w = 320; w <= 2048; w += 173)
			for (bl = 20; bl <= 120; bl += 25)
				for (c = 900; c <= 10742; c += 611) {
					in.clock = c;
					in.width = w;
					in.height = h;
					in.h_total = w + bl * 4u;
					in.v_total = h + bl;
					in.h_start = bl * 2u;
					in.v_start = bl / 2u;
					if (!first_dplan_make())
						continue;
					plans++;
					EXPECT(plan.dh >= DP_DH_MIN && plan.dh <= DP_DH_MAX &&
						       plan.dv > 1542 + plan.shift &&
						       plan.lines < in.v_total &&
						       pll_hz() < 219.5e6,
					       "%ux%u clock %u: %u x %u, %u lines, %.0f Hz", w, h,
					       c, plan.dh, plan.dv, plan.lines, pll_hz());
				}
	EXPECT(plans > 500, "only %u plans", plans);
}

int main(void)
{
	test_against_library();
	test_pll();
	test_trim();
	test_refused();
	test_stream();
	test_sweep();
	return expect_summary("test_first_dplan");
}
