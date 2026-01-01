// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display plan arithmetic (lib/disp_plan.h; the kernel-doc is at the prototypes). No register; one
 * scratch union (main context). Every product stays in 32 bits (quotient and remainder split, kHz
 * where Hz would overflow): a 64-bit helper needed more internal-RAM spill bytes than the linked
 * image has free (link map of the build, "OSEG 12 bytes", 2026-12-09).
 */
#include "lib/disp_plan.h"
#include "chip/chip.h"
#include "lib/dpcd.h"

/* the crystal in Hz, the divisor of the N.F code (VCO / crystal) */
#define NF_XTAL_HZ (CHIP_XTAL_KHZ * HZ_PER_KHZ)
/*
 * the N.F fraction is divided out 4 bits at a time; it must divide CHIP_DPLL_FRAC_BITS.
 * bound: remainder < crystal < 2^24, so remainder x 2^4 < 2^28 stays in 32 bits.
 */
#define NF_DIGIT_BITS 4u

/*
 * Working values of one computation (main context only, never an interrupt), one struct per
 * function with the members named by role. File scope on purpose: SDCC keeps a local in registers
 * and spills it to internal RAM (DSEG, never freed) when it lives across a 32-bit library call; a
 * static is reloaded after every call, so each statement below is one operation on these members
 * and costs no spill byte (link map of the build, "OSEG 12 bytes", 2026-12-09). No function
 * of this file uses two of the structs at once (disp_plan_1to1 passes its clock to disp_dpll_nf by
 * value).
 */
static union {
	struct {
		uint32_t rem;   /* remainder of the division by the crystal */
		uint32_t code;  /* N.F, built 4 fraction bits at a time */
		uint32_t digit; /* next 4 fraction bits */
		uint8_t post;   /* post divider exponent */
		uint8_t bits;   /* fraction bits done */
	} nf;
	struct {
		uint32_t dclk;       /* DH x PCLK in kHz, then the display clock in Hz */
		uint32_t hz_whole;   /* whole-kHz part of the display clock, in Hz */
		uint16_t in_h_total; /* input H total */
	} pl;
	struct {
		uint32_t frame_in;     /* one input frame in display clocks */
		uint32_t frame_disp;   /* one display frame in display clocks (DH x DV) */
		uint32_t line;         /* one input line in display clocks */
		uint32_t whole;        /* whole-line part of @frame_in */
		uint32_t pclk;         /* input pixel clock, kHz */
		uint16_t in_h_total;   /* input H total */
		uint16_t in_v_total;   /* input V total */
		uint16_t disp_h_total; /* display H total */
		uint16_t disp_v_total; /* display V total */
	} fs;
	struct {
		uint32_t dclk;       /* display clock, kHz */
		uint32_t ls_red;     /* link symbol clock of one lane, kHz / DP_MVID_REDUCE */
		uint32_t ls_total;   /* link symbol clock x lanes, kHz */
		uint32_t tu_eighths; /* valid symbols per TU, eighths */
	} st;
	struct {
		uint32_t in_start;     /* input V sync to capture start, input clocks */
		uint32_t disp_start;   /* display V sync to panel start, input clocks */
		uint32_t tmp;          /* one term of the sums above */
		uint16_t in_h_total;   /* input H total */
		uint16_t disp_h_total; /* display H total */
		uint16_t cap_v;        /* capture V start, lines */
		uint16_t cap_h;        /* capture H start, pixels */
		uint16_t panel_v;      /* panel V active start, lines */
		uint16_t panel_h;      /* panel H active start, pixels */
	} sd;
} XDATA dm;

uint8_t disp_dpll_nf(uint32_t dclk_hz, uint8_t XDATA *post, uint32_t XDATA *code)
{
	if (!dclk_hz || dclk_hz > (CHIP_DPLL_VCO_MAX_HZ >> 1))
		return E_PLAN_DPLL;
	dm.nf.post = CHIP_DPLL_P_MAX;
	while (dm.nf.post && dclk_hz > (CHIP_DPLL_VCO_MAX_HZ >> (dm.nf.post + 1u)))
		dm.nf.post--;
	dm.nf.rem = dclk_hz << (dm.nf.post + 1u);
	dm.nf.code = dm.nf.rem / NF_XTAL_HZ;
	dm.nf.rem %= NF_XTAL_HZ;
	for (dm.nf.bits = 0u; dm.nf.bits < CHIP_DPLL_FRAC_BITS; dm.nf.bits += NF_DIGIT_BITS) {
		dm.nf.rem <<= NF_DIGIT_BITS;
		dm.nf.digit = dm.nf.rem / NF_XTAL_HZ;
		dm.nf.rem %= NF_XTAL_HZ;
		dm.nf.code <<= NF_DIGIT_BITS;
		dm.nf.code |= dm.nf.digit;
	}
	/* round half up */
	if (dm.nf.rem >= NF_XTAL_HZ - dm.nf.rem)
		dm.nf.code++;
	*post = dm.nf.post;
	*code = dm.nf.code - CHIP_DPLL_NF_BASE;
	return E_OK;
}

