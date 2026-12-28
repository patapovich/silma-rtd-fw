// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/mode_policy against the reference policy model: vectors of
 * tests/host/policy_vectors.h (tools/gen_policy_vectors.py). Bit-exact on the return, the reason,
 * the window, DH, DV, Dt, the capture and the tier; the display clock within DCLK_TOL_KHZ.
 */
#include <stdio.h>
#include <string.h>
#include "lib/mode_policy.h"
#include "lib/long_div.h"
#include "lib/work_arena.h"
#include "panel_policy.h" /* the panel limits the core was built with (design:panel-limits) */
#include "tests/host/policy_vector.h"

/* display clock tolerance of the vectors (design:mode-policy host test: +-1 kHz) */
#define DCLK_TOL_KHZ 1L

#include "tests/host/policy_vectors.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
/* steps of one decision the test allows (the vectors need at most 37, 2026-12-20) */
#define STEPS_MAX 64u

/* unit of the refusal facts each reason gives (design:refusal-facts); 0xFF = px or lines */
#define UNIT_AXIS 0xFFu
static const uint8_t reason_unit[] = {
	[POLICY_REASON_NONE] = POLICY_UNIT_NONE,
	[POLICY_REASON_HS_COUNTER] = POLICY_UNIT_HZ,
	[POLICY_REASON_VS_COUNTER] = POLICY_UNIT_LINES,
	[POLICY_REASON_HT_COUNTER] = POLICY_UNIT_PX,
	[POLICY_REASON_CAPTURE] = UNIT_AXIS,
	[POLICY_REASON_NO_BLANK] = UNIT_AXIS,
	[POLICY_REASON_MEAS_TIMEOUT] = POLICY_UNIT_MHZ,
	[POLICY_REASON_F_MIN] = POLICY_UNIT_MHZ,
	[POLICY_REASON_F_MAX] = POLICY_UNIT_MHZ,
	[POLICY_REASON_BAND] = POLICY_UNIT_MHZ,
	[POLICY_REASON_INTERLACE] = POLICY_UNIT_NONE,
};

/*
 * the refusal facts of a decision: none with a plan; with a refusal the unit of its reason and,
 * for every reason but the band, the measured value outside the range [lim_lo, lim_hi]
 */
static int check_facts(const char *id, unsigned int aspect, const struct mode_decision *d)
{
	uint8_t want;
	int out_lo, out_hi;

	if (d->reason >= ARRAY_SIZE(reason_unit)) {
		printf("FAIL %s aspect %u: reason %u has no unit row\n", id, aspect, d->reason);
		return 1;
	}
	want = reason_unit[d->reason];
	if (d->unit == POLICY_UNIT_NONE && d->reason != POLICY_REASON_NO_BLANK) {
		if (want == POLICY_UNIT_NONE && !d->meas && !d->lim_lo && !d->lim_hi)
			return 0;
		printf("FAIL %s aspect %u: reason %u facts unit none %lu %lu..%lu\n", id, aspect,
		       d->reason, (unsigned long)d->meas, (unsigned long)d->lim_lo,
		       (unsigned long)d->lim_hi);
		return 1;
	}
	if (d->unit == POLICY_UNIT_NONE)
		return 0; /* a zero size: no value to show */
	if (want == UNIT_AXIS ? (d->unit != POLICY_UNIT_PX && d->unit != POLICY_UNIT_LINES) :
				d->unit != want) {
		printf("FAIL %s aspect %u: reason %u unit %u\n", id, aspect, d->reason, d->unit);
		return 1;
	}
	out_lo = d->lim_lo && d->meas < d->lim_lo;
	out_hi = d->lim_hi && d->meas > d->lim_hi;
	if (!d->lim_lo && !d->lim_hi) {
		printf("FAIL %s aspect %u: reason %u without a range\n", id, aspect, d->reason);
		return 1;
	}
	if (d->reason != POLICY_REASON_BAND && !out_lo && !out_hi) {
		printf("FAIL %s aspect %u: reason %u value %lu inside %lu..%lu\n", id, aspect,
		       d->reason, (unsigned long)d->meas, (unsigned long)d->lim_lo,
		       (unsigned long)d->lim_hi);
		return 1;
	}
	return 0;
}

/*
 * the vector whose decision @v must get: itself, or (design:aspect) without the Integer build flag
 * the Keep aspect vector of the same mode, as the Integer settings are then planned as Keep aspect
 */
