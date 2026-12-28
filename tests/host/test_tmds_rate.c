// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/tmds_rate and lib/video_timing against the prototypes of INTERFACES section 5
 * and the bench values of mode N30 (2048 x 1536 at 30 Hz, TMDS 98.6328 MHz).
 */
#include <stdio.h>
#include <string.h>

#include "lib/tmds_rate.h"
#include "lib/video_timing.h"
#include "chip/chip.h"
#include "tests/host/expect.h"

#define EXPECT_EQ(a, b)                                                            \
	EXPECT((unsigned long)(a) == (unsigned long)(b), "%s = %lu, want %lu", #a, \
	       (unsigned long)(a), (unsigned long)(b))

/* reference: the formula with doubles, rounded half up */
static unsigned int ref_rate(unsigned int count)
{
	double hz = (count + 1.5) * (double)CHIP_TMDS_COUNT_HZ;

	return (unsigned int)(hz / 100000.0 + 0.5);
}

static void test_rate(void)
{
	unsigned int c;

	EXPECT_EQ(tmds_rate_100khz(3654u), 986u);
	/* pixel clock in kHz, the interval middle; N30 source 98633 kHz (disp_plan.tsv) */
	EXPECT_EQ(tmds_rate_khz(3654u, 8u), 98640u);  /* emulator count */
	EXPECT_EQ(tmds_rate_khz(3653u, 8u), 98613u);  /* bench count */
	EXPECT_EQ(tmds_rate_khz(7306u, 8u), 197186u); /* N60 bench count */
	/* the same picture at 10 and 12 bits: a TMDS clock 5 / 4 and 3 / 2 as fast */
	EXPECT_EQ(tmds_rate_khz(4567u, 10u), 98621u);
	EXPECT_EQ(tmds_rate_khz(5481u, 12u), 98626u);
	EXPECT_EQ(tmds_rate_khz(65535u, 8u), 1768437u); /* top count: no 32-bit wrap */
	/* the count of 98.6328 MHz: floor(f / unit) - 1 */
	EXPECT_EQ((unsigned int)(98632800UL / CHIP_TMDS_COUNT_HZ) - 1u, 3654u);
	for (c = 0u; c < 0x8000u; c++) {
		unsigned int r = tmds_rate_100khz((uint16_t)c), x = ref_rate(c);

		if (r + 1u < x || r > x + 1u) {
			EXPECT_EQ(r, x);
			break;
		}
	}
}

static void test_band(void)
{
	EXPECT_EQ(tmds_band(0u), TMDS_BAND_NONE);
	EXPECT_EQ(tmds_band(219u), TMDS_BAND_NONE);
	EXPECT_EQ(tmds_band(220u), 0u);
	EXPECT_EQ(tmds_band(434u), 0u);
	EXPECT_EQ(tmds_band(435u), 1u);
	EXPECT_EQ(tmds_band(874u), 1u);
	EXPECT_EQ(tmds_band(875u), 2u);
	EXPECT_EQ(tmds_band(986u), 2u); /* N30 = band row B3 (bench) */
	EXPECT_EQ(tmds_band(1499u), 2u);
	EXPECT_EQ(tmds_band(1500u), 3u); /* B3K: KP 0x14 from 150.0 MHz */
	EXPECT_EQ(tmds_band(1749u), 3u);
	EXPECT_EQ(tmds_band(1750u), 4u);
	EXPECT_EQ(tmds_band(1972u), 4u); /* 197.27 MHz = B4 CMU (bench) */
	EXPECT_EQ(tmds_band(1999u), 4u);
	EXPECT_EQ(tmds_band(2000u), 5u); /* analog-CDR path from 200.0 MHz */
	EXPECT_EQ(tmds_band(2249u), 5u);
	EXPECT_EQ(tmds_band(2250u), 6u);
	EXPECT_EQ(tmds_band(3400u), 6u); /* 340.0 MHz, HDMI 1.4 maximum */
	EXPECT_EQ(tmds_band(3453u), 6u); /* + window tolerance 3400 / 64 */
	EXPECT_EQ(tmds_band(3454u), TMDS_BAND_NONE);
	EXPECT_EQ(tmds_band(0xFFFFu), TMDS_BAND_NONE); /* garbage count: out of range (review L1) */
}

