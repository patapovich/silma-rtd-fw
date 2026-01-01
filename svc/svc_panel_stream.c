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
	}
	k_post(SVC_DISP, EV_PNL_STREAM_OK);
}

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