static const struct policy_vector *expected_of(const struct policy_vector *v)
{
	size_t i;

	if (POLICY_ASPECT_INTEGER || v->aspect < POLICY_ASPECT_INT ||
	    v->aspect > POLICY_ASPECT_INT_SQUARE)
		return v;
	for (i = 0; i < ARRAY_SIZE(policy_vectors); i++) {
		if (policy_vectors[i].aspect == POLICY_ASPECT_AUTO &&
		    strcmp(policy_vectors[i].id, v->id) == 0)
			return &policy_vectors[i];
	}
	printf("FAIL %s: no Keep aspect vector\n", v->id);
	return v;
}

static int check_one(const struct policy_vector *v)
{
	const struct policy_vector *e = expected_of(v);
	struct policy_in in;
	struct policy_panel panel = { PV_PANEL_W, PV_PANEL_H, PV_PANEL_DV_START };
	struct mode_decision d;
	long dclk_err;
	uint8_t ret;

	memset(&in, 0, sizeof(in));
	memset(&d, 0, sizeof(d));
	in.pixel_khz = v->pixel_khz;
	in.h_total = v->h_total;
	in.v_total = v->v_total;
	in.h_active = v->h_active;
	in.v_active = v->v_active;
	in.pixel_rep = v->pixel_rep;
	in.pic_aspect = v->pic_aspect;
	ret = mode_policy_decide(&in, v->aspect, &panel, &d);
	if (ret != e->ret || d.reason != e->reason) {
		printf("FAIL %s aspect %u: ret %u reason %u, expected %u / %u\n", v->id, v->aspect,
		       ret, d.reason, e->ret, e->reason);
		return 1;
	}
	if (check_facts(v->id, v->aspect, &d))
		return 1;
	if (ret != E_OK)
		return 0;
	dclk_err = (long)d.dclk_khz - (long)e->dclk_khz;
	if (d.win_x != e->win_x || d.win_y != e->win_y || d.win_w != e->win_w ||
	    d.win_h != e->win_h || d.dh != e->dh || d.dv != e->dv || d.dt_x256 != e->dt_x256 ||
	    d.cap_w != e->cap_w || d.cap_h != e->cap_h || d.tier != e->tier ||
	    dclk_err > DCLK_TOL_KHZ || dclk_err < -DCLK_TOL_KHZ) {
		printf("FAIL %s aspect %u:\n", v->id, v->aspect);
		printf("  got      win %u,%u %ux%u dh %u dv %u dclk %lu dt %u cap %ux%u tier %u\n",
		       d.win_x, d.win_y, d.win_w, d.win_h, d.dh, d.dv, (unsigned long)d.dclk_khz,
		       d.dt_x256, d.cap_w, d.cap_h, d.tier);
		printf("  expected win %u,%u %ux%u dh %u dv %u dclk %lu dt %u cap %ux%u tier %u\n",
		       e->win_x, e->win_y, e->win_w, e->win_h, e->dh, e->dv,
		       (unsigned long)e->dclk_khz, e->dt_x256, e->cap_w, e->cap_h, e->tier);
		return 1;
	}
	return 0;
}

/* sizes of zero are refused before any division (review L3) */
static int check_degenerate(void)
{
	static const uint16_t size[][3] = { { 0u, 1080u, 1u },
					    { 1920u, 0u, 1u },
					    { 1u, 1080u, 2u } };
	struct policy_panel panel = { PV_PANEL_W, PV_PANEL_H, PV_PANEL_DV_START };
	struct policy_in in;
	struct mode_decision d;
	int fails = 0;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(size); i++) {
		memset(&in, 0, sizeof(in));
		memset(&d, 0, sizeof(d));
		in.pixel_khz = 148500u;
		in.h_total = 2200u;
		in.v_total = 1125u;
		in.h_active = size[i][0];
		in.v_active = size[i][1];
		in.pixel_rep = (uint8_t)size[i][2];
		if (mode_policy_decide(&in, 0u, &panel, &d) == E_OK ||
		    d.reason != POLICY_REASON_NO_BLANK) {
			printf("FAIL degenerate input %zu: reason %u\n", i, d.reason);
			fails++;
		}
	}
	return fails;
}

