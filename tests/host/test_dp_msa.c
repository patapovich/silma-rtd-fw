// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/dp_msa: the DP input's main stream attribute check (VESA DisplayPort 1.2
 * sections 2.2.4 / 2.2.5). Cases: 1920x1080 at 60 Hz on HBR2 x 4 with N = 0x8000 (the record and
 * the pixel clock), the pixel clock against a 64-bit reference for every rate code over a sweep of
 * M / N, the bits per pixel of every depth and format code, each failed check with the record left
 * as it was, and the link capacity edge of each rate and lane count.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "tests/host/expect.h"
#include "lib/dp_msa.h"
#include "lib/dpcd.h"

#define KHZ_PER_BW 27000u /* link symbol clock per rate code unit, DP 1.2 */
#define N_ASYNC    0x8000u
#define MN_MAX     0xFFFFFFu
#define FILL       0xA5u

/* 1920x1080 at 60 Hz, 148.5 MHz (CEA-861 VIC 16): porches 88 / 4 and 148 / 36, sync 44 / 5 */
static void mode_1080p(struct dp_msa *m)
{
	memset(m, 0, sizeof(*m));
	m->h_total = 2200u;
	m->h_start = 44u + 148u;
	m->h_active = 1920u;
	m->h_sync = 44u;
	m->v_total = 1125u;
	m->v_start = 5u + 36u;
	m->v_active = 1080u;
	m->v_sync = 5u;
	m->nvid = N_ASYNC;
	m->mvid = 9011u; /* round(148.5 / 540 x 0x8000) */
	m->polarity = VIDEO_HSYNC_POSITIVE | VIDEO_VSYNC_POSITIVE;
	m->misc0 = 0x20u; /* 8 bits per colour, RGB */
	m->misc1 = 0u;
}

/* the M of a pixel clock on a rate, rounded as a source would */
static uint32_t mvid_of(uint32_t khz, uint8_t bw, uint32_t nvid)
{
	uint64_t ls = (uint64_t)bw * KHZ_PER_BW;

	return (uint32_t)(((uint64_t)khz * nvid + ls / 2u) / ls);
}

static void good_1080p(void)
{
	struct dp_msa m;
	struct video_timing t;

	mode_1080p(&m);
	memset(&t, FILL, sizeof(t));
	EXPECT(dp_msa_check(&m, DPCD_LINK_BW_5_4, 4u, &t) == DP_MSA_OK, "1080p60 HBR2 x4 ok");
	EXPECT(t.h_total == 2200u && t.v_total == 1125u, "totals %u %u", t.h_total, t.v_total);
	EXPECT(t.h_active == 1920u && t.v_active == 1080u, "active %u %u", t.h_active, t.v_active);
	EXPECT(t.h_sync == 44u && t.v_sync == 5u, "sync %u %u", t.h_sync, t.v_sync);
	EXPECT(t.h_period == 0u && t.v_period == 0u, "no measure periods");
	/* 540000 x 9011 / 32768 = 148496.70 */
	EXPECT(t.pixel_khz == 148497u, "pixel clock %lu", (unsigned long)t.pixel_khz);
	EXPECT(t.polarity == (VIDEO_HSYNC_POSITIVE | VIDEO_VSYNC_POSITIVE), "polarity %u",
	       t.polarity);
	/* negative syncs pass through */
	m.polarity = 0u;
	EXPECT(dp_msa_check(&m, DPCD_LINK_BW_5_4, 4u, &t) == DP_MSA_OK && t.polarity == 0u,
	       "negative syncs");
	/* the same mode on RBR x 4 (3564 of 5184 Mbit/s) with a large N */
	m.nvid = 0x80000u;
	m.mvid = mvid_of(148500u, DPCD_LINK_BW_1_62, m.nvid);
	EXPECT(dp_msa_check(&m, DPCD_LINK_BW_1_62, 4u, &t) == DP_MSA_OK, "1080p60 RBR x4 ok");
	EXPECT(t.pixel_khz >= 148499u && t.pixel_khz <= 148501u, "RBR pixel clock %lu",
	       (unsigned long)t.pixel_khz);
}