static void test_window(void)
{
	/* bench N30: window 3597..3711 around 3654 */
	EXPECT_EQ(tmds_window_lo(3654u), 3597u);
	EXPECT_EQ(tmds_window_hi(3654u), 3711u);
	EXPECT_EQ(tmds_window_hi(0xFFFFu), 0xFFFFu); /* saturates (review L1) */
	EXPECT_EQ(tmds_window_hi(64512u), 65520u);
	EXPECT_EQ(tmds_window_lo(0u), 0u);
	EXPECT_EQ(tmds_window_hi(0x7FFFu), 0x7FFFu + 0x1FFu);
	/* lane check against the clock lane's 281 (bench N30): 281 / 64 = 4 */
	EXPECT_EQ(tmds_lane_ok(281u, 281u), true);
	EXPECT_EQ(tmds_lane_ok(285u, 281u), true);
	EXPECT_EQ(tmds_lane_ok(277u, 281u), true);
	EXPECT_EQ(tmds_lane_ok(286u, 281u), false);
	EXPECT_EQ(tmds_lane_ok(276u, 281u), false);
	EXPECT_EQ(tmds_lane_ok(0u, 0u), true);
	EXPECT_EQ(tmds_lane_ok(1u, 0u), false);
}

static void test_timing(void)
{
	struct video_timing a, b;
	struct video_window w = { 0u, 2047u, 0u, 1535u };

	memset(&a, 0, sizeof(a));
	a.h_total = 2128u;
	a.v_total = 1545u;
	a.h_active = 2048u;
	a.v_active = 1536u;
	a.h_period = 100u;
	b = a;
	b.h_period = 101u; /* periods may move by one count */
	EXPECT_EQ(video_timing_same(&a, &b), true);
	b.v_total = 1546u; /* one line off: another plan, near only for the glitch decision */
	EXPECT_EQ(video_timing_same(&a, &b), false);
	EXPECT_EQ(video_timing_same_rate(&a, &b), false);
	EXPECT_EQ(video_timing_near_rate(&a, &b), true);
	b.v_total = 1547u;
	EXPECT_EQ(video_timing_near_rate(&a, &b), false);
	b = a;
	b.polarity = VIDEO_VSYNC_POSITIVE;
	EXPECT_EQ(video_timing_same(&a, &b), false);

	EXPECT_EQ(video_window_fits(&w, &a), true);
	w.h_end = 2049u; /* width 2050: slack 2 */
	EXPECT_EQ(video_window_fits(&w, &a), true);
	w.h_end = 2050u;
	EXPECT_EQ(video_window_fits(&w, &a), false);
	w.h_end = 2047u;
	w.v_end = 1545u; /* outside the total */
	EXPECT_EQ(video_window_fits(&w, &a), false);
	w.v_start = 10u;
	w.v_end = 5u;
	EXPECT_EQ(video_window_fits(&w, &a), false);
}

/*
 * negative syncs of 2048x1536@30: the measure gives the long phase,
 * H in counts; the window in capture coordinates fits, the one built from the long phases not
 */
static void test_sync_width(void)
{
	struct video_timing t;
	struct video_window w = { 71u, 2118u, 6u, 1541u };

	memset(&t, 0, sizeof(t));
	t.h_total = 2128u;
	t.v_total = 1545u;
	t.h_active = 2048u;
	t.v_active = 1536u;
	t.h_period = 1892u;
	EXPECT_EQ(video_sync_pulse(1863u, t.h_period), 29u); /* negative H: long phase, counts */
	EXPECT_EQ(video_sync_pulse(1540u, t.v_total), 5u);   /* negative V: long phase, lines */
	EXPECT_EQ(video_sync_pulse(29u, t.h_period), 29u);   /* positive: the pulse itself */
	EXPECT_EQ(video_sync_pulse(5u, t.v_total), 5u);
	t.h_sync = 32u; /* 29 counts * 2128 / 1892 */
	t.v_sync = 5u;
	EXPECT_EQ(video_window_fits(&w, &t), true);
	w.h_start = 31u + 1863u; /* run 4: long phase added */
	w.h_end = 2078u + 1863u;
	EXPECT_EQ(video_window_fits(&w, &t), false);
}

