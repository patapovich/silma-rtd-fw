// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/disp_plan against spec/video/disp_plan.tsv (expect_ref / expect_policy columns)
 * and the N30 sync delay of seq/disp_sync_delay.tsv (disp_plan.sync_dt_bypass).
 */
#include <stdio.h>
#include <string.h>

#include "lib/disp_plan.h"
#include "lib/mode_policy.h"
#include "ip/dpll/dpll_fit.h"
#include "chip/chip.h"
#include "tests/host/expect.h"

/* one disp_scale_plan() case; per axis: line buffer, down on / factor / init, up on / factor / init
 */
struct scale_axis_vec {
	uint16_t mid;
	uint8_t down_on;
	uint32_t down_factor;
	uint8_t down_init;
	uint8_t up_on;
	uint32_t up_factor;
	uint8_t up_init;
};

struct scale_vector {
	const char *name;
	uint16_t in_w, in_h, out_w, out_h;
	uint8_t ret;
	struct scale_axis_vec ax[SCALE_AXES];
};

#include "tests/host/scale_vectors.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define EXPECT_EQ(a, b)                                                            \
	EXPECT((unsigned long)(a) == (unsigned long)(b), "%s = %lu, want %lu", #a, \
	       (unsigned long)(a), (unsigned long)(b))

static struct video_timing n30;
static struct video_window n30_win;
static struct disp_panel_geom panel_geom;

static void setup_n30(void)
{
	memset(&n30, 0, sizeof(n30));
	n30.h_total = 2128u;
	n30.v_total = 1545u;
	n30.h_active = 2048u;
	n30.v_active = 1536u;
	n30.pixel_khz = 98633u;
	memset(&n30_win, 0, sizeof(n30_win));
	n30_win.h_start = 71u;
	n30_win.v_start = 6u;
	panel_geom.width = 2048u;
	panel_geom.height = 1536u;
	panel_geom.h_start = 48u;
	panel_geom.v_start = 6u;
}

static void test_nf(void)
{
	uint8_t p = 0xFFu;
	uint32_t code = 0u;
	uint32_t hz;

	/* disp_plan.tsv: reference plan p 1, code 0x1A97431; policy plan 0x1C67587 */
	EXPECT(disp_dpll_nf(102341007UL, &p, &code) == E_OK, "reference plan has a code");
	EXPECT_EQ(p, 1u);
	EXPECT_EQ(code, 0x1A97431UL);
	EXPECT(disp_dpll_nf(108830020UL, &p, &code) == E_OK, "policy plan has a code");
	EXPECT_EQ(code, 0x1C67587UL);
	/* dpll_plan #4 edges: 16 x DCLK <= 600 MHz -> 3 ... <= 4800 -> 0 */
	EXPECT(disp_dpll_nf(37500000UL, &p, &code) == E_OK && p == 3u, "37.5 MHz p 3");
	EXPECT(disp_dpll_nf(37500001UL, &p, &code) == E_OK && p == 2u, "37.5 MHz + 1 p 2");
	EXPECT(disp_dpll_nf(300000000UL, &p, &code) == E_OK && p == 0u, "300 MHz p 0");
	EXPECT(disp_dpll_nf(300000001UL, &p, &code) == E_PLAN_DPLL, "over 4800 MHz: no plan");
	EXPECT(disp_dpll_nf(0u, &p, &code) == E_PLAN_DPLL, "0 Hz: no plan");
	/* analog codes: panel free run p 0 and both N30 plans p 1 -> D3 7B (icp 3), D2 26 (ipi 1)
	 */
	{
		uint8_t icp = 0xFFu, ipi = 0xFFu;

		dpll_fit_codes(205344UL, 0u, &icp, &ipi);
		EXPECT(icp == 3u && ipi == 1u, "free run icp 3 ipi 1 (got %u %u)", icp, ipi);
		dpll_fit_codes(102341UL, 1u, &icp, &ipi);
		EXPECT(icp == 3u && ipi == 1u, "reference plan icp 3 ipi 1 (got %u %u)", icp, ipi);
		dpll_fit_codes(108830UL, 1u, &icp, &ipi);
		EXPECT(icp == 3u && ipi == 1u, "policy plan icp 3 ipi 1 (got %u %u)", icp, ipi);
		/* VCO 300 MHz: N 20 -> icp 2, ipi 3; VCO 600 MHz: N 41 -> icp 5, ipi 0 */
		dpll_fit_codes(150000UL, 0u, &icp, &ipi);
		EXPECT(icp == 2u && ipi == 3u, "VCO 300 MHz icp 2 ipi 3 (got %u %u)", icp, ipi);
		dpll_fit_codes(300000UL, 0u, &icp, &ipi);
		EXPECT(icp == 5u && ipi == 0u, "VCO 600 MHz icp 5 ipi 0 (got %u %u)", icp, ipi);
	}
	/* every clock: N.F against the double formula */
	for (hz = 20000000UL; hz < 300000000UL; hz += 7777777UL) {
		double vco, want;

		EXPECT(disp_dpll_nf(hz, &p, &code) == E_OK, "clock %lu has a code",
		       (unsigned long)hz);
		vco = (double)hz * (double)(2u << p);
		EXPECT((vco <= 600e6 && vco * 2.0 > 600e6) || p == 3u, "largest p at %lu",
		       (unsigned long)hz);
		want = vco * 1048576.0 / 14318000.0 - 2097152.0;
		EXPECT((double)code - want < 0.51 && want - (double)code < 0.51, "code at %lu",
		       (unsigned long)hz);
	}
}