static uint32_t ref_khz(uint8_t bw, uint32_t m, uint32_t n)
{
	uint64_t p = (uint64_t)bw * KHZ_PER_BW * m;

	return (uint32_t)((2u * p + n) / (2u * (uint64_t)n));
}

static void pixel_clock_sweep(void)
{
	static const uint8_t bws[] = { DPCD_LINK_BW_1_62, DPCD_LINK_BW_2_7, DPCD_LINK_BW_5_4 };
	uint32_t seed = 12345u;
	unsigned int i;
	unsigned int k;
	unsigned int bad = 0u;

	for (k = 0u; k < sizeof(bws); k++) {
		for (i = 0u; i < 20000u; i++) {
			uint32_t n;
			uint32_t m;

			seed = seed * 1103515245u + 12345u;
			n = (seed >> 4) & MN_MAX;
			if (n == 0u)
				n = 1u;
			seed = seed * 1103515245u + 12345u;
			/* M up to 31 x N and below 2^24 */
			m = (uint32_t)(((uint64_t)((seed >> 3) & 0xFFFFFu) * 31u * n) >> 20);
			if (m > MN_MAX)
				m = MN_MAX;
			if (dp_msa_pixel_khz(bws[k], m, n) != ref_khz(bws[k], m, n))
				bad++;
		}
		/* the edges: N = 1 with M = 31, M = N = 2^24 - 1 */
		EXPECT(dp_msa_pixel_khz(bws[k], 31u, 1u) == 31u * bws[k] * KHZ_PER_BW, "M 31 N 1");
		EXPECT(dp_msa_pixel_khz(bws[k], MN_MAX, MN_MAX) == bws[k] * KHZ_PER_BW, "M = N");
		/* M / N >= 32 fits no link: 0 */
		EXPECT(dp_msa_pixel_khz(bws[k], 32u, 1u) == 0u, "M / N 32");
		EXPECT(dp_msa_pixel_khz(bws[k], 1u, 0u) == 0u, "N 0");
	}
	EXPECT(bad == 0u, "%u of 60000 pixel clocks differ from the 64-bit reference", bad);
}

static void bpp_codes(void)
{
	static const uint8_t bits[] = { 6u, 8u, 10u, 12u, 16u };
	uint8_t d;

	for (d = 0u; d < 8u; d++) {
		uint8_t m0 = (uint8_t)(d << 5);
		uint8_t want = d < 5u ? bits[d] : 0u;

		EXPECT(dp_msa_bpp(m0, 0u) == want * 3u, "depth %u RGB", d);
		EXPECT(dp_msa_bpp((uint8_t)(m0 | 0x02u), 0u) == want * 2u, "depth %u 4:2:2", d);
		EXPECT(dp_msa_bpp((uint8_t)(m0 | 0x04u), 0u) == want * 3u, "depth %u 4:4:4", d);
		EXPECT(dp_msa_bpp((uint8_t)(m0 | 0x06u), 0u) == 0u, "depth %u format 3", d);
		EXPECT(dp_msa_bpp((uint8_t)(m0 | 0x06u), 0x80u) == want, "depth %u one component",
		       d);
		/* the sync clock bit and the range bits do not change the size */
		EXPECT(dp_msa_bpp((uint8_t)(m0 | 0x09u), 0u) == want * 3u, "depth %u bits 3 / 0",
		       d);
	}
}

/* a failed check returns its code and leaves the record as it was */
static void expect_fail(const struct dp_msa *m, uint8_t bw, uint8_t lanes, uint8_t want,
			const char *what)
{
	struct video_timing t;
	struct video_timing before;
	uint8_t r;

	memset(&t, FILL, sizeof(t));
	before = t;
	r = dp_msa_check(m, bw, lanes, &t);
	EXPECT(r == want, "%s: result %u, want %u", what, r, want);
	EXPECT(memcmp(&t, &before, sizeof(t)) == 0, "%s: record changed", what);
}