/*
 * plan_geometry() - checks and the copied fields of disp_plan_1to1(); loads dm.pl.in_h_total and
 * dm.pl.dclk (pixel clock in kHz). A leaf (no call): its spill bytes overlay, the caller keeps no
 * pointer across a library call. Return: E_OK, E_MEAS, E_ARG or E_PLAN_SIZE as disp_plan_1to1().
 */
static uint8_t plan_geometry(const struct video_timing XDATA *t, const struct video_window XDATA *w,
			     const struct disp_panel_geom XDATA *g, uint16_t dh_total,
			     struct disp_plan XDATA *plan)
{
	uint16_t h_start = w->h_start;
	uint16_t cap_h_start = CHIP_CAP_H_START_MIN;

	if (!t->pixel_khz || !t->h_total)
		return E_MEAS;
	if (t->h_active != g->width || t->v_active != g->height)
		return E_PLAN_SIZE;
	if (dh_total < g->width || !dh_total)
		return E_ARG;
	if (h_start > CHIP_CAP_H_START_MIN + CHIP_CAP_H_DELAY_MAX)
		cap_h_start = h_start - CHIP_CAP_H_DELAY_MAX;
	plan->dh_total = dh_total;
	plan->dv_total = t->v_total;
	plan->fr_dv_setup = t->v_total + 1u;
	plan->wd_dv_total = t->v_total + 1u + CHIP_DISP_WDOG_DV_MARGIN;
	plan->fr_dv_active = t->v_total + 1u + CHIP_DISP_WDOG_DV_MARGIN + 1u;
	plan->width = g->width;
	plan->height = g->height;
	plan->cap_h_start = cap_h_start;
	plan->cap_h_delay = h_start - cap_h_start;
	plan->cap_v_start = w->v_start;
	dm.pl.in_h_total = t->h_total;
	dm.pl.dclk = t->pixel_khz;
	return E_OK;
}

uint8_t disp_plan_1to1(const struct video_timing XDATA *t, const struct video_window XDATA *w,
		       const struct disp_panel_geom XDATA *g, uint16_t dh_total,
		       struct disp_plan XDATA *plan)
{
	uint8_t err = plan_geometry(t, w, g, dh_total, plan);

	if (err != E_OK)
		return err;
	/* DH x PCLK in kHz fits 32 bits; the remainder gives the Hz part */
	dm.pl.dclk *= dh_total;
	dm.pl.hz_whole = dm.pl.dclk / dm.pl.in_h_total;
	dm.pl.hz_whole *= HZ_PER_KHZ;
	dm.pl.dclk %= dm.pl.in_h_total;
	dm.pl.dclk *= HZ_PER_KHZ;
	dm.pl.dclk /= dm.pl.in_h_total;
	dm.pl.dclk += dm.pl.hz_whole;
	plan->dclk_hz = dm.pl.dclk;
	return disp_dpll_nf(plan->dclk_hz, &plan->dpll_p, &plan->dpll_code);
}

bool disp_fsync_ok(const struct disp_plan XDATA *plan, const struct video_timing XDATA *t)
{
	if (!t->pixel_khz)
		return false;
	/* every input into dm before the first library call */
	dm.fs.in_h_total = t->h_total;
	dm.fs.in_v_total = t->v_total;
	dm.fs.pclk = t->pixel_khz;
	dm.fs.disp_h_total = plan->dh_total;
	dm.fs.disp_v_total = plan->dv_total;
	dm.fs.frame_in = plan->dclk_hz;
	dm.fs.frame_disp = dm.fs.disp_h_total;
	dm.fs.frame_disp *= dm.fs.disp_v_total;
	/* kHz keeps IH x DCLK in 32 bits; the truncation is far below one line */
	dm.fs.frame_in /= HZ_PER_KHZ;
	dm.fs.frame_in *= dm.fs.in_h_total;
	dm.fs.line = dm.fs.frame_in / dm.fs.pclk;
	dm.fs.frame_in %= dm.fs.pclk;
	dm.fs.frame_in *= dm.fs.in_v_total;
	dm.fs.frame_in /= dm.fs.pclk;
	dm.fs.whole = dm.fs.line;
	dm.fs.whole *= dm.fs.in_v_total;
	dm.fs.frame_in += dm.fs.whole;
	if (dm.fs.frame_disp > dm.fs.frame_in)
		return dm.fs.frame_disp - dm.fs.frame_in <= dm.fs.line;
	return dm.fs.frame_in - dm.fs.frame_disp <= dm.fs.line;
}

