/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef TESTS_HOST_REF_DISP_PLAN_REF_H
#define TESTS_HOST_REF_DISP_PLAN_REF_H
/*
 * The readable reference plan math (tests/host/ref/disp_plan_ref.c, bench-proven form of 0ffc447)
 * under ref_ names; same contracts as the functions of lib/disp_plan.h.
 */
#include "lib/disp_plan.h"

uint8_t ref_disp_dpll_nf(uint32_t dclk_hz, uint8_t XDATA *post, uint32_t XDATA *code);
uint8_t ref_disp_plan_1to1(const struct video_timing XDATA *t, const struct video_window XDATA *w,
			   const struct disp_panel_geom XDATA *g, uint16_t dh_total,
			   struct disp_plan XDATA *plan);
bool ref_disp_fsync_ok(const struct disp_plan XDATA *plan, const struct video_timing XDATA *t);
uint32_t ref_disp_sync_delay(struct disp_plan XDATA *plan, const struct video_timing XDATA *t,
			     const struct disp_panel_geom XDATA *g);
void ref_disp_stream(const struct disp_plan XDATA *plan, const struct dp_link XDATA *link,
		     struct dp_stream XDATA *s);

#endif
