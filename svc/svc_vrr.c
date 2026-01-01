// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Variable refresh over HDMI (design:vrr). A source keeps its pixel clock, H total and active
 * size and changes the V blank from frame to frame; in frame sync the display blank follows by
 * itself. What the panel takes is a blank time, so the window of V totals
 * comes from the line rate and the panel's row follow_vblank_max, never from a constant here.
 */
#include "svc/svc_vrr.h"
#include "chip/chip.h"
#include "ip/dp_rx/dp_rx.h"   /* dprx_mode */
#include "ip/scaler/scaler.h" /* scaler_loose */
#include "kernel/k.h"
#include "lib/long_div.h"
#include "lib/policy_limits.h"
#include "lib/settings_values.h"
#include "lib/panel.h"
#include "svc/svc.h"

#define VRR_US_PER_MS 1000u /* unit change, us x kHz / 1000 = clocks */

#if SILMA_VRR
/*
 * a source that leaves the window this many pops within the time is refused. One change to
 * a fixed rate outside it costs POP_AGREE pops, so three such changes are a storm
 */
#define VRR_OUT_POPS 9u
#define VRR_OUT_MS   10000u
/* pops in a row on one timing (about 3 s at two frames of 60 Hz a pop) that end it */
#define VRR_STEADY_POPS 90u

#if SVC_VRR_LOST_LINE
uint8_t XDATA svc_vrr_short;
#endif

#if SILMA_FRAMEMEM
struct svc_vrr_win XDATA svc_vrr_win;
#define vrr svc_vrr_win
#else
static struct svc_vrr_win XDATA vrr;
#endif

#if HDMIRX_VARY_IMAGE
/* pops on one V total (2 s at two frames of 60 Hz a pop) that end svc_vrr_moved */
#define VRR_MOVED_POPS 60u

static struct {
	uint16_t v;   /* V total of the last pop inside the window */
	uint8_t left; /* pops until the source counts as one of a fixed rate */
} XDATA moved;

static void moved_start(void)
{
	moved.v = SVC_IN_HDMI.t.v_total;
	moved.left = 0u;
}

/* one pop inside the window */
static void moved_pop(uint16_t v)
{
	if ((uint16_t)(v - moved.v + VIDEO_VTOTAL_SLACK) > VIDEO_VTOTAL_SLACK + VIDEO_VTOTAL_SLACK)
		moved.left = VRR_MOVED_POPS;
	else if (moved.left != 0u)
		moved.left--;
	moved.v = v;
}

/**
 * svc_vrr_moved() - whether the V total of the followed source moves
 *
 * A source may vary its rate and send no packet about it (design:vrr "What the source says").
 *
 * Return: not 0 = it moved in one of the last VRR_MOVED_POPS pops.
 */
uint8_t svc_vrr_moved(void) BANKED
{
	return moved.left;
}
#else
#define moved_start() ((void)0)
#define moved_pop(v)  ((void)(v))
#endif

/* vrr-window: from vrr.lo to vrr.hi less the blank; one line of measure jitter each end */
#define VRR_LO_ADD (panel.dv_min_full - VIDEO_VTOTAL_SLACK)
#define VRR_HI_SUB (VRR_LO_ADD - VIDEO_VTOTAL_SLACK)

/**
 * svc_vrr_on() - whether the user wants variable refresh
 *
 * Return: 0 with both settings Off.
 */
uint8_t svc_vrr_on(void) BANKED
{
	if (svc_set_get(SV_VRR) != 0u)
		return 1u;
	return svc_set_get(SV_FREESYNC);
}

/* LDIV.q = LDIV.n (us) in whole input lines */
static void vrr_lines(void)
{
	LDIV.n *= SVC_IN_HDMI.t.pixel_khz;
	LDIV.d = SVC_IN_HDMI.t.h_total;
	LDIV.d *= VRR_US_PER_MS;
	long_div_far();
}