uint32_t disp_sync_delay(struct disp_plan XDATA *plan, const struct video_timing XDATA *t,
			 const struct disp_panel_geom XDATA *g)
{
	/* every input into dm before the first library call */
	dm.sd.in_h_total = t->h_total;
	dm.sd.disp_h_total = plan->dh_total;
	dm.sd.cap_v = plan->cap_v_start;
	dm.sd.cap_h = plan->cap_h_start;
	dm.sd.panel_v = g->v_start;
	dm.sd.panel_h = g->h_start;
	/* input V sync to capture start, in input clocks */
	dm.sd.in_start = dm.sd.in_h_total;
	dm.sd.in_start *= dm.sd.cap_v;
	dm.sd.in_start += dm.sd.cap_h;
	dm.sd.tmp = dm.sd.in_h_total;
	dm.sd.tmp *= CHIP_SYNC_DT_BYPASS;
	dm.sd.tmp /= CHIP_SYNC_DT_PER_LINE;
	dm.sd.in_start += dm.sd.tmp;
	/* display V sync to panel start, in input clocks */
	dm.sd.disp_start = dm.sd.in_h_total;
	dm.sd.disp_start *= dm.sd.panel_v;
	dm.sd.tmp = dm.sd.in_h_total;
	dm.sd.tmp *= dm.sd.panel_h;
	dm.sd.tmp /= dm.sd.disp_h_total;
	dm.sd.disp_start += dm.sd.tmp;
	/* the display start plus the minimum lead, against the capture start */
	dm.sd.tmp = dm.sd.in_h_total;
	dm.sd.tmp *= CHIP_SYNC_MIN_LINES;
	dm.sd.tmp += dm.sd.disp_start;
	if (dm.sd.tmp > dm.sd.in_start) {
		/* capture start moves down k = whole lines short + 1 */
		dm.sd.tmp -= dm.sd.in_start;
		dm.sd.tmp /= dm.sd.in_h_total;
		dm.sd.tmp++;
		dm.sd.cap_v += (uint16_t)dm.sd.tmp;
		dm.sd.tmp *= dm.sd.in_h_total;
		dm.sd.in_start += dm.sd.tmp;
	}
	plan->cap_v_start = dm.sd.cap_v;
	return dm.sd.in_start - dm.sd.disp_start;
}

void disp_stream(const struct disp_plan XDATA *plan, const struct dp_link XDATA *link,
		 struct dp_stream XDATA *s)
{
	dm.st.dclk = (plan->dclk_hz + HZ_PER_KHZ / 2u) / HZ_PER_KHZ;
	s->h_total = plan->dh_total;
	s->v_total = plan->dv_total;
	/* Mvid = round(DCLK x Nvid / link clock), both reduced by DP_MVID_REDUCE */
	dm.st.ls_red = (uint32_t)link->link_rate * (DP_LS_UNIT_KHZ / DP_MVID_REDUCE);
	s->mvid = (dm.st.dclk * (DP_NVID / DP_MVID_REDUCE) + dm.st.ls_red / 2u) / dm.st.ls_red;
	/* TU fill = round(DCLK x TU size x bits per pixel / (link clock x lanes)), eighths */
	dm.st.ls_total = (uint32_t)link->link_rate * DP_LS_UNIT_KHZ * link->lanes;
	dm.st.tu_eighths = (dm.st.dclk * link->tu_size_symbols * DP_COLOURS * link->bpc +
			    dm.st.ls_total / 2u) /
			   dm.st.ls_total;
	s->tu_int = (uint8_t)(dm.st.tu_eighths >> DP_TU_FRAC_BITS);
	s->tu_frac = (uint8_t)(dm.st.tu_eighths - ((uint32_t)s->tu_int << DP_TU_FRAC_BITS));
}
