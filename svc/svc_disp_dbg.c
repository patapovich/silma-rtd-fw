// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display fields of the HR block (DEBUG builds only; svc/svc_disp_dbg.h). Written through the
 * block writers of svc/svc_hdmi_hr.c, which clears the whole block at the receiver's start.
 */
#include "lib/records.h"
#include "svc/svc_disp_dbg.h"
#include "svc/svc_hdmi_hr.h"
#include "ip/scaler/scaler.h"

/* unit of HR_DISP_PLAN_CK: 10 kHz keeps the panel range in 16 bits */
#define HR_CK_HZ 10000UL
/* the high half of a 32-bit value (a unit split, not a hardware value) */
#define HALF_BITS 16u
/* bytes of the high half of a 32-bit HR field (a unit split, not a hardware value) */
#define HALF_BYTES 2u
/* crc_len: bytes of one CRC copy (HR fields crc_i 89-8E, crc_m 8F-94) */
#define HR_CRC_LEN (HR_DISP_CRC_M - HR_DISP_CRC_I)

static struct {
	uint8_t sticky; /* SCALER_FAULT_* ORed since boot */
	bool shown;     /* HR_DISP_T_SHOW written */
	uint8_t seq;    /* HR_DISP_CRC_SEQ */
	uint8_t crc[HR_CRC_LEN];
} XDATA hrd;

void disp_hr_state(uint8_t state, uint8_t err) BANKED
{
	hr_put8(HR_DISP_STATE, state);
	hr_put8(HR_DISP_ERROR, err);
}

void disp_hr_plan(const struct disp_plan XDATA *plan) BANKED
{
	hr_put16(HR_DISP_PLAN_DH, plan->dh_total);
	hr_put16(HR_DISP_PLAN_DV, plan->dv_total);
	hr_put16(HR_DISP_PLAN_CK, (uint16_t)(plan->dclk_hz / HR_CK_HZ));
	hr_put16(HR_DISP_CAP_H, plan->cap_h_start);
	hr_put16(HR_DISP_CAP_V, plan->cap_v_start);
	hr_put16(HR_DISP_WIN_W, plan->win_w);
	hr_put16(HR_DISP_WIN_H, plan->win_h);
}

/* the step of the pass that scales one axis (scale-up first), 0 = the axis bypasses both */
static uint32_t disp_hr_factor(const struct scale_pass XDATA *down,
			       const struct scale_pass XDATA *up, uint8_t axis)
{
	if (up->on[axis])
		return up->factor[axis];
	if (down->on[axis])
		return down->factor[axis];
	return 0u;
}

/* 3 bytes, high byte first (spec/video/hr_disp.tsv scale_h / scale_v) */
static void disp_hr_put24(uint8_t off, uint32_t v)
{
	hr_put8(off, (uint8_t)(v >> HALF_BITS));
	hr_put16((uint8_t)(off + 1u), (uint16_t)v);
}

/* 4 bytes, high byte first (spec/video/hr_disp.tsv plan_meas / plan_lim_lo / plan_lim_hi) */
static void disp_hr_put32(uint8_t off, uint32_t v)
{
	hr_put16(off, (uint16_t)(v >> HALF_BITS));
	hr_put16((uint8_t)(off + HALF_BYTES), (uint16_t)v);
}

void disp_hr_scale(const struct scale_pass XDATA *down, const struct scale_pass XDATA *up) BANKED
{
	disp_hr_put24(HR_DISP_SCALE_H, disp_hr_factor(down, up, SCALE_H));
	disp_hr_put24(HR_DISP_SCALE_V, disp_hr_factor(down, up, SCALE_V));
}

void disp_hr_policy(const struct mode_decision XDATA *dec) BANKED
{
	hr_put8(HR_DISP_PLAN_PATH, dec->path);
	hr_put8(HR_DISP_PLAN_TIER, dec->tier);
	hr_put8(HR_DISP_PLAN_REASON, dec->reason);
	hr_put16(HR_DISP_WIN_X, dec->win_x);
	hr_put16(HR_DISP_WIN_Y, dec->win_y);
	hr_put8(HR_DISP_PLAN_UNIT, dec->unit);
	disp_hr_put32(HR_DISP_PLAN_MEAS, dec->meas);
	disp_hr_put32(HR_DISP_PLAN_LIM_LO, dec->lim_lo);
	disp_hr_put32(HR_DISP_PLAN_LIM_HI, dec->lim_hi);
}

void disp_hr_dpll(uint32_t code) BANKED
{
	hr_put16(HR_DISP_DPLL_HI, (uint16_t)(code >> HALF_BITS));
	hr_put16(HR_DISP_DPLL_LO, (uint16_t)code);
}

void disp_hr_fine(uint8_t res, int16_t steps) BANKED
{
	hr_put8(HR_DISP_FINE_RES, res);
	hr_put16(HR_DISP_FINE_STEPS, (uint16_t)steps);
	hr_inc8(HR_DISP_FINE_RUNS);
}

void disp_hr_faults(uint8_t faults) BANKED
{
	hrd.sticky |= faults;
	hr_put8(HR_DISP_FAULTS, faults);
	hr_put8(HR_DISP_STICKY, hrd.sticky);
}

void disp_hr_inc(uint8_t off) BANKED
{
	hr_inc8(off);
}

void disp_hr_time(uint8_t off) BANKED
{
	if (off == HR_DISP_T_SHOW) {
		if (hrd.shown)
			return;
		hrd.shown = true;
	}
	hr_time(off);
}

void disp_hr_black(bool start) BANKED
{
	hr2_black(start);
}

/* one CRC point into HR bytes off .. off + 5 */
static void disp_hr_crc_put(uint8_t which, uint8_t off)
{
	uint8_t i;

	if (scaler_crc_read(which, hrd.crc) != E_OK)
		return;
	for (i = 0; i < HR_CRC_LEN; i++)
		hr_put8(off + i, hrd.crc[i]);
}

void disp_hr_crc_copy(void) BANKED
{
	hrd.seq++; /* odd: the copy is being written (seq is even between copies) */
	hr_put8(HR_DISP_CRC_SEQ, hrd.seq);
	disp_hr_crc_put(SCALER_CRC_INPUT, HR_DISP_CRC_I);
	disp_hr_crc_put(SCALER_CRC_MEMORY, HR_DISP_CRC_M);
	hrd.seq++; /* even: whole */
	hr_put8(HR_DISP_CRC_SEQ, hrd.seq);
}