/* one input of check_values(): what it is and the facts the policy must give */
struct facts_case {
	const char *what;
	uint32_t pixel_khz;
	uint16_t h_total, v_total, h_active, v_active;
	uint8_t reason, unit;
	uint32_t meas, lim_lo, lim_hi;
};

/* full-height top frame rate of the nominal tier in mHz, by the spec formula in doubles */
static uint32_t f_top_mhz(void)
{
	double lr =
		(double)PANEL_POLICY_NOMINAL_DCLK_MAX_KHZ * 1000.0 / (double)PANEL_POLICY_DH_MIN;

	return (uint32_t)(lr * 1000.0 / (double)PANEL_POLICY_DV_MIN_FULL);
}

/* design:refusal-facts values of hand-made inputs (expected values from the spec rows) */
static int check_values(void)
{
	const uint32_t top = f_top_mhz();
	const struct facts_case c[] = {
		{ "1080p20 (2200 x 1125 x 20)", 49500u, 2200u, 1125u, 1920u, 1080u,
		  POLICY_REASON_F_MIN, POLICY_UNIT_MHZ, 20000u, PANEL_POLICY_NOMINAL_F_MIN_MHZ,
		  top },
		{ "1080p120 (2200 x 1125 x 120)", 297000u, 2200u, 1125u, 1920u, 1080u,
		  POLICY_REASON_F_MAX, POLICY_UNIT_MHZ, 120000u, PANEL_POLICY_NOMINAL_F_MIN_MHZ,
		  top },
		{ "line rate 8 kHz", 8000u, 1000u, 300u, 800u, 280u, POLICY_REASON_HS_COUNTER,
		  POLICY_UNIT_HZ, 8000u, POLICY_IN_LINE_RATE_MIN_HZ, 0u },
		{ "V total 20000", 300000u, 1000u, 20000u, 800u, 1000u, POLICY_REASON_VS_COUNTER,
		  POLICY_UNIT_LINES, 20000u, 0u, POLICY_IN_VTOTAL_MAX },
		{ "H total 9000 at 300 MHz", 300000u, 9000u, 1000u, 800u, 900u,
		  POLICY_REASON_HT_COUNTER, POLICY_UNIT_PX, 9000u, 0u, POLICY_IN_HTOTAL_MAX },
		{ "H total 17000 at 340 MHz (wide path)", 340000u, 17000u, 1000u, 8000u, 900u,
		  POLICY_REASON_HT_COUNTER, POLICY_UNIT_PX, 17000u, 0u, POLICY_IN_HTOTAL_MAX_WIDE },
		{ "active width 8500", 340000u, 9000u, 1000u, 8500u, 900u, POLICY_REASON_CAPTURE,
		  POLICY_UNIT_PX, 8500u, 0u, POLICY_IN_CAP_W_MAX },
		{ "active height 5000", 14400u, 1200u, 6000u, 1000u, 5000u, POLICY_REASON_CAPTURE,
		  POLICY_UNIT_LINES, 5000u, 0u, POLICY_IN_CAP_H_MAX },
		{ "frame rate 7.5 Hz", 30000u, 2000u, 2000u, 1600u, 1000u,
		  POLICY_REASON_MEAS_TIMEOUT, POLICY_UNIT_MHZ, 7500u, POLICY_IN_FRAME_RATE_MIN_MHZ,
		  0u },
		{ "active width 2200 of 2200", 148500u, 2200u, 1125u, 2200u, 1080u,
		  POLICY_REASON_NO_BLANK, POLICY_UNIT_PX, 2200u, 0u, 2199u },
		{ "zero active height", 148500u, 2200u, 1125u, 1920u, 0u, POLICY_REASON_NO_BLANK,
		  POLICY_UNIT_NONE, 0u, 0u, 0u },
		{ "active height 1125 of 1125", 148500u, 2200u, 1125u, 1920u, 1125u,
		  POLICY_REASON_NO_BLANK, POLICY_UNIT_LINES, 1125u, 0u, 1124u },
	};
	struct policy_panel panel = { PV_PANEL_W, PV_PANEL_H, PV_PANEL_DV_START };
	struct policy_in in;
	struct mode_decision d;
	int fails = 0;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(c); i++) {
		memset(&in, 0, sizeof(in));
		memset(&d, 0, sizeof(d));
		in.pixel_khz = c[i].pixel_khz;
		in.h_total = c[i].h_total;
		in.v_total = c[i].v_total;
		in.h_active = c[i].h_active;
		in.v_active = c[i].v_active;
		in.pixel_rep = POLICY_PIXEL_REP_NONE;
		if (mode_policy_decide(&in, POLICY_ASPECT_DEFAULT, &panel, &d) != E_POLICY ||
		    d.reason != c[i].reason || d.unit != c[i].unit || d.meas != c[i].meas ||
		    d.lim_lo != c[i].lim_lo || d.lim_hi != c[i].lim_hi) {
			printf("FAIL facts %s: reason %u unit %u %lu %lu..%lu\n", c[i].what,
			       d.reason, d.unit, (unsigned long)d.meas, (unsigned long)d.lim_lo,
			       (unsigned long)d.lim_hi);
			printf("  expected reason %u unit %u %lu %lu..%lu\n", c[i].reason,
			       c[i].unit, (unsigned long)c[i].meas, (unsigned long)c[i].lim_lo,
			       (unsigned long)c[i].lim_hi);
			fails++;
		}
	}
	/* interlace: the receiver publishes the field facts, the policy gives none */
	memset(&in, 0, sizeof(in));
	in.pixel_khz = 74250u;
	in.h_total = 2200u;
	in.v_total = 1125u;
	in.h_active = 1920u;
	in.v_active = 540u;
	in.pixel_rep = POLICY_PIXEL_REP_NONE;
	in.interlaced = true;
	memset(&d, 0xA5, sizeof(d));
	if (mode_policy_decide(&in, POLICY_ASPECT_DEFAULT, &panel, &d) != E_POLICY ||
	    d.reason != POLICY_REASON_INTERLACE || d.unit != POLICY_UNIT_NONE || d.meas ||
	    d.lim_lo || d.lim_hi) {
		printf("FAIL facts interlace: reason %u unit %u\n", d.reason, d.unit);
		fails++;
	}
	return fails;
}