/* design:measure counting pops; N30 / N60 numbers (2128 x 1545) */
static void test_counting(void)
{
	struct video_timing t = { .h_total = 2128u,
				  .v_total = 1545u,
				  .h_active = 2048u,
				  .v_active = 1536u,
				  .h_sync = 32u,
				  .v_sync = 5u,
				  .h_period = 1892u,
				  .v_period = 1545u,
				  .pixel_khz = 0u,
				  .polarity = 0u };

	EXPECT_EQ(video_timing_counting(&t, 3654u, 6u), true);  /* N30 */
	EXPECT_EQ(video_timing_counting(&t, 7309u, 6u), false); /* N30 pop on N60 clock */
	t.h_period = 946u;
	EXPECT_EQ(video_timing_counting(&t, 7309u, 6u), true); /* N60 */
	t.h_period = 900u;                                     /* 5 % off */
	EXPECT_EQ(video_timing_counting(&t, 7309u, 6u), false);
	t.h_period = 0u;
	EXPECT_EQ(video_timing_counting(&t, 7309u, 6u), false);
	t.h_period = 946u;
	t.v_period = 4u; /* V every few lines (F 5-6 b) */
	EXPECT_EQ(video_timing_counting(&t, 7309u, 6u), false);
}

/* the rule of design:measure in 64 bits: both ends of the tolerance, clocks below and above DIV2 */
static bool ref_counting(const struct video_timing *t, uint16_t count, uint8_t tol_shift)
{
	uint64_t clock = (uint64_t)tmds_rate_100khz(count) * 100u;
	uint64_t meas = CHIP_MEAS_CLK_KHZ;
	uint64_t line;
	uint64_t tol = clock >> tol_shift;

	if (tmds_rate_100khz(count) >= CHIP_MEAS_DIV2_100KHZ)
		meas >>= 1;
	line = t->h_total * meas / t->h_period;
	return line + tol >= clock && line <= clock + tol;
}

static void test_counting_edges(void)
{
	struct video_timing t = { .h_total = 0u,
				  .v_total = 1545u,
				  .h_active = 1u,
				  .v_active = 1536u,
				  .h_sync = 32u,
				  .v_sync = 5u,
				  .h_period = 0u,
				  .v_period = 1545u,
				  .pixel_khz = 0u,
				  .polarity = 0u };
	unsigned int yes = 0u;
	unsigned int no = 0u;
	unsigned int bad = 0u;
	unsigned int count;

	for (count = 1500u; count < 45000u; count += 611u) {
		for (t.h_total = 700u; t.h_total < 8192u; t.h_total += 97u) {
			uint32_t clock = tmds_rate_100khz((uint16_t)count) * 100u;
			uint32_t meas = CHIP_MEAS_CLK_KHZ;
			uint32_t mid;
			uint32_t p;

			if (clock >= CHIP_MEAS_DIV2_100KHZ * 100u)
				meas >>= 1;
			mid = t.h_total * meas / clock; /* the period the clock asks for */
			for (p = mid - mid / 32u; p <= mid + mid / 32u + 2u; p++) {
				bool ref;

				t.h_period = (uint16_t)p;
				ref = ref_counting(&t, (uint16_t)count, 6u);
				if (video_timing_counting(&t, (uint16_t)count, 6u) != ref)
					bad++;
				if (ref)
					yes++;
				else
					no++;
			}
		}
	}
	EXPECT(bad == 0u, "%u of %u timings judged unlike the rule", bad, yes + no);
	EXPECT(yes > 1000u && no > 1000u, "both sides met: %u count, %u do not", yes, no);
}