static void test_plan(void)
{
	struct disp_plan plan;
	uint32_t delay;

	setup_n30();
	EXPECT(disp_plan_1to1(&n30, &n30_win, &panel_geom, 2208u, &plan) == E_OK,
	       "N30 reference plan");
	EXPECT_EQ(plan.dclk_hz, 102341007UL);
	EXPECT_EQ(plan.dv_total, 1545u);
	/* no V shift before disp_sync_delay(): the arena keeps nothing */
	EXPECT_EQ(plan.dv_shift, 0u);
	EXPECT_EQ(plan.fr_dv_setup, 1546u);
	EXPECT_EQ(plan.wd_dv_total, 1610u);
	EXPECT_EQ(plan.fr_dv_active, 1611u);
	EXPECT_EQ(plan.cap_h_start, 10u);
	EXPECT_EQ(plan.cap_h_delay, 61u);
	EXPECT_EQ(plan.dpll_p, 1u);
	EXPECT_EQ(plan.dpll_code, 0x1A97431UL);
	EXPECT(disp_fsync_ok(&plan, &n30), "reference plan frame sync");
	EXPECT_EQ(disp_sync_delay(&plan, &n30, &panel_geom), 5249u);
	EXPECT_EQ(plan.cap_v_start, 6u);

	EXPECT(disp_plan_1to1(&n30, &n30_win, &panel_geom, 2348u, &plan) == E_OK,
	       "N30 policy plan");
	EXPECT_EQ(plan.dclk_hz, 108830020UL);
	EXPECT_EQ(plan.dpll_code, 0x1C67587UL);
	/* reference steady state 2 lines + 994 at DH 2208, display start 3 clocks earlier at 2348
	 */
	EXPECT_EQ(disp_sync_delay(&plan, &n30, &panel_geom), 5252u);
	EXPECT(disp_fsync_ok(&plan, &n30), "policy plan frame sync");
	plan.dclk_hz += plan.dclk_hz / 1000u;
	EXPECT(!disp_fsync_ok(&plan, &n30), "1000 ppm off is more than one line");
	plan.dclk_hz = 108830020UL + 108830020UL / 2000u;
	EXPECT(disp_fsync_ok(&plan, &n30), "500 ppm off is within one line");

	/* capture: an active start past 983 moves the capture start (disp_capture #3) */
	n30_win.h_start = 1000u;
	EXPECT(disp_plan_1to1(&n30, &n30_win, &panel_geom, 2208u, &plan) == E_OK,
	       "late active start");
	EXPECT_EQ(plan.cap_h_start, 27u);
	EXPECT_EQ(plan.cap_h_delay, 973u);
	/* sync delay: a capture V start too early moves down by whole lines (disp_sync_delay #5 a)
	 */
	n30_win.h_start = 71u;
	n30_win.v_start = 3u;
	EXPECT(disp_plan_1to1(&n30, &n30_win, &panel_geom, 2208u, &plan) == E_OK, "early V start");
	delay = disp_sync_delay(&plan, &n30, &panel_geom);
	EXPECT_EQ(delay, 993u);          /* disp_plan.tsv ref_sync_delay 994 less the rounding */
	EXPECT_EQ(plan.cap_v_start, 4u); /* the picture's first line, not past it */
	EXPECT_EQ(plan.dv_shift, 0u);

	/*
	 * R43 800x600 (IH 1144) scaled to 2048x1536 at DH 2160, Dt 3 lines, panel V sync 2: the
	 * display start in input clocks scales by IVh / DVh = 600 / 1536 (disp_sync_delay #4): DVst
	 * = (2160 x 6 + 48) x 600 / 1536 = 5081, x 1144 / 2160 = 2691; IVst = 1144 x 25 + 10 + 3432
	 * = 32042; (b) n = (29351 + 893) / 1144 + 1 = 27 >= 25: m = 3 x 1536 / 600 + 1 = 8 lines,
	 * delay 29351 - 3575 = 25776 (shifts its layout too). The window start stays
	 * Dt after the capture start.
	 */
	setup_n30();
	n30.h_total = 1144u;
	panel_geom.v_sync = 2u;
	plan.dh_total = 2160u;
	plan.height = 600u;
	plan.win_h = 1536u;
	plan.cap_v_start = 25u;
	plan.cap_h_start = 10u;
	plan.disp_v_start = 6u;
	plan.disp_h_start = 48u;
	plan.dt = 3000u;
	EXPECT_EQ(disp_sync_delay(&plan, &n30, &panel_geom), 25776u);
	EXPECT_EQ(plan.dv_shift, 8u);
	EXPECT_EQ(plan.cap_v_start, 25u);

	/*
	 * Scale-down (M1b close review L2, QUAL test gap 5): 2160 captured lines (IH 2200) into the
	 * 1536-line window at DH 2160, capture V start 4, Dt 3 lines. IVst = 2200 x 4 + 10 + 6600 =
	 * 15410; DVst = (2160 x 6 + 48) x 2160 / 1536 = 18292, x 2200 / 2160 = 18630; the lead of
	 * CHIP_SYNC_MIN_LINES 2 is 7620 clocks short = 3 whole lines, so 2 lines down, capture V
	 * start 6, delay 19810 - 18630 = 1180. Panel V sync 2: n = (6187 + 1180)
	 * / 2200 + 1 = 4 < 6, no V shift, delay 1180.
	 */
	setup_n30();
	n30.h_total = 2200u;
	panel_geom.v_sync = 2u;
	plan.dh_total = 2160u;
	plan.height = 2160u;
	plan.win_h = 1536u;
	plan.cap_v_start = 4u;
	plan.cap_h_start = 10u;
	plan.disp_v_start = 6u;
	plan.disp_h_start = 48u;
	plan.dt = 3000u;
	delay = disp_sync_delay(&plan, &n30, &panel_geom);
	EXPECT_EQ(delay, 1180u);
	EXPECT_EQ(plan.dv_shift, 0u);
	EXPECT_EQ(plan.cap_v_start, 6u);
	/*
	 * The same layout with panel V sync 5: n = (15468 + 1180) / 2200 + 1 = 8 >= 6, m = 3 x
	 * 1536 / 2160 + 1 = 3 lines, 3 x 2200 x 2160 / 1536 = 9281 clocks > 1180. One line is 3093
	 * clocks, so the delay holds none of them: no V shift, the delay stays 1180.
	 */
	panel_geom.v_sync = 5u;
	plan.cap_v_start = 4u;
	delay = disp_sync_delay(&plan, &n30, &panel_geom);
	EXPECT_EQ(delay, 1180u);
	EXPECT_EQ(plan.dv_shift, 0u);
	EXPECT_EQ(plan.cap_v_start, 6u);

	/*
	 * A low picture behind 3 blank lines: 1920x588 (IH 2000), 583 lines from the third one into
	 * 1536 at DH 2160, Dt 2.9 lines. IVst = 2000 x 2 + 10 + 5800 = 9810, DVst = 4937 x 2000 /
	 * 2160 = 4571; the lead of 2 lines is there, delay 5239. n = (5239 + 1518) / 2000 + 1 = 4
	 * >= 2, m = 3 x 1536 / 583 + 1 = 8 lines = 6072 clocks: more than the delay. 6 lines = 4554
	 * clocks fit, 7 = 5313 do not: delay 685.
	 */
	setup_n30();
	n30.h_total = 2000u;
	panel_geom.v_sync = 2u;
	plan.dh_total = 2160u;
	plan.height = 583u;
	plan.win_h = 1536u;
	plan.cap_v_start = 2u;
	plan.cap_h_start = 10u;
	plan.disp_v_start = 6u;
	plan.disp_h_start = 48u;
	plan.dt = 2900u;
	delay = disp_sync_delay(&plan, &n30, &panel_geom);
	EXPECT_EQ(delay, 685u);
	EXPECT_EQ(plan.dv_shift, 6u);
	EXPECT_EQ(plan.cap_v_start, 2u);
	panel_geom.v_sync = 0u;

	setup_n30();
	n30.h_active = 1920u;
	EXPECT_EQ(disp_plan_1to1(&n30, &n30_win, &panel_geom, 2208u, &plan), E_PLAN_SIZE);
	setup_n30();
	n30.pixel_khz = 0u;
	EXPECT_EQ(disp_plan_1to1(&n30, &n30_win, &panel_geom, 2208u, &plan), E_MEAS);
	setup_n30();
	EXPECT_EQ(disp_plan_1to1(&n30, &n30_win, &panel_geom, 2047u, &plan), E_ARG);
}