/*
 * images with bob: the display frame of a field is as long as the fields are on average, half a
 * line more than the V total (spec/video/interlace.md B6)
 */
static int check_field_frame(const char *id, const struct policy_in *in,
			     const struct mode_decision *d)
{
#if POLICY_BOB
	double lines = in->v_total + 0.5;
	double dv = lines * d->win_h / d->cap_h;
	double khz = in->pixel_khz / (in->h_total * lines) * d->dv * d->dh;

	if (d->in_half != 1u || d->dv < dv - 0.5 || d->dv > dv + 0.5 ||
	    d->dclk_khz < khz * 0.99999 - 1.0 || d->dclk_khz > khz * 1.00001 + 1.0) {
		printf("FAIL bob %s: half %u dv %u want %.2f, clock %lu want %.0f\n", id,
		       d->in_half, d->dv, dv, (unsigned long)d->dclk_khz, khz);
		return 1;
	}
#else
	(void)id;
	(void)in;
	(void)d;
#endif
	return 0;
}

/*
 * bob (design:interlace): one field of each CTA interlaced format, planned like a progressive
 * frame with the field values, always with V scale-up; without bob, or with a window no taller
 * than the field, the input is refused (POLICY_REASON_INTERLACE)
 */
static int check_bob(void)
{
	static const struct {
		const char *id;
		uint32_t pixel_khz;
		uint16_t h_total, v_total, h_active, v_active;
		uint8_t pixel_rep;
	} fields[] = {
		{ "1080i60", 74250u, 2200u, 562u, 1920u, 540u, 1u },
		{ "1080i50", 74250u, 2640u, 562u, 1920u, 540u, 1u },
		{ "480i", 27000u, 1716u, 262u, 1440u, 240u, 2u },
		{ "576i", 27000u, 1728u, 312u, 1440u, 288u, 2u },
	};
	struct policy_panel panel = { PV_PANEL_W, PV_PANEL_H, PV_PANEL_DV_START };
	struct policy_in in;
	struct mode_decision d;
	unsigned int a;
	size_t i;
	int fails = 0;

	for (i = 0; i < ARRAY_SIZE(fields); i++) {
		memset(&in, 0, sizeof(in));
		in.pixel_khz = fields[i].pixel_khz;
		in.h_total = fields[i].h_total;
		in.v_total = fields[i].v_total;
		in.h_active = fields[i].h_active;
		in.v_active = fields[i].v_active;
		in.pixel_rep = fields[i].pixel_rep;
		in.interlaced = true;
		for (a = POLICY_ASPECT_FULL; a <= POLICY_ASPECT_AUTO; a++) {
			in.bob = true;
			memset(&d, 0xA5, sizeof(d));
			if (mode_policy_decide(&in, (uint8_t)a, &panel, &d) != E_OK ||
			    d.reason != POLICY_REASON_NONE || d.path != POLICY_PATH_SCALE_UP ||
			    d.win_h <= d.cap_h || d.cap_h != fields[i].v_active ||
			    d.dv < (uint32_t)fields[i].v_total * d.win_h / d.cap_h) {
				printf("FAIL bob %s a%u: r%u p%u win %ux%u cap %ux%u dv %u\n",
				       fields[i].id, a, d.reason, d.path, d.win_w, d.win_h, d.cap_w,
				       d.cap_h, d.dv);
				fails++;
			}
			fails += check_field_frame(fields[i].id, &in, &d);
			in.bob = false;
			if (mode_policy_decide(&in, (uint8_t)a, &panel, &d) != E_POLICY ||
			    d.reason != POLICY_REASON_INTERLACE) {
				printf("FAIL no-bob %s aspect %u: reason %u\n", fields[i].id, a,
				       d.reason);
				fails++;
			}
		}
	}
	/* a field as tall as the panel would be shown 1:1: no compensation, refused */
	memset(&in, 0, sizeof(in));
	in.pixel_khz = 98633u;
	in.h_total = 2128u;
	in.v_total = 1545u;
	in.h_active = PV_PANEL_W;
	in.v_active = PV_PANEL_H;
	in.pixel_rep = POLICY_PIXEL_REP_NONE;
	in.interlaced = true;
	in.bob = true;
	if (mode_policy_decide(&in, POLICY_ASPECT_FULL, &panel, &d) != E_POLICY ||
	    d.reason != POLICY_REASON_INTERLACE || d.unit != POLICY_UNIT_NONE) {
		printf("FAIL bob 1:1 field: reason %u\n", d.reason);
		fails++;
	}
	return fails;
}