/* the link too slow: refused, and the record holds the frame with its pixel clock @khz */
static void expect_slow(const struct dp_msa *m, uint8_t bw, uint8_t lanes, uint32_t khz,
			const char *what)
{
	struct video_timing t;

	memset(&t, FILL, sizeof(t));
	EXPECT(dp_msa_check(m, bw, lanes, &t) == DP_MSA_BW, "%s: refused", what);
	EXPECT(t.h_total == m->h_total && t.v_total == m->v_total && t.h_active == m->h_active &&
		       t.v_active == m->v_active && t.polarity == m->polarity,
	       "%s: the record has the frame", what);
	/* M is a whole number: up to 3 kHz below the clock it was made from */
	EXPECT(t.pixel_khz <= khz && t.pixel_khz + 3u >= khz, "%s: %lu kHz, want %lu", what,
	       (unsigned long)t.pixel_khz, (unsigned long)khz);
}

static void refusals(void)
{
	struct dp_msa m;

	mode_1080p(&m);
	expect_fail(&m, 0x0Bu, 4u, DP_MSA_LINK, "rate code 0x0B");
	expect_fail(&m, DPCD_LINK_BW_5_4, 3u, DP_MSA_LINK, "3 lanes");
	expect_fail(&m, DPCD_LINK_BW_5_4, 0u, DP_MSA_LINK, "0 lanes");
	mode_1080p(&m);
	m.h_total = 0u;
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_ZERO, "h total 0");
	mode_1080p(&m);
	m.v_sync = 0u;
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_ZERO, "v sync 0");
	mode_1080p(&m);
	m.nvid = 0x1000000u; /* only bits 23:0 count: N = 0 */
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_ZERO, "N 0");
	mode_1080p(&m);
	m.h_start = 2200u - 1920u + 1u;
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_H, "h start + active > total");
	mode_1080p(&m);
	m.h_sync = m.h_start + 1u;
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_H, "h sync > start");
	mode_1080p(&m);
	m.v_active = 1125u;
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_V, "v active = total");
	mode_1080p(&m);
	m.v_sync = 42u;
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_V, "v sync > start");
	mode_1080p(&m);
	m.misc0 = 0xA0u;
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_FMT, "depth code 5");
	mode_1080p(&m);
	m.misc0 = 0x26u;
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_FMT, "format code 3");
	mode_1080p(&m);
	m.mvid = 32u * N_ASYNC;
	expect_slow(&m, DPCD_LINK_BW_5_4, 4u, 0u, "M / N 32");
	/* 1080p60 RGB 8 bits = 3564 Mbit/s: not on RBR x 1 (1296) nor HBR x 1 (2160) */
	mode_1080p(&m);
	m.mvid = mvid_of(148500u, DPCD_LINK_BW_1_62, N_ASYNC);
	expect_slow(&m, DPCD_LINK_BW_1_62, 1u, 148500u, "1080p60 RBR x1");
	m.mvid = mvid_of(148500u, DPCD_LINK_BW_2_7, N_ASYNC);
	expect_slow(&m, DPCD_LINK_BW_2_7, 1u, 148500u, "1080p60 HBR x1");
}

