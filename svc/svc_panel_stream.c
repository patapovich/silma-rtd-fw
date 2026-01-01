// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel service, M1b display handover: the display service publishes the stream of a new plan
 * (svc_stream) and posts EV_DISP_STREAM; the panel service alone calls the eDP verbs (INTERFACES
 * L3), so it writes the stream here and answers with EV_PNL_STREAM_OK in the same pass. The boot
 * backlight hold (design:boot-hold) waits for the first picture of the display service.
 */
#include "ip/edp/edp.h"
#include "kernel/k.h"
#include "lib/records.h"
#include "panel/panel.h" /* t_video_after_bl_off */
#include "svc/svc.h"
#include "svc/svc_panel_int.h"

void pnl_disp_stream(void)
{
	/*
	 * the stream exists only while the video runs: the link trained, video on done; no AUX
	 * read here, the link monitor reads the lane status (spec/seq/disp_stream_update.tsv step
	 * 18)
	 */
	if (pnl_video_running()) {
		edptx_set_stream(&svc_stream.s);
		svc_stream.err = E_OK;
		pnl.plan_stream = true;
	} else {
		svc_stream.err = E_STREAM;
		if (CHIP_DPLL_STEPS) /* the clock is the plan's already: for S_VID_SETUP */
			pnl.plan_stream = true;
	}
	k_post(SVC_DISP, EV_PNL_STREAM_OK);
}

#if CHIP_DPLL_STEPS
/*
 * the idle pattern as long as before the supply goes, 40 ms, as the first
 * images had it at every change of their display clock (loader/first_stream.c)
 */
#define GAP_IDLE_MS 45u

bool svc_panel_gap(void)
{
	svc_stream.gap = true;
	if (pnl_video_running()) {
		pnl.gap_req = true;
		k_post(SVC_PANEL, EV_DISP_GAP);
		return false;
	}
	/* a normal off still has frames on the link (its times before the idle pattern) */
	if (pnl.state == PS_POWERING_OFF)
		return false;
	return pnl.step != S_GAP_IDLE && pnl.step != S_GAP_END;
}

bool pnl_gap(void) BANKED
{
	bool lit = pnl.bl_lit;

	if (!pnl.gap_req)
		return false;
	pnl.gap_req = false;
	if (!svc_stream.gap || !pnl_video_running())
		return false;
	pnl_bl_off();
	pnl.bl_free = false;
	pnl.idle = 0u;
	pnl_set_state(PS_TRAINING); /* on and without frames, as before the first video */
	if (lit)
		pnl_wait_ms(S_GAP_IDLE, panel.t_video_after_bl_off);
	else
		pnl_go(S_GAP_IDLE);
	return true;
}

void pnl_gap_step(void)
{
	if (pnl_divert())
		return;
	if (pnl.step == S_GAP_IDLE) {
		edptx_send_idle();
		pnl_wait_ms(S_GAP_END, GAP_IDLE_MS);
		return;
	}
	pnl_go(S_VID_SETUP); /* which waits for the clock */
}
#endif

bool pnl_bl_hold(void)
{
	if (pnl.bl_free)
		return false;
	if (pnl_since(pnl.video_t) < BL_BOOT_HOLD_MS) {
		pnl_wait_idle(S_BLCHK, (uint16_t)(BL_BOOT_HOLD_MS - pnl_since(pnl.video_t)));
		return true;
	}
	pnl.bl_free = true;
	return false;
}

void pnl_stream_replay(void)
{
	/*
	 * the video-on sequence writes the boot Mvid / MSA / TU; after the handover the DPLL runs
	 * at the plan clock, so a retrain must write the plan stream again or the pixel FIFO over-
	 * / underflows (P9C.A4.err, 11 E_FIFO retrains, then FAULT)
	 */
	if (pnl.plan_stream)
		edptx_set_stream(&svc_stream.s);
}

void pnl_disp_show(void)
{
	/*
	 * the W1C FIFO flags of the DPLL change (DS_SETUP, before DS_STREAM) are no fault of the
	 * shown picture: svc_disp has seen clean frames by now (P9C.A4.err,
	 * F8)
	 */
	edptx_fifo_clear();
	if (pnl.bl_free)
		return;
	pnl.bl_free = true;
	if (pnl.step == S_BLCHK) /* the hold wait ends now */
		pnl_go(S_BLCHK);
}