static void test_pop_vote(void)
{
	struct video_timing held = { .h_total = 2128u,
				     .v_total = 1545u,
				     .h_active = 2048u,
				     .v_active = 1536u,
				     .h_sync = 32u,
				     .v_sync = 5u,
				     .h_period = 1892u,
				     .v_period = 1545u,
				     .pixel_khz = 0u,
				     .polarity = 0u };
	struct video_timing pop = held;
	struct pop_vote v = { { 0u }, 0u };
	uint8_t r;

	pop.h_period = 1893u; /* one count of jitter */
	EXPECT_EQ(video_timing_same_rate(&pop, &held), true);
	r = video_pop_vote(&v, &pop, &held, true, 3u, 5u);
	EXPECT_EQ(r, POP_SAME);
	r = video_pop_vote(&v, &pop, &held, false, 3u, 5u);
	EXPECT_EQ(r, POP_BAD);
	pop.v_total = 1544u; /* jittered pops stay on the held mode */
	r = video_pop_vote(&v, &pop, &held, true, 3u, 5u);
	EXPECT_EQ(r, POP_STEP);
	pop.v_total = 1546u;
	r = video_pop_vote(&v, &pop, &held, true, 3u, 5u);
	EXPECT_EQ(r, POP_STEP);
	pop.v_total = held.v_total;
	pop.h_period = 946u; /* N30 -> N60: same totals, other rate */
	EXPECT_EQ(video_timing_same_rate(&pop, &held), false);
	r = video_pop_vote(&v, &pop, &held, true, 3u, 5u);
	EXPECT_EQ(r, POP_WAIT);
	r = video_pop_vote(&v, &pop, &held, true, 3u, 5u);
	EXPECT_EQ(r, POP_WAIT);
	r = video_pop_vote(&v, &pop, &held, true, 3u, 5u);
	EXPECT_EQ(r, POP_CHANGE);
	v.agree = 0u;
	r = video_pop_vote(&v, &pop, &held, true, 3u, 5u);
	EXPECT_EQ(r, POP_WAIT);
	pop.h_total = 2200u; /* a third timing restarts the vote */
	r = video_pop_vote(&v, &pop, &held, true, 3u, 5u);
	EXPECT_EQ(r, POP_WAIT);
	EXPECT_EQ(v.agree, 1u);
	r = video_pop_vote(&v, &pop, &held, false, 3u, 5u); /* a garbled pop breaks it */
	EXPECT_EQ(r, POP_BAD);
	EXPECT_EQ(v.agree, 0u);
}

/* the held mode with another V total one line off, that stays */
static void test_vote_step(void)
{
	struct video_timing held = {
		.h_total = 2128u, .v_total = 1545u, .h_period = 946u, .v_period = 1545u
	};
	struct video_timing pop = held;
	struct pop_vote v = { { 0u }, 0u };
	unsigned int i;
	uint8_t r;

	for (i = 0u; i < 40u; i++) { /* jitter to both sides never adds up */
		pop.v_total = (i & 1u) ? 1544u : 1546u;
		r = video_pop_vote(&v, &pop, &held, true, 3u, 5u);
		EXPECT_EQ(r, POP_STEP);
		EXPECT_EQ(v.agree, 1u);
	}
	pop.v_total = 1544u;
	v.agree = 0u;
	for (i = 1u; i < 5u; i++) {
		r = video_pop_vote(&v, &pop, &held, true, 3u, 5u);
		EXPECT_EQ(r, POP_STEP);
		EXPECT_EQ(v.agree, i);
		pop.h_period = 945u + (i & 1u); /* a count of jitter in the line period */
	}
	r = video_pop_vote(&v, &pop, &held, true, 3u, 5u);
	EXPECT_EQ(r, POP_CHANGE);
	pop.v_total = 1545u;
	r = video_pop_vote(&v, &pop, &held, true, 3u, 5u);
	EXPECT_EQ(r, POP_SAME);
	EXPECT_EQ(v.agree, 0u);
}