/* one pass of one axis against the vector (factor and phase only when the pass scales) */
static void check_pass(const char *what, unsigned int n, uint8_t a, const struct scale_pass *p,
		       uint8_t on, uint32_t factor, uint8_t init, uint16_t mid)
{
	EXPECT(p->on[a] == on, "scale %u axis %u %s on %u", n, a, what, p->on[a]);
	EXPECT(p->size[a] == mid, "scale %u axis %u %s size %u", n, a, what, p->size[a]);
	if (!on)
		return;
	EXPECT(p->factor[a] == factor, "scale %u axis %u %s factor %lu want %lu", n, a, what,
	       (unsigned long)p->factor[a], (unsigned long)factor);
	EXPECT(p->init[a] == init, "scale %u axis %u %s init %u want %u", n, a, what, p->init[a],
	       init);
}

/* disp_scale_plan() against the generated vectors (tools/gen_scale_vectors.py), then size 0 */
static void test_scale(void)
{
	struct scale_sizes sz;
	struct scale_pass down, up;
	unsigned int n;
	uint8_t a;

	for (n = 0; n < ARRAY_SIZE(scale_vectors); n++) {
		const struct scale_vector *v = &scale_vectors[n];

		sz.in[SCALE_H] = v->in_w;
		sz.in[SCALE_V] = v->in_h;
		sz.out[SCALE_H] = v->out_w;
		sz.out[SCALE_V] = v->out_h;
		EXPECT(disp_scale_plan(&sz, &down, &up) == v->ret, "scale %s: return", v->name);
		if (v->ret != E_OK)
			continue;
		for (a = SCALE_H; a < SCALE_AXES; a++) {
			const struct scale_axis_vec *x = &v->ax[a];

			check_pass("down", n, a, &down, x->down_on, x->down_factor, x->down_init,
				   x->mid);
			check_pass("up", n, a, &up, x->up_on, x->up_factor, x->up_init, x->mid);
		}
	}
	sz.in[SCALE_V] = 0u;
	EXPECT(disp_scale_plan(&sz, &down, &up) == E_ARG, "scale: size 0 not E_ARG");
}

