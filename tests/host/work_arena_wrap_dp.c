// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Poisoning wrappers of the public verbs of lib/disp_plan.c (tests/host/work_arena_poison.c) */
#include "tests/host/work_arena_poison.h"

uint8_t __wrap_disp_dpll_nf(uint32_t dclk_hz, uint8_t XDATA *post, uint32_t XDATA *code)
{
	arena_poison();
	return __real_disp_dpll_nf(dclk_hz, post, code);
}

uint8_t __wrap_disp_plan_1to1(const struct video_timing XDATA *t,
			      const struct video_window XDATA *w,
			      const struct disp_panel_geom XDATA *g, uint16_t dh_total,
			      struct disp_plan XDATA *plan)
{
	arena_poison();
	return __real_disp_plan_1to1(t, w, g, dh_total, plan);
}

uint8_t __wrap_disp_plan_scaled(const struct video_timing XDATA *t,
				const struct video_window XDATA *w,
				const struct disp_panel_geom XDATA *g,
				const struct mode_decision XDATA *dec, struct disp_plan XDATA *plan)
{
	arena_poison();
	return __real_disp_plan_scaled(t, w, g, dec, plan);
}

uint8_t __wrap_disp_sync_bob(uint16_t lines, uint16_t rest, uint16_t ih_total,
			     struct sync_bob XDATA *b)
{
	arena_poison();
	return __real_disp_sync_bob(lines, rest, ih_total, b);
}

bool __wrap_disp_scale_bob(struct scale_pass XDATA *up)
{
	arena_poison();
	return __real_disp_scale_bob(up);
}

uint8_t __wrap_disp_scale_plan(const struct scale_sizes XDATA *sz, struct scale_pass XDATA *down,
			       struct scale_pass XDATA *up)
{
	arena_poison();
	return __real_disp_scale_plan(sz, down, up);
}

bool __wrap_disp_fsync_ok(const struct disp_plan XDATA *plan, const struct video_timing XDATA *t)
{
	arena_poison();
	return __real_disp_fsync_ok(plan, t);
}

uint32_t __wrap_disp_sync_delay(struct disp_plan XDATA *plan, const struct video_timing XDATA *t,
				const struct disp_panel_geom XDATA *g)
{
	arena_poison();
	return __real_disp_sync_delay(plan, t, g);
}

void __wrap_disp_stream(const struct disp_plan XDATA *plan, const struct dp_link XDATA *link,
			struct dp_stream XDATA *s)
{
	arena_poison();
	__real_disp_stream(plan, link, s);
}