/* other zero fields, axis equality, rate and lane codes, wide formats, M / N bits */
static void edges(void)
{
	struct dp_msa m;
	struct dp_msa before;
	struct video_timing t;

	mode_1080p(&m);
	m.h_active = 0u;
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_ZERO, "h active 0");
	mode_1080p(&m);
	m.h_sync = 0u;
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_ZERO, "h sync 0");
	mode_1080p(&m);
	m.v_total = 0u;
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_ZERO, "v total 0");
	mode_1080p(&m);
	m.v_active = 0u;
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_ZERO, "v active 0");
	mode_1080p(&m);
	m.mvid = 0x1000000u; /* only bits 23:0 count: M = 0 */
	expect_fail(&m, DPCD_LINK_BW_5_4, 4u, DP_MSA_ZERO, "M 0");
	/* start + active = total and sync = start pass on both axes */
	mode_1080p(&m);
	m.h_start = 2200u - 1920u;
	m.h_sync = m.h_start;
	m.v_start = 1125u - 1080u;
	m.v_sync = m.v_start;
	EXPECT(dp_msa_check(&m, DPCD_LINK_BW_5_4, 4u, &t) == DP_MSA_OK,
	       "start + active = total, sync = start");
	/* a refusal leaves the caller's attributes as they were */
	mode_1080p(&m);
	m.h_total = 0u;
	before = m;
	(void)dp_msa_check(&m, DPCD_LINK_BW_5_4, 4u, &t);
	EXPECT(memcmp(&m, &before, sizeof(m)) == 0, "attributes changed by a refusal");
	mode_1080p(&m);
	expect_fail(&m, 0u, 4u, DP_MSA_LINK, "rate code 0");
	/* 1080p60 RGB 8 bits (3564 Mbit/s) fits HBR x 2 (4320); 4:2:2 at 16 bits (4752) does not */
	m.mvid = mvid_of(148500u, DPCD_LINK_BW_2_7, N_ASYNC);
	EXPECT(dp_msa_check(&m, DPCD_LINK_BW_2_7, 2u, &t) == DP_MSA_OK, "1080p60 HBR x2");
	m.misc0 = 0x82u;
	expect_slow(&m, DPCD_LINK_BW_2_7, 2u, 148500u, "1080p60 4:2:2 16 bits HBR x2");
	/* 640x480 at 25.175 MHz on one and two RBR lanes */
	mode_1080p(&m);
	m.mvid = mvid_of(25175u, DPCD_LINK_BW_1_62, N_ASYNC);
	EXPECT(dp_msa_check(&m, DPCD_LINK_BW_1_62, 1u, &t) == DP_MSA_OK, "25 MHz RBR x1");
	EXPECT(dp_msa_check(&m, DPCD_LINK_BW_1_62, 2u, &t) == DP_MSA_OK, "25 MHz RBR x2");
	/* bits above 23 of M and N do not count */
	EXPECT(dp_msa_pixel_khz(DPCD_LINK_BW_5_4, 0x1000000u | 9011u, 0x3000000u | N_ASYNC) ==
		       dp_msa_pixel_khz(DPCD_LINK_BW_5_4, 9011u, N_ASYNC),
	       "M / N bits 31:24 ignored");
}

/* the capacity edge: the largest pixel clock of each rate and lane count passes, 1 kHz more fails
 */
static void capacity_edge(void)
{
	static const uint8_t bws[] = { DPCD_LINK_BW_1_62, DPCD_LINK_BW_2_7, DPCD_LINK_BW_5_4 };
	static const uint8_t lane_counts[] = { 1u, 2u, 4u };
	struct dp_msa m;
	struct video_timing t;
	unsigned int k;
	unsigned int l;

	for (k = 0u; k < sizeof(bws); k++) {
		for (l = 0u; l < sizeof(lane_counts); l++) {
			/* 24 bits per pixel: lanes x symbol clock x 8 / 24 */
			uint32_t cap = lane_counts[l] * bws[k] * KHZ_PER_BW * 8u / 24u;

			mode_1080p(&m);
			/* N = symbol clock in kHz: M is the pixel clock in kHz, exact */
			m.nvid = bws[k] * KHZ_PER_BW;
			m.mvid = cap;
			EXPECT(dp_msa_check(&m, bws[k], lane_counts[l], &t) == DP_MSA_OK &&
				       t.pixel_khz == cap,
			       "rate %02x x%u at %lu kHz", bws[k], lane_counts[l],
			       (unsigned long)cap);
			m.mvid = cap + 1u;
			expect_slow(&m, bws[k], lane_counts[l], cap + 1u,
				    "1 kHz over the capacity");
		}
	}
}

/* depth and component codes of the input facts */
static void comp_depth_codes(void)
{
	static const uint8_t depth_of[8] = { 6u, 8u, 10u, 12u, 16u, 0u, 0u, 0u };
	uint8_t d;

	for (d = 0u; d < 8u; d++) {
		uint8_t m0 = (uint8_t)(d << 5);

		EXPECT(dp_msa_depth(m0) == depth_of[d], "depth code %u", d);
		EXPECT(dp_msa_depth((uint8_t)(m0 | 0x1Fu)) == depth_of[d],
		       "depth code %u, low bits", d);
	}
	EXPECT(dp_msa_comp(0x20u, 0u) == DP_MSA_COMP_RGB, "RGB");
	EXPECT(dp_msa_comp(0x22u, 0u) == DP_MSA_COMP_YCC422, "4:2:2");
	EXPECT(dp_msa_comp(0x24u, 0u) == DP_MSA_COMP_YCC444, "4:4:4");
	EXPECT(dp_msa_comp(0x26u, 0u) == DP_MSA_COMP_RESERVED, "format 3");
	EXPECT(dp_msa_comp(0x26u, 0x80u) == DP_MSA_COMP_Y_ONLY, "one component, format 3");
	EXPECT(dp_msa_comp(0x20u, 0x80u) == DP_MSA_COMP_Y_ONLY, "one component, RGB code");
	EXPECT(dp_msa_comp(0x21u, 0x7Fu) == DP_MSA_COMP_RGB, "bit 0 and MISC1 6:0 ignored");
}