/*
 * disp_plan_scaled() on the policy decision of 1280x720 at 60 Hz (CEA-861 VIC 4 timing): the plan
 * carries the decision (crop, window, DV, clock, Dt) and keeps frame sync; a window wider than
 * the panel is E_ARG
 */
static void test_plan_scaled(void)
{
	struct video_timing t;
	struct video_window w;
	struct policy_in in;
	struct policy_panel pp;
	struct mode_decision dec;
	struct disp_plan plan;

	memset(&t, 0, sizeof(t));
	t.h_total = 1650u;
	t.v_total = 750u;
	t.h_active = 1280u;
	t.v_active = 720u;
	t.pixel_khz = 74250u;
	memset(&w, 0, sizeof(w));
	w.h_start = 260u;
	w.v_start = 25u;
	memset(&in, 0, sizeof(in));
	in.pixel_khz = t.pixel_khz;
	in.h_total = t.h_total;
	in.v_total = t.v_total;
	in.h_active = t.h_active;
	in.v_active = t.v_active;
	in.pixel_rep = POLICY_PIXEL_REP_NONE;
	pp.width = panel_geom.width;
	pp.height = panel_geom.height;
	pp.dv_start = panel_geom.v_start;
	EXPECT(mode_policy_decide(&in, POLICY_ASPECT_FULL, &pp, &dec) == E_OK, "720p decision");
	EXPECT(dec.path != POLICY_PATH_1TO1, "720p is scaled");
	EXPECT(disp_plan_scaled(&t, &w, &panel_geom, &dec, &plan) == E_OK, "720p plan");
	EXPECT_EQ(plan.width, dec.cap_w);
	EXPECT_EQ(plan.height, dec.cap_h);
	EXPECT_EQ(plan.dv_shift, 0u);
	EXPECT_EQ(plan.win_w, dec.win_w);
	EXPECT_EQ(plan.win_h, dec.win_h);
	EXPECT_EQ(plan.disp_h_start, panel_geom.h_start + dec.win_x);
	EXPECT_EQ(plan.disp_v_start, panel_geom.v_start + dec.win_y);
	EXPECT_EQ(plan.cap_h_start + plan.cap_h_delay, w.h_start + dec.cap_x);
	EXPECT_EQ(plan.cap_v_start, w.v_start + dec.cap_y);
	EXPECT_EQ(plan.dh_total, dec.dh);
	EXPECT_EQ(plan.dv_total, dec.dv);
	EXPECT_EQ(plan.dclk_hz, dec.dclk_khz * HZ_PER_KHZ);
	/* 1600 display lines for 750: no drift (spec/video/disp_plan.tsv sync_dt_up) */
	EXPECT_EQ(plan.dv_total, 1600u);
	EXPECT_EQ(plan.dt, 2600u);
	EXPECT(disp_fsync_ok(&plan, &t), "720p plan frame sync");
	dec.win_w = panel_geom.width + 2u;
	EXPECT(disp_plan_scaled(&t, &w, &panel_geom, &dec, &plan) == E_ARG, "window too wide");
}

