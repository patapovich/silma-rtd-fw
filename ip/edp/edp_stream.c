// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * eDP transmitter stream rewrite at a display handover (M1b): MSA totals, Mvid and the transfer
 * unit of a new display timing and clock, while the link and the video pattern stay on. Called by
 * the panel service only (INTERFACES L3: it owns ip/edp), on the display service's EV_DISP_STREAM.
 * The boot stream is set up in ip/edp/edp_video.c; this verb writes only the values a plan changes.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/edp/edp.h"
#include "lib/disp_plan.h"
#include "lib/dpcd.h"

/**
 * edptx_set_stream() - write the stream values of a display plan and load them at once
 * @s: MSA totals, Mvid, valid symbols per transfer unit (lib/disp_plan disp_stream)
 *
 * See spec/seq/dpll_plan.tsv. MSA H total (EDPTX_MSA_HTOTAL) and V total (EDPTX_MSA_VTOTAL),
 * then the MSA double-buffer trigger EDPTX_MSA_CTRL MSA = LOAD with WHEN = AT_TRIGGER
 *. Mvid high byte first (EDPTX_MVID_H, _M), then the Mvid / Nvid trigger
 * EDPTX_MN_CTRL DB = LOAD in the firmware M/N mode HWCNT = FIRMWARE. TU
 * valid symbols, whole part and eighths (EDPTX_TU_INT, EDPTX_TU_FRAC). The fields that no plan
 * changes (H / V start, width, sync widths, Nvid, TU size) keep their boot values (video set-up
 * of ip/edp/edp_video.c).
 *
 * Context: main; the display path holds the background forced while this runs. BANKED: code bank 6
 * in the DP builds (spec/build/modules.tsv), HICODE in the others.
 */
void edptx_set_stream(const struct dp_stream XDATA *s) BANKED
{
	reg_wr16be(EDPTX_MSA_HTOTAL_H_REG, s->h_total);
	reg_wr16be(EDPTX_MSA_VTOTAL_H_REG, s->v_total);
	/*
	 * Both triggers apply at the trigger write itself (WHEN = AT_TRIGGER) and
	 * clear themselves (spec rows P9C.B4.db.msa, P9C.A8.mode.db: self-clearing, read 0;
	 *), so no wait or poll follows; the background stays forced until
	 * the display service sees the frames (DS_TUNE), which covers the frame in flight. Each row
	 * is ONE write of both fields (bus order).
	 */
	reg_upd(EDPTX_MSA_CTRL_REG, EDPTX_MSA_CTRL_MSA_MASK | EDPTX_MSA_CTRL_WHEN_MASK,
		EDPTX_MSA_CTRL_MSA_LOAD | EDPTX_MSA_CTRL_WHEN_AT_TRIGGER);
	reg_wr(EDPTX_MVID_H_REG, (uint8_t)(s->mvid >> DP_MVID_HI_SHIFT));
	reg_wr16be(EDPTX_MVID_M_REG, (uint16_t)s->mvid);
	reg_upd(EDPTX_MN_CTRL_REG, EDPTX_MN_CTRL_HWCNT_MASK | EDPTX_MN_CTRL_DB_MASK,
		EDPTX_MN_CTRL_HWCNT_FIRMWARE | EDPTX_MN_CTRL_DB_LOAD);
	reg_wr(EDPTX_TU_INT_REG, s->tu_int);
	reg_upd(EDPTX_TU_FRAC_REG, EDPTX_TU_FRAC_TUD_MASK, s->tu_frac);
}