/* the decision before a refusal: every field a value the refusal must replace or keep */
static void dec_fill(struct mode_decision *d)
{
	memset(d, FILL, sizeof(*d));
}

/* the refusal facts the policy reports: reason, unit, value and range; the plan fields kept */
static void expect_facts(const struct mode_decision *d, uint8_t reason, uint8_t unit, uint32_t meas,
			 uint32_t hi, const char *what)
{
	struct mode_decision keep;

	dec_fill(&keep);
	EXPECT(d->reason == reason, "%s: reason %u, want %u", what, d->reason, reason);
	EXPECT(d->unit == unit, "%s: unit %u, want %u", what, d->unit, unit);
	EXPECT(d->meas == meas, "%s: value %lu, want %lu", what, (unsigned long)d->meas,
	       (unsigned long)meas);
	EXPECT(d->lim_lo == 0u, "%s: lower limit %lu", what, (unsigned long)d->lim_lo);
	EXPECT(d->lim_hi == hi, "%s: upper limit %lu, want %lu", what, (unsigned long)d->lim_hi,
	       (unsigned long)hi);
	EXPECT(d->path == keep.path && d->win_w == keep.win_w && d->dclk_khz == keep.dclk_khz &&
		       d->dt_x256 == keep.dt_x256,
	       "%s: plan fields written", what);
}