/*
 * the Dt of a height scale-up (spec/video/disp_plan.tsv sync_dt_up 2600, sync_dt_drift 700): the
 * timings with the display total rounded down, up and not at all. dt = 2600 +
 * 700 x (DV x input lines / shown lines - input V total), worked out by hand
 */
static void test_dt_up(void)
{
	static const struct {
		uint16_t h_total, v_total, h_active, v_active, dv, win_h, dt;
		uint32_t khz;
	} cases[] = {
		{ 2080u, 1223u, 1920u, 1200u, 1565u, 1536u, 2359u, 100000u }, /* -0.344 */
		{ 2640u, 1480u, 1920u, 1280u, 1579u, 1366u, 2313u, 117216u }, /* -0.410 */
		{ 2000u, 1112u, 1920u, 1080u, 1582u, 1536u, 2840u, 66720u },  /* +0.344 */
		{ 928u, 488u, 848u, 480u, 1562u, 1536u, 2687u, 13586u },      /* +0.125 */
		{ 2200u, 1125u, 1920u, 1080u, 1600u, 1536u, 2600u, 148500u }, /* none */
	};
	struct policy_in in;
	struct policy_panel pp;
	struct mode_decision dec;
	struct video_timing t;
	struct video_window w;
	struct disp_plan plan;
	size_t i;

	pp.width = panel_geom.width;
	pp.height = panel_geom.height;
	pp.dv_start = panel_geom.v_start;
	memset(&w, 0, sizeof(w));
	w.h_start = 40u;
	w.v_start = 8u;
	for (i = 0u; i < ARRAY_SIZE(cases); i++) {
		memset(&t, 0, sizeof(t));
		t.h_total = cases[i].h_total;
		t.v_total = cases[i].v_total;
		t.h_active = cases[i].h_active;
		t.v_active = cases[i].v_active;
		t.pixel_khz = cases[i].khz;
		memset(&in, 0, sizeof(in));
		in.pixel_khz = t.pixel_khz;
		in.h_total = t.h_total;
		in.v_total = t.v_total;
		in.h_active = t.h_active;
		in.v_active = t.v_active;
		in.pixel_rep = POLICY_PIXEL_REP_NONE;
		EXPECT_EQ(mode_policy_decide(&in, POLICY_ASPECT_DEFAULT, &pp, &dec), E_OK);
		EXPECT_EQ(disp_plan_scaled(&t, &w, &panel_geom, &dec, &plan), E_OK);
		EXPECT_EQ(plan.dv_total, cases[i].dv);
		EXPECT_EQ(plan.win_h, cases[i].win_h);
		EXPECT_EQ(plan.dt, cases[i].dt);
	}
#if POLICY_BOB
	/* a 480i field, 262.5 lines (spec/video/interlace.md B6): the whole 1680 lines, no drift */
	t.pixel_khz = 27000u;
	in.pixel_khz = t.pixel_khz;
	t.h_total = 1716u;
	in.h_total = t.h_total;
	t.v_total = 262u;
	in.v_total = t.v_total;
	t.h_active = 1440u;
	in.h_active = t.h_active;
	t.v_active = 240u;
	in.v_active = t.v_active;
	in.pixel_rep = 2u;
	in.interlaced = true;
	in.bob = true;
	EXPECT_EQ(mode_policy_decide(&in, POLICY_ASPECT_DEFAULT, &pp, &dec), E_OK);
	EXPECT_EQ(disp_plan_scaled(&t, &w, &panel_geom, &dec, &plan), E_OK);
	EXPECT_EQ(plan.dv_total, 1680u);
	EXPECT_EQ(plan.dt, CHIP_SYNC_DT_UP);
#endif
}