/* procedure F band choice (seq/rx_phy_lock.tsv 108h): 209.25 MHz = detector count 7753 */
static void test_vco_band(void)
{
	const uint16_t tmds = 7753u;
	const uint8_t max = 0x7Fu;
	static const uint8_t bands[] = { 0u, 1u, 2u, 3u, 0x7Fu };
	unsigned int k;
	unsigned int b;
	unsigned int c0;
	unsigned int c1;

	EXPECT_EQ(tmds_vco_next(0x32u, 7300u, tmds, max), 0x33u); /* VCO slow: one up (reference) */
	EXPECT_EQ(tmds_vco_next(0x32u, TMDS_VCO_NO_COUNT, tmds, max), 0x33u); /* no count: up */
	EXPECT_EQ(tmds_vco_next(0x33u, 8300u, tmds, max), 0x32u); /* VCO fast: one down */
	EXPECT_EQ(tmds_vco_next(0x33u, tmds, tmds, max), 0x33u);  /* equal: stay */
	EXPECT_EQ(tmds_vco_next(max, 7000u, tmds, max), max);     /* top band: stay */
	EXPECT_EQ(tmds_vco_next(0u, 9000u, tmds, max), 0u);       /* band 0: stay */

	EXPECT_EQ(tmds_vco_pick(0x33u, tmds, 0x33u, 0u, tmds), 0x33u); /* nothing to choose */
	EXPECT_EQ(tmds_vco_pick(0x32u, TMDS_VCO_NO_COUNT, 0x33u, 0u, tmds), 0x33u); /* reference */
	EXPECT_EQ(tmds_vco_pick(0x32u, 7300u, 0x33u, TMDS_VCO_NO_COUNT, tmds), 0x33u);
	EXPECT_EQ(tmds_vco_pick(0x33u, 8300u, 0x32u, TMDS_VCO_NO_COUNT, tmds), 0x33u);
	EXPECT_EQ(tmds_vco_pick(0x32u, 7300u, 0x33u, 8300u, tmds), 0x32u); /* 453 below beats 547 */
	EXPECT_EQ(tmds_vco_pick(0x32u, 7300u, 0x33u, 8100u, tmds), 0x33u); /* 347 above beats 453 */
	EXPECT_EQ(tmds_vco_pick(0x32u, 7653u, 0x33u, 7853u, tmds), 0x33u); /* tie, up: reference */
	EXPECT_EQ(tmds_vco_pick(0x33u, 7853u, 0x32u, 7653u, tmds), 0x33u); /* tie, down: stay */

	/*
	 * any two counts on the bands 0, 1-3 and the top band: the chosen band is @band or its
	 * neighbour, and when there is a neighbour its count is the closer one of the two
	 */
	for (k = 0u; k < sizeof(bands); k++) {
		b = bands[k];
		for (c0 = 7000u; c0 < 8600u; c0 += 37u) {
			uint8_t n = tmds_vco_next((uint8_t)b, (uint16_t)c0, tmds, max);

			for (c1 = 7000u; c1 < 8600u; c1 += 41u) {
				uint8_t p = tmds_vco_pick((uint8_t)b, (uint16_t)c0, n, (uint16_t)c1,
							  tmds);
				unsigned int d0 = c0 > tmds ? c0 - tmds : tmds - c0;
				unsigned int d1 = c1 > tmds ? c1 - tmds : tmds - c1;
				unsigned int dp = p == b ? d0 : d1;
				bool bad = p != b && p != n;

				if (n != b && dp > (d0 < d1 ? d0 : d1))
					bad = true;
				if (n == b && p != b)
					bad = true;
				if (bad) {
					EXPECT(false, "band %u counts %u / %u: picked %u (next %u)",
					       b, c0, c1, p, n);
					return;
				}
			}
		}
	}
}

int main(void)
{
	test_rate();
	test_band();
	test_vco_band();
	test_window();
	test_timing();
	test_sync_width();
	test_counting();
	test_counting_edges();
	test_pop_vote();
	test_vote_step();
	return expect_summary("test_tmds_rate");
}