/* one decision of a 1920 x 1080 class input with V total 1560 (1:1 inside the band) */
static uint8_t decide_tall(uint16_t ha, uint16_t va, uint8_t aspect, uint8_t pic,
			   struct mode_decision *d)
{
	struct policy_in in;
	struct policy_panel panel = { PV_PANEL_W, PV_PANEL_H, PV_PANEL_DV_START };

	memset(&in, 0, sizeof(in));
	memset(d, 0, sizeof(*d));
	in.pixel_khz = 187200u;
	in.h_total = 2000u;
	in.v_total = 1560u;
	in.h_active = ha;
	in.v_active = va;
	in.pixel_rep = 1u;
	in.pic_aspect = pic;
	return mode_policy_decide(&in, aspect, &panel, d);
}

/*
 * design:aspect, inputs outside the vector grid: an id that is no setting is planned as Full, the
 * reserved AVI picture aspect (M1:M0 = 11) as none, 1:1 and Integer of a source taller than the
 * panel
 */
static int check_aspect_rules(void)
{
	struct mode_decision d, full;
	struct policy_in tall;
	struct policy_panel panel = { PV_PANEL_W, PV_PANEL_H, PV_PANEL_DV_START };
	uint16_t w;
	int fails = 0;

	memset(&tall, 0, sizeof(tall));
	if (decide_tall(1920u, 1080u, POLICY_ASPECT_COUNT, POLICY_PIC_NONE, &d) != E_OK ||
	    decide_tall(1920u, 1080u, POLICY_ASPECT_FULL, POLICY_PIC_NONE, &full) != E_OK ||
	    memcmp(&d, &full, sizeof(d)) != 0) {
		printf("FAIL unknown aspect id is not Full\n");
		fails++;
	}
	/*
	 * 1:1 of a source taller than the panel crops the lines at the centre: 1600 x 1650, totals
	 * 1760 x 1700 at 30 Hz; the reference model's decision is 254,30 1538x1476 of 1600 x 1536
	 * (not a grid row: Full and Keep aspect of this V scale-down differ from the reference in
	 * Dt by one 1/256 step, a rounding edge outside the aspect setting)
	 */
	tall.pixel_khz = 89760u;
	tall.h_total = 1760u;
	tall.v_total = 1700u;
	tall.h_active = 1600u;
	tall.v_active = 1650u;
	tall.pixel_rep = 1u;
	if (mode_policy_decide(&tall, POLICY_ASPECT_NATIVE, &panel, &d) != E_OK ||
	    d.cap_w != 1600u || d.cap_h != PV_PANEL_H || d.win_x != 254u || d.win_y != 30u ||
	    d.win_w != 1538u || d.win_h != 1476u) {
		printf("FAIL 1:1 taller than the panel: win %u,%u %ux%u cap %ux%u\n", d.win_x,
		       d.win_y, d.win_w, d.win_h, d.cap_w, d.cap_h);
		fails++;
	}
	/* Integer of a source taller than the panel (no whole factor) is planned as Keep aspect */
	if (mode_policy_decide(&tall, POLICY_ASPECT_INT, &panel, &d) != E_OK ||
	    mode_policy_decide(&tall, POLICY_ASPECT_AUTO, &panel, &full) != E_OK ||
	    memcmp(&d, &full, sizeof(d)) != 0) {
		printf("FAIL Integer taller than the panel is not Keep aspect\n");
		fails++;
	}
	/* 1440 wide: read as 16:9 it would differ; 1920 wide: read as 4:3 */
	for (w = 1440u; w <= 1920u; w += 480u) {
		if (decide_tall(w, 1080u, POLICY_ASPECT_AUTO, POLICY_PIC_4_3 | POLICY_PIC_16_9,
				&d) != E_OK ||
		    decide_tall(w, 1080u, POLICY_ASPECT_AUTO, POLICY_PIC_NONE, &full) != E_OK ||
		    memcmp(&d, &full, sizeof(d)) != 0) {
			printf("FAIL %u wide: reserved picture aspect is not none\n", w);
			fails++;
		}
	}
	return fails;
}