/*
 * disp_scale_bob(): the 480i field (240 lines) to 1536 lines: phase byte (240 + 1536) x 128 /
 * 1536 mod 256 = 0x94, + 0x40 = 0xD4 (reference build's value for the full-height 480i, desk read
 * 2026-12-16); 1080i (540 -> 1536): 0xAD + 0x40 = 0xED; a phase above 0xBF caps at 0xFF; no V
 * scale-up: no change, false
 */
static void test_scale_bob(void)
{
	static const uint16_t field[] = { 240u, 540u, 1500u };
	static const uint8_t want[] = { 0xD4u, 0xEDu, 0xFFu };
	struct scale_sizes sz;
	struct scale_pass down, up;
	size_t i;
	uint8_t before;

	for (i = 0; i < ARRAY_SIZE(field); i++) {
		sz.in[SCALE_H] = 1920u;
		sz.out[SCALE_H] = 2048u;
		sz.in[SCALE_V] = field[i];
		sz.out[SCALE_V] = 1536u;
		EXPECT(disp_scale_plan(&sz, &down, &up) == E_OK, "bob %u: plan", field[i]);
		EXPECT(disp_scale_bob(&up), "bob %u: V scale-up not seen", field[i]);
		EXPECT(up.init[SCALE_V] == want[i], "bob %u: init %02X want %02X", field[i],
		       up.init[SCALE_V], want[i]);
	}
	sz.in[SCALE_V] = 1536u;
	EXPECT(disp_scale_plan(&sz, &down, &up) == E_OK, "bob 1:1: plan");
	before = up.init[SCALE_V];
	EXPECT(!disp_scale_bob(&up), "bob 1:1: true without V scale-up");
	EXPECT(up.init[SCALE_V] == before, "bob 1:1: init changed");
}

