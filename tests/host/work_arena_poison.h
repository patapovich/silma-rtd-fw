/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Host proof of the work arena rule (lib/work_arena.h), see tests/host/work_arena_poison.c: the
 * real public verbs of the arena's users (ld --wrap=<verb> names them __real_<verb>) and their
 * wrappers, which poison the arena first. tests/host/work_arena_wrap_mp.c wraps lib/mode_policy.c,
 * tests/host/work_arena_wrap_dp.c wraps lib/disp_plan.c, tests/host/work_arena_wrap_upd.c the
 * image updater's entries that its glue svc/svc_upd.c calls; a test links the ones of the users it
 * links.
 */
#ifndef SILMA_TESTS_HOST_WORK_ARENA_POISON_H
#define SILMA_TESTS_HOST_WORK_ARENA_POISON_H

#include "lib/disp_plan.h"
#include "lib/dp_clk.h"
#include "lib/dp_msa.h"
#include "lib/mode_policy.h"

/* fill the arena with the byte of SILMA_ARENA_POISON (hex, default A5) */
void arena_poison(void);

void __real_mode_policy_start(const struct policy_in XDATA *in, uint8_t aspect,
			      const struct policy_panel XDATA *panel);
void __wrap_mode_policy_start(const struct policy_in XDATA *in, uint8_t aspect,
			      const struct policy_panel XDATA *panel);
uint8_t __real_mode_policy_decide(const struct policy_in XDATA *in, uint8_t aspect,
				  const struct policy_panel XDATA *panel,
				  struct mode_decision XDATA *out);
uint8_t __wrap_mode_policy_decide(const struct policy_in XDATA *in, uint8_t aspect,
				  const struct policy_panel XDATA *panel,
				  struct mode_decision XDATA *out);
uint8_t __real_disp_dpll_nf(uint32_t dclk_hz, uint8_t XDATA *post, uint32_t XDATA *code);
uint8_t __wrap_disp_dpll_nf(uint32_t dclk_hz, uint8_t XDATA *post, uint32_t XDATA *code);
uint8_t __real_disp_plan_1to1(const struct video_timing XDATA *t,
			      const struct video_window XDATA *w,
			      const struct disp_panel_geom XDATA *g, uint16_t dh_total,
			      struct disp_plan XDATA *plan);
uint8_t __wrap_disp_plan_1to1(const struct video_timing XDATA *t,
			      const struct video_window XDATA *w,
			      const struct disp_panel_geom XDATA *g, uint16_t dh_total,
			      struct disp_plan XDATA *plan);
uint8_t __real_disp_plan_scaled(const struct video_timing XDATA *t,
				const struct video_window XDATA *w,
				const struct disp_panel_geom XDATA *g,
				const struct mode_decision XDATA *dec,
				struct disp_plan XDATA *plan);
uint8_t __wrap_disp_plan_scaled(const struct video_timing XDATA *t,
				const struct video_window XDATA *w,
				const struct disp_panel_geom XDATA *g,
				const struct mode_decision XDATA *dec,
				struct disp_plan XDATA *plan);
uint8_t __real_disp_sync_bob(uint16_t lines, uint16_t rest, uint16_t ih_total,
			     struct sync_bob XDATA *b);
uint8_t __wrap_disp_sync_bob(uint16_t lines, uint16_t rest, uint16_t ih_total,
			     struct sync_bob XDATA *b);
bool __real_disp_scale_bob(struct scale_pass XDATA *up);
bool __wrap_disp_scale_bob(struct scale_pass XDATA *up);
uint8_t __real_disp_scale_plan(const struct scale_sizes XDATA *sz, struct scale_pass XDATA *down,
			       struct scale_pass XDATA *up);
uint8_t __wrap_disp_scale_plan(const struct scale_sizes XDATA *sz, struct scale_pass XDATA *down,
			       struct scale_pass XDATA *up);
bool __real_disp_fsync_ok(const struct disp_plan XDATA *plan, const struct video_timing XDATA *t);
bool __wrap_disp_fsync_ok(const struct disp_plan XDATA *plan, const struct video_timing XDATA *t);
uint32_t __real_disp_sync_delay(struct disp_plan XDATA *plan, const struct video_timing XDATA *t,
				const struct disp_panel_geom XDATA *g);
uint32_t __wrap_disp_sync_delay(struct disp_plan XDATA *plan, const struct video_timing XDATA *t,
				const struct disp_panel_geom XDATA *g);
void __real_disp_stream(const struct disp_plan XDATA *plan, const struct dp_link XDATA *link,
			struct dp_stream XDATA *s);
void __wrap_disp_stream(const struct disp_plan XDATA *plan, const struct dp_link XDATA *link,
			struct dp_stream XDATA *s);
void __real_upd_ci_start(void);
void __wrap_upd_ci_start(void);
bool8_t __real_upd_ci_ready(void);
bool8_t __wrap_upd_ci_ready(void);
uint8_t __real_upd_ci_serve(const uint8_t XDATA *p, uint8_t n);
uint8_t __wrap_upd_ci_serve(const uint8_t XDATA *p, uint8_t n);
bool8_t __real_upd_ci_open(void);
bool8_t __wrap_upd_ci_open(void);
void __real_upd_ci_abort(void);
void __wrap_upd_ci_abort(void);
uint8_t __real_upd_confirm(uint32_t id);
uint8_t __wrap_upd_confirm(uint32_t id);

/* lib/dp_clk.c */
bool __real_dp_clk_plan(const struct video_timing XDATA *t, uint8_t link_bw, uint8_t depth,
			struct dp_clk XDATA *c);
bool __wrap_dp_clk_plan(const struct video_timing XDATA *t, uint8_t link_bw, uint8_t depth,
			struct dp_clk XDATA *c);

/* lib/dp_msa.c */
uint32_t __real_dp_msa_pixel_khz(uint8_t link_bw, uint32_t mvid, uint32_t nvid);
uint32_t __wrap_dp_msa_pixel_khz(uint8_t link_bw, uint32_t mvid, uint32_t nvid);
uint8_t __real_dp_msa_check(const struct dp_msa XDATA *m, uint8_t link_bw, uint8_t lanes,
			    struct video_timing XDATA *t);
uint8_t __wrap_dp_msa_check(const struct dp_msa XDATA *m, uint8_t link_bw, uint8_t lanes,
			    struct video_timing XDATA *t);
uint8_t __real_dp_msa_refusal(uint8_t why, const struct dp_msa XDATA *m, uint8_t link_bw,
			      uint8_t lanes, struct mode_decision XDATA *d);
uint8_t __wrap_dp_msa_refusal(uint8_t why, const struct dp_msa XDATA *m, uint8_t link_bw,
			      uint8_t lanes, struct mode_decision XDATA *d);

#endif /* SILMA_TESTS_HOST_WORK_ARENA_POISON_H */