/*
 * the window when the panel's height lasts LDIV.q input lines; then LDIV.q = the longest blank in
 * input lines. The shortest frame keeps the blank of the panel's shortest V total (one display
 * line for one input line, more than a smaller input needs)
 */
static void vrr_open(void)
{
	vrr.lo = (uint16_t)LDIV.q + VRR_LO_ADD - panel.v_active;
	LDIV.n = panel.follow_vblank_us;
	vrr_lines();
	vrr.hi = vrr.lo + (uint16_t)LDIV.q + panel.v_active - VRR_HI_SUB;
}

#if SILMA_FRAMEMEM
/*
 * The shortest frame of the panel in input lines: vrr_open() took each line of its blank for one of
 * the input. With bars the display has up to 5.9 lines for one of the input, and 480p and the
 * fields of 1080i, with few lines of blank to spare, were outside of their own window. LDIV.q is
 * kept
 */
static void vrr_low(uint16_t cap_h, uint16_t win_h)
{
	uint16_t q = (uint16_t)LDIV.q;

	LDIV.n = (uint32_t)panel.dv_min_full * cap_h + win_h - 1u; /* rounded up */
	LDIV.d = win_h;
	long_div_far();
	vrr.lo = (uint16_t)LDIV.q - VIDEO_VTOTAL_SLACK;
	LDIV.q = q;
}
#else
#define vrr_low(cap_h, win_h) ((void)(cap_h), (void)(win_h))
#endif

/* 1 = the display follows a frame of @v lines */
static uint8_t vrr_inside(uint16_t v)
{
	if (v < vrr.lo || v > vrr.hi)
		return 0u;
	return 1u;
}

/**
 * svc_vrr_publish() - the timing in SVC_IN_HDMI is about to be published
 *
 * Opens the window of an input shown whole at full height until svc_vrr_plan() knows the plan. A
 * source caught in a long frame, past the tier 1 blank limit of the mode policy but inside the
 * window, gets the V total of that limit: the policy would shrink the picture for it.
 */
void svc_vrr_publish(void) BANKED
{
	uint16_t top;

	vrr.hi = 0u;
	moved_start();
#if SVC_VRR_LOST_LINE
	scaler_loose = svc_vrr_short;
	svc_vrr_short = 0u;
#endif
	if (!svc_vrr_on() || !SVC_IN_HDMI.t.h_total)
		return;
	LDIV.q = SVC_IN_HDMI.t.v_active;
	vrr_open();
	LDIV.n = panel.tier[POLICY_TIER_NOMINAL].vblank_us;
	vrr_lines();
	top = SVC_IN_HDMI.t.v_active + (uint16_t)LDIV.q;
	if (SVC_IN_HDMI.t.v_total > top && SVC_IN_HDMI.t.v_total <= vrr.hi)
		SVC_IN_HDMI.t.v_total = top;
}

/**
 * svc_vrr_open() - whether the display follows the published timing
 *
 * Return: 1 = its lock was published with a window.
 */
uint8_t svc_vrr_open(void) BANKED
{
	if (!svc_input_hdmi_counts() || !vrr.hi)
		return 0u;
	return 1u;
}

/**
 * svc_vrr_plan() - the window of a new display plan
 * @cap_h: captured input lines
 * @win_h: display lines they are shown on
 *
 * A display line lasts @cap_h / @win_h lines of the input.
 *
 * Return: DV total of the longest frame, 0 = the display follows nothing (a fixed rate).
 */
uint16_t svc_vrr_plan(uint16_t cap_h, uint16_t win_h) BANKED
{
	if (!svc_input_hdmi_counts() || !vrr.hi)
		return 0u;
	vrr.hi = 0u;
	if (!svc_vrr_on()) /* Off since the publish */
		return 0u;
	LDIV.n = panel.v_active;
	LDIV.n *= cap_h;
	LDIV.d = win_h;
	long_div_far();
	vrr_open();
	vrr_low(cap_h, win_h);
	LDIV.n = LDIV.q;
	LDIV.n *= win_h;
	LDIV.d = cap_h;
	long_div_far();
	return (uint16_t)LDIV.q + panel.v_active;
}