/* dp_msa_refusal(): the policy reason and facts of every refused stream */
static void refusal_facts(void)
{
	static const uint8_t bws[3] = { DPCD_LINK_BW_1_62, DPCD_LINK_BW_2_7, DPCD_LINK_BW_5_4 };
	static const uint8_t lane_counts[3] = { 1u, 2u, 4u };
	static const uint8_t stream_whys[5] = { DP_MSA_ZERO, DP_MSA_H, DP_MSA_V, DP_MSA_FMT,
						DP_MSA_LINK };
	struct mode_decision d;
	struct video_timing t;
	struct dp_msa m;
	uint8_t k;
	uint8_t l;

	mode_1080p(&m);
	dec_fill(&d);
	EXPECT(dp_msa_refusal(DP_MSA_OK, &m, DPCD_LINK_BW_5_4, 4u, &d) == E_ARG,
	       "OK is no refusal");
	EXPECT(d.reason == FILL && d.unit == FILL, "OK: decision written");
	for (k = 0u; k < sizeof(stream_whys); k++) {
		dec_fill(&d);
		EXPECT(dp_msa_refusal(stream_whys[k], &m, DPCD_LINK_BW_5_4, 4u, &d) == E_POLICY,
		       "why %u: E_POLICY", stream_whys[k]);
		expect_facts(&d, POLICY_REASON_STREAM, POLICY_UNIT_NONE, 0u, 0u, "inconsistent");
	}
	/* 2048x1536 at 60 Hz (CVT-RB, 267.25 MHz) on RBR x1: the m4-7b emu2 BAD cell */
	mode_1080p(&m);
	m.h_total = 2208u;
	m.h_start = 32u + 80u;
	m.h_active = 2048u;
	m.v_total = 1580u;
	m.v_active = 1536u;
	m.nvid = DPCD_LINK_BW_1_62 * KHZ_PER_BW;
	m.mvid = 267250u;
	EXPECT(dp_msa_check(&m, DPCD_LINK_BW_1_62, 1u, &t) == DP_MSA_BW, "2048x1536 RBR x1 BW");
	dec_fill(&d);
	EXPECT(dp_msa_refusal(DP_MSA_BW, &m, DPCD_LINK_BW_1_62, 1u, &d) == E_POLICY, "BW E_POLICY");
	/* RBR x1 = 43200 kbit/ms of 8-bit symbols; 24 bits a pixel -> 54000 kHz */
	expect_facts(&d, POLICY_REASON_LINK_BW, POLICY_UNIT_KHZ, 267250u, 54000u, "2048x1536 RBR");
	EXPECT(d.meas > d.lim_hi, "value above the limit");
	/* each rate and lane count: 1 kHz over the edge is the value, the edge the limit */
	for (k = 0u; k < sizeof(bws); k++) {
		for (l = 0u; l < sizeof(lane_counts); l++) {
			uint32_t cap = lane_counts[l] * bws[k] * KHZ_PER_BW * 8u / 24u;

			mode_1080p(&m);
			m.nvid = bws[k] * KHZ_PER_BW;
			m.mvid = cap + 1u;
			dec_fill(&d);
			(void)dp_msa_refusal(DP_MSA_BW, &m, bws[k], lane_counts[l], &d);
			expect_facts(&d, POLICY_REASON_LINK_BW, POLICY_UNIT_KHZ, cap + 1u, cap,
				     "edge");
			/* 4:2:2 at 10 bits: 20 bits a pixel, the limit rounds down */
			m.misc0 = 0x42u;
			dec_fill(&d);
			(void)dp_msa_refusal(DP_MSA_BW, &m, bws[k], lane_counts[l], &d);
			expect_facts(&d, POLICY_REASON_LINK_BW, POLICY_UNIT_KHZ, cap + 1u,
				     lane_counts[l] * bws[k] * KHZ_PER_BW * 8u / 20u,
				     "edge 4:2:2 10");
		}
	}
	/* no made timing: the line, the blanking on either axis, else the clock (no value) */
	mode_1080p(&m);
	m.h_total = 4400u;
	dec_fill(&d);
	EXPECT(dp_msa_refusal(DP_MSA_MADE, &m, DPCD_LINK_BW_2_7, 4u, &d) == E_POLICY,
	       "MADE E_POLICY");
	expect_facts(&d, POLICY_REASON_HT_COUNTER, POLICY_UNIT_PX, 4400u, 4095u, "4400 a line");
	m.h_total = 1936u;
	dec_fill(&d);
	(void)dp_msa_refusal(DP_MSA_MADE, &m, DPCD_LINK_BW_2_7, 4u, &d);
	expect_facts(&d, POLICY_REASON_NO_BLANK, POLICY_UNIT_PX, 1920u, 1919u, "16 pixels");
	m.h_total = 2200u;
	m.v_total = 1083u;
	dec_fill(&d);
	(void)dp_msa_refusal(DP_MSA_MADE, &m, DPCD_LINK_BW_2_7, 4u, &d);
	expect_facts(&d, POLICY_REASON_NO_BLANK, POLICY_UNIT_LINES, 1080u, 1079u, "3 lines");
	m.v_total = 1125u;
	dec_fill(&d);
	(void)dp_msa_refusal(DP_MSA_MADE, &m, DPCD_LINK_BW_2_7, 4u, &d);
	expect_facts(&d, POLICY_REASON_STREAM, POLICY_UNIT_NONE, 0u, 0u, "clock");
	/* M / N beyond any link, or a reserved format: no value to give */
	mode_1080p(&m);
	m.mvid = 32u;
	m.nvid = 1u;
	dec_fill(&d);
	(void)dp_msa_refusal(DP_MSA_BW, &m, DPCD_LINK_BW_5_4, 4u, &d);
	expect_facts(&d, POLICY_REASON_LINK_BW, POLICY_UNIT_NONE, 0u, 0u, "M / N 32");
	mode_1080p(&m);
	m.misc0 = 0x26u;
	dec_fill(&d);
	(void)dp_msa_refusal(DP_MSA_BW, &m, DPCD_LINK_BW_5_4, 4u, &d);
	expect_facts(&d, POLICY_REASON_LINK_BW, POLICY_UNIT_NONE, 0u, 0u, "format 3");
}

int main(void)
{
	good_1080p();
	pixel_clock_sweep();
	bpp_codes();
	comp_depth_codes();
	refusals();
	edges();
	capacity_edge();
	refusal_facts();
	return expect_summary("dp_msa");
}