/*
 * disp_sync_bob(): 1080i (H total 2200, half 1100). 22500 clocks = 10 lines + 500: the second
 * delay borrows a line: 9 lines, first 2700, second 1600. 10 lines + 1500 keeps the line: first
 * 1500, second 400. Exactly half a line (0 + 1100): 0 lines, 1100 / 0. Below half a line
 * (0 + 1099): E_ARG, nothing written
 */
static void test_sync_bob(void)
{
	struct sync_bob b;

	EXPECT(disp_sync_bob(10u, 500u, 2200u, &b) == E_OK, "sync bob: 1080i E_OK");
	EXPECT(b.lines == 9u && b.rest[SYNC_FIELD_1] == 2700u && b.rest[SYNC_FIELD_2] == 1600u,
	       "sync bob: 1080i %u lines, %u / %u", b.lines, b.rest[SYNC_FIELD_1],
	       b.rest[SYNC_FIELD_2]);
	EXPECT(disp_sync_bob(10u, 1500u, 2200u, &b) == E_OK, "sync bob: no borrow E_OK");
	EXPECT(b.lines == 10u && b.rest[SYNC_FIELD_1] == 1500u && b.rest[SYNC_FIELD_2] == 400u,
	       "sync bob: no borrow %u lines, %u / %u", b.lines, b.rest[SYNC_FIELD_1],
	       b.rest[SYNC_FIELD_2]);
	EXPECT(disp_sync_bob(0u, 1100u, 2200u, &b) == E_OK, "sync bob: half a line E_OK");
	EXPECT(b.lines == 0u && b.rest[SYNC_FIELD_1] == 1100u && b.rest[SYNC_FIELD_2] == 0u,
	       "sync bob: half a line %u lines, %u / %u", b.lines, b.rest[SYNC_FIELD_1],
	       b.rest[SYNC_FIELD_2]);
	b.lines = 0xA5A5u;
	EXPECT(disp_sync_bob(0u, 1099u, 2200u, &b) == E_ARG && b.lines == 0xA5A5u,
	       "sync bob: below half a line");
}

int main(void)
{
	test_nf();
	test_sync_bob();
	test_scale_bob();
	test_plan();
	test_scale();
	test_plan_scaled();
	test_dt_up();
	return expect_summary("test_disp_plan");
}
