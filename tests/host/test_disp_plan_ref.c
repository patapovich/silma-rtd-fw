// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test: the image plan math (lib/disp_plan.c, indexed steps on one accumulator) gives the
 * same plan as the readable bench-proven reference (tests/host/ref, 0ffc447) over sweeps of the
 * pixel clock, the display H total and the capture window around the N30 timing.
 */
#include <string.h>

#include "lib/disp_plan.h"
#include "tests/host/ref/disp_plan_ref.h"
#include "tests/host/expect.h"

/* sweep bounds: around the N30 bench timing (N30_* below) */
#define SWEEP_HZ_FIRST 25000000UL
#define SWEEP_HZ_LAST  200000000UL
#define SWEEP_HZ_STEP  777777UL
#define SWEEP_DH_FIRST 2048u
#define SWEEP_DH_LAST  2400u
#define SWEEP_DH_STEP  4u
#define SWEEP_HS_LAST  1100u
#define SWEEP_HS_STEP  13u
#define SWEEP_VS_LAST  9u

/*
 * The N30 bench input (Pi mode 2048x1536 at 30 Hz), rows of spec/video/disp_plan.tsv
 * (the auto start rows)
 */
#define N30_H_TOTAL         2128u      /* in_h_total, measured */
#define N30_V_TOTAL         1545u      /* in_v_total, measured */
#define N30_H_ACTIVE        2048u      /* in_width */
#define N30_V_ACTIVE        1536u      /* in_height */
#define N30_PIXEL_HZ        98633000UL /* in_pclk_hz (TMDS 98.63 MHz) */
#define N30_AUTO_H_RAW      70u        /* auto_h_raw, de_only set */
#define N30_CAP_H_AUTO_OFS  1u         /* cap_h_auto_ofs */
#define N30_AUTO_V_RAW      7u         /* auto_v_raw, de_only set */
#define N30_CAP_V_AUTO_LEAD 1u         /* cap_v_auto_lead */
/* disp_plan.in_h_start = auto_h_raw + cap_h_auto_ofs (71) */
#define N30_WIN_H_START (N30_AUTO_H_RAW + N30_CAP_H_AUTO_OFS)
/* disp_plan.cap_v_auto_lead: window V start = auto V start - 1 (6) */
#define N30_WIN_V_START (N30_AUTO_V_RAW - N30_CAP_V_AUTO_LEAD)

/* the panel geometry, lines of hw/panels/lp097qx1.conf */
#define PANEL_WIDTH   2048u /* h_active */
#define PANEL_HEIGHT  1536u /* v_active */
#define PANEL_H_START 48u   /* h_start */
#define PANEL_V_START 6u    /* v_start */

/* dh_ref of spec/video/disp_plan.tsv: the reference plan display H total */
#define REF_DH_TOTAL 2208u
/* an input width the 1:1 plan refuses on this panel: the 1920x1080 mode */
#define WRONG_H_ACTIVE 1920u

static struct video_timing tim;
static struct video_window win;
static struct disp_panel_geom geom;
static unsigned long cases;

static void setup_n30(void)
{
	memset(&tim, 0, sizeof(tim));
	tim.h_total = N30_H_TOTAL;
	tim.v_total = N30_V_TOTAL;
	tim.h_active = N30_H_ACTIVE;
	tim.v_active = N30_V_ACTIVE;
	tim.pixel_khz = N30_PIXEL_HZ / HZ_PER_KHZ;
	memset(&win, 0, sizeof(win));
	win.h_start = N30_WIN_H_START;
	win.v_start = N30_WIN_V_START;
	geom.width = PANEL_WIDTH;
	geom.height = PANEL_HEIGHT;
	geom.h_start = PANEL_H_START;
	geom.v_start = PANEL_V_START;
}

static void test_nf_sweep(void)
{
	unsigned long hz;

	for (hz = SWEEP_HZ_FIRST; hz <= SWEEP_HZ_LAST; hz += SWEEP_HZ_STEP) {
		uint8_t p = 0u, rp = 0u;
		uint32_t code = 0u, rcode = 0u;
		uint8_t rc = disp_dpll_nf(hz, &p, &code);
		uint8_t rrc = ref_disp_dpll_nf(hz, &rp, &rcode);

		EXPECT(rc == rrc && (rc != E_OK || (p == rp && code == rcode)),
		       "N.F at %lu Hz: %u p %u 0x%lX, reference %u p %u 0x%lX", hz, rc, p,
		       (unsigned long)code, rrc, rp, (unsigned long)rcode);
		cases++;
	}
}

static void compare_plan(uint16_t dh, const char *what)
{
	struct disp_plan a, b;
	uint8_t rc, rrc;

	memset(&a, 0, sizeof(a));
	memset(&b, 0, sizeof(b));
	rc = disp_plan_1to1(&tim, &win, &geom, dh, &a);
	rrc = ref_disp_plan_1to1(&tim, &win, &geom, dh, &b);
	cases++;
	EXPECT(rc == rrc, "%s dh %u: rc %u, reference %u", what, dh, rc, rrc);
	if (rc != E_OK || rrc != E_OK)
		return;
	EXPECT(a.dclk_hz == b.dclk_hz && a.dv_total == b.dv_total &&
		       a.fr_dv_setup == b.fr_dv_setup && a.wd_dv_total == b.wd_dv_total &&
		       a.fr_dv_active == b.fr_dv_active && a.cap_h_start == b.cap_h_start &&
		       a.cap_h_delay == b.cap_h_delay && a.dpll_p == b.dpll_p &&
		       a.dpll_code == b.dpll_code,
	       "%s dh %u h %u v %u: plan differs from the reference", what, dh, win.h_start,
	       win.v_start);
	EXPECT(disp_fsync_ok(&a, &tim) == ref_disp_fsync_ok(&b, &tim), "%s dh %u: frame sync", what,
	       dh);
}

static void test_plan_sweep(void)
{
	uint16_t dh;

	setup_n30();
	for (dh = SWEEP_DH_FIRST; dh <= SWEEP_DH_LAST; dh += SWEEP_DH_STEP)
		compare_plan(dh, "dh sweep");
	for (win.h_start = 0u; win.h_start <= SWEEP_HS_LAST; win.h_start += SWEEP_HS_STEP)
		for (win.v_start = 0u; win.v_start <= SWEEP_VS_LAST; win.v_start++)
			compare_plan(REF_DH_TOTAL, "window sweep");
	setup_n30();
	tim.h_active = WRONG_H_ACTIVE;
	compare_plan(REF_DH_TOTAL, "size error");
	setup_n30();
	tim.pixel_khz = 0u;
	compare_plan(REF_DH_TOTAL, "no clock");
}

int main(void)
{
	test_nf_sweep();
	test_plan_sweep();
	EXPECT(cases > 0u, "cases run");
	return expect_summary("test_disp_plan_ref");
}