/**
 * svc_vrr_fold() - a pop inside the window shows the held timing
 * @pop: the newest pop; its V total becomes the published one when the display follows it
 *
 * A pop of the same mode outside the window keeps its V total (the glitch class parks the
 * picture) and counts for svc_vrr_storm().
 */
void svc_vrr_fold(struct video_timing XDATA *pop) BANKED
{
	if (!vrr.hi)
		return;
#if SVC_VRR_LOST_LINE
	if (pop->v_active & 1u) { /* its first line is missing, svc_hdmi.c rx_vary_whole() */
		pop->v_active++;
		if (scaler_loose == 0u && pop->v_active == SVC_IN_HDMI.t.v_active)
			scaler_watchdog_loosen();
	}
#endif
	if (vrr_inside(pop->v_total)) {
		moved_pop(pop->v_total);
		pop->v_total = SVC_IN_HDMI.t.v_total;
		return;
	}
	if (pop->h_total != SVC_IN_HDMI.t.h_total) /* another mode */
		return;
	if (!vrr.out || (uint16_t)(k_now16() - vrr.u.t_out) >= VRR_OUT_MS) {
		vrr.out = 0u;
		vrr.u.t_out = k_now16();
	}
	vrr.out++;
}

/**
 * svc_vrr_storm() - whether the source leaves the window again and again
 *
 * Return: 1 = refuse the input (the count starts again), 0 = go on.
 */
uint8_t svc_vrr_storm(void) BANKED
{
	if (vrr.out < VRR_OUT_POPS)
		return 0u;
	vrr.out = 0u;
	vrr.steady = 0u;
	return 1u;
}

/**
 * svc_vrr_settled() - whether a refused source came to rest
 * @v: V total of the newest pop
 *
 * Return: 1 after VRR_STEADY_POPS pops in a row inside the window, or on one V total.
 */
uint8_t svc_vrr_settled(uint16_t v) BANKED
{
	if (vrr_inside(v))
		v = vrr.lo;
	if ((uint16_t)(v - vrr.u.last + VIDEO_VTOTAL_SLACK) >
	    VIDEO_VTOTAL_SLACK + VIDEO_VTOTAL_SLACK)
		vrr.steady = 0u;
	vrr.u.last = v;
	vrr.steady++;
	if (vrr.steady < VRR_STEADY_POPS)
		return 0u;
	return 1u;
}
#else
/**
 * svc_vrr_open() - whether the display follows the published timing
 *
 * Return: not 0 = the DP input is shown and its V blank may change.
 */
uint8_t svc_vrr_open(void) BANKED
{
	if (svc_input_named() != SVC_NAMED_DP || dprx_mode.state != DPRX_MODE_OK)
		return 0u;
	return dprx_mode.vary;
}

/**
 * svc_vrr_plan() - the longest frame of a new display plan
 * @cap_h: captured input lines
 * @win_h: display lines they are shown on
 *
 * Return: DV total of the longest frame, 0 = the display follows nothing (a fixed rate).
 */
uint16_t svc_vrr_plan(uint16_t cap_h, uint16_t win_h) BANKED
{
	if (svc_vrr_open() == 0u)
		return 0u;
	/* the blank in display lines: its clocks by those of an input line, times the scaling */
	LDIV.n = panel.follow_vblank_us * CHIP_MEAS_CLK_KHZ;
	LDIV.d = VRR_US_PER_MS;
	long_div_far(); /* the longest blank the panel takes, in clocks of h_period */
	LDIV.n = LDIV.q * win_h;
	LDIV.d = (uint32_t)svc_in_dp.t.h_period * cap_h;
	long_div_far();
	return (uint16_t)LDIV.q + panel.v_active;
}
#endif