/*
 * the decision in steps (design:mode-policy cost) is the decision of one call, step by step; a
 * step after its end, after another decision or after a write into its values refuses
 */
static int check_steps(const struct policy_vector *v)
{
	struct policy_in in;
	struct policy_panel panel = { PV_PANEL_W, PV_PANEL_H, PV_PANEL_DV_START };
	struct mode_decision d1, d2;
	uint8_t r1, r2;
	unsigned int steps = 0u;

	memset(&in, 0, sizeof(in));
	memset(&d1, 0, sizeof(d1));
	memset(&d2, 0, sizeof(d2));
	in.pixel_khz = v->pixel_khz;
	in.h_total = v->h_total;
	in.v_total = v->v_total;
	in.h_active = v->h_active;
	in.v_active = v->v_active;
	in.pixel_rep = v->pixel_rep;
	in.pic_aspect = v->pic_aspect;
	r1 = mode_policy_decide(&in, v->aspect, &panel, &d1);
	mode_policy_start(&in, v->aspect, &panel);
	do
		r2 = mode_policy_step(&d2);
	while (r2 == POLICY_MORE && ++steps < STEPS_MAX);
	if (r1 != r2 || memcmp(&d1, &d2, sizeof(d1))) {
		printf("FAIL %s aspect %u: steps give %u, one call %u (or another decision)\n",
		       v->id, v->aspect, r2, r1);
		return 1;
	}
	if (mode_policy_step(&d2) != E_ORDER) {
		printf("FAIL %s: a step after the end\n", v->id);
		return 1;
	}
	mode_policy_start(&in, v->aspect, &panel);
	(void)mode_policy_decide(&in, v->aspect, &panel, &d2);
	if (mode_policy_step(&d2) != E_ORDER) {
		printf("FAIL %s: a step after another decision\n", v->id);
		return 1;
	}
	mode_policy_start(&in, v->aspect, &panel);
	/* a byte of the decision's values (the long division operands before them are scratch) */
	work_arena.bytes[sizeof(struct long_div) + steps % 64u] ^= 1u;
	if (mode_policy_step(&d2) != E_ORDER) {
		printf("FAIL %s: a step after a foreign write\n", v->id);
		return 1;
	}
	return 0;
}

int main(void)
{
	size_t i, n = ARRAY_SIZE(policy_vectors);
	int fails = check_degenerate() + check_values() + check_bob() + check_aspect_rules();

	for (i = 0; i < n; i++)
		fails += check_one(&policy_vectors[i]) + check_steps(&policy_vectors[i]);
	printf("test_mode_policy: %zu vectors, %d failed\n", n, fails);
	return fails ? 1 : 0;
}
