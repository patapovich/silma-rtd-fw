/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Display path service: state numbers (docs/disp_states.md) and the display fields of the HR
 * block of the debug view (svc/svc_hdmi_hr.h owns the block; HR_VERSION 2 adds these). DEBUG builds
 * link svc/svc_disp_dbg.c, release builds get empty macros (gate ifbody: no #if in a
 * function).
 */
#ifndef SILMA_SVC_SVC_DISP_DBG_H
#define SILMA_SVC_SVC_DISP_DBG_H

#include "port/compiler.h"
#include "lib/disp_plan.h"
#include "lib/mode_policy.h"
#include "svc/hr_disp.h"      /* HR_DISP_*: spec/video/hr_disp.tsv */
#include "svc/svc_disp_int.h" /* DS_* */
#include "ip/scaler/scaler.h" /* struct scaler_capture */

#ifndef SILMA_LAB
#define SILMA_LAB 0
#endif

#if SILMA_DEBUG
/**
 * disp_hr_state() - put the display state and its last error into the HR block
 * @state: DS_*
 * @err: E_* (E_OK = none)
 * Context: main context.
 */
void disp_hr_state(uint8_t state, uint8_t err) BANKED;

/**
 * disp_hr_plan() - put the plan in use into the HR block (totals, clock, capture starts)
 * @plan: a plan of disp_plan_1to1() that returned E_OK
 * Context: main context.
 */
void disp_hr_plan(const struct disp_plan XDATA *plan) BANKED;

/**
 * disp_hr_policy() - put the path, tier, reason and window start of a decision into the HR block
 * @dec: the decision of mode_policy_decide() (also when it refused: the reason is then set)
 *
 * HR plan_path / plan_tier / plan_reason / win_x / win_y and the refusal facts plan_unit /
 * plan_meas / plan_lim_lo / plan_lim_hi (spec/video/hr_disp.tsv, design:refusal-facts; unit 0
 * with a plan); after a refusal win_x / win_y keep the last accepted window. Context: main
 * context (DS_PLAN).
 */
void disp_hr_policy(const struct mode_decision XDATA *dec) BANKED;

/**
 * disp_hr_scale() - put the H and V scale factors written to the scaler into the HR block
 * @down: the scale-down pass
 * @up: the scale-up pass
 *
 * Per axis the factor of the pass that scales it (scale-up first), 0 when both bypass (1:1).
 * Context: main context, after scaler_scaling().
 */
void disp_hr_scale(const struct scale_pass XDATA *down, const struct scale_pass XDATA *up) BANKED;

/**
 * disp_hr_dpll() - put the DPLL N.F code written last into the HR block
 * @code: N.F register code (dpll_code())
 * Context: main context.
 */
void disp_hr_dpll(uint32_t code) BANKED;

/**
 * disp_hr_fine() - put the result of a display clock fine tune into the HR block
 * @res: HR_DISP_FINE_TRIM (trim written), HR_DISP_FINE_READ (region counts refused) or
 *       HR_DISP_FINE_MATH (the tune math refused)
 * @steps: N.F code steps written (0 unless HR_DISP_FINE_TRIM)
 *
 * HR fine_res and fine_steps, fine_runs one up (spec/video/hr_disp.tsv, design:display-path fine
 * tune). Context: main context (DS_TUNE).
 */
void disp_hr_fine(uint8_t res, int16_t steps) BANKED;

/**
 * disp_hr_faults() - put the faults of one monitor pass into the HR block (newest and sticky OR)
 * @faults: SCALER_FAULT_* bits
 * Context: main context.
 */
void disp_hr_faults(uint8_t faults) BANKED;

/**
 * disp_hr_inc() - add one to an 8-bit display counter of the HR block (stops at its top)
 * @off: HR_DISP_LOSSES, _RETURNS, _TRIPS or _TUNES
 * Context: main context.
 */
void disp_hr_inc(uint8_t off) BANKED;

/**
 * disp_hr_time() - put the uptime into a time field of the HR block
 * @off: HR_DISP_T_SHOW (first time only), HR_DISP_T_LOSS or HR_DISP_T_BACK
 * Context: main context.
 */
void disp_hr_time(uint8_t off) BANKED;

/**
 * disp_hr_black() - open or close the HR2 black period (black_ms, black_max_ms)
 * @start: true at every park (glitch or quiet), false when the picture shows
 *
 * The display service reaches the HR2 block only through this hook (no service-to-service
 * header).
 *
 * Context: main context.
 */
void disp_hr_black(bool start) BANKED;

/**
 * disp_hr_crc_arm() - start the input and memory picture CRC (at the first picture of a plan)
 *
 * The bench proof of B1b.3: at 1:1 both equal the values of the reference firmware.
 * A macro, not a BANKED function: since ip/scaler is banked its CRC start is BANKED, and a
 * BANKED function must not end with a BANKED call (docs/banking.md, 'ljmp sdcc_banked_jump').
 * Context: main context.
 */
#define disp_hr_crc_arm() \
	((void)scaler_crc_start(SCALER_CRC_INPUT), (void)scaler_crc_start(SCALER_CRC_MEMORY))

/**
 * disp_hr_crc_copy() - copy the input and memory CRC into HR 89-94 under the sequence byte 88
 *
 * The sequence byte is odd while the copy is written and even when it is whole.
 * Context: main context (the 1 s monitor of DS_ACTIVE).
 */
void disp_hr_crc_copy(void) BANKED;
#else
#define disp_hr_state(s, e) ((void)(s), (void)(e))
#define disp_hr_plan(p)     ((void)(p))
#define disp_hr_policy(d)   ((void)(d))
#define disp_hr_scale(d, u) ((void)(d), (void)(u))
#define disp_hr_dpll(c)     ((void)(c))
#define disp_hr_fine(r, s)  ((void)(r), (void)(s))
#define disp_hr_faults(f)   ((void)(f))
#define disp_hr_inc(o)      ((void)(o))
#define disp_hr_time(o)     ((void)(o))
#define disp_hr_black(s)    ((void)(s))
#define disp_hr_crc_arm()   ((void)0)
#define disp_hr_crc_copy()  ((void)0)
#endif

#endif /* SILMA_SVC_SVC_DISP_DBG_H */
