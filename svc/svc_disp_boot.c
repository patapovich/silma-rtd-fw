// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display path service, M1a part: the DPLL part of the panel boot
 * (spec/seq/display_freerun.tsv), asked by the panel service with EV_DISP_BOOT_TIMING /
 * _CLOCK (svc/svc_disp.c answers with EV_STEP), so the M1a write order panel -> display -> panel ->
 * display stays; and the svc_disp_* queries the panel service reads the display through (no scaler
 * or DPLL call of its own). Apart from svc/svc_disp.c because it touches the INT1 gate
 * (kernel/kirq.h), which the host build of the display states does not have.
 */
#include "ip/dpll/dpll.h"
#include "ip/scaler/scaler.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "kernel/kirq.h"
#include "lib/records.h"
#include "panel/panel.h"
#include "svc/svc.h"
#include "svc/svc_disp_int.h"

static struct {
	uint8_t err; /* E_* of the last boot clock step (E_OK = none), read by svc_disp_error() */
#if CHIP_DPLL_STEPS
	bool busy; /* the PLL waits between two steps */
#endif
} boot;

/* the DCLK_UP gate bit of the INT1 handler, written with INT1 masked */
static void gate_dclk(bool up)
{
	k_int1_off();
	k_dclk_up = up; /* bool into the __bit gate: no 1 / 0 spelled out */
	k_int1_on();
}

/*
 * after the CMU poll: DPLL off and on at the panel clock (spec/seq/display_freerun.tsv steps
 * 34-47); the black background and the display CRC restart follow in svc_disp_run(): ip/scaler
 * is BANKED, and a BANKED function must not end with a BANKED call (docs/banking.md)
 */
#if CHIP_DPLL_STEPS
/* a call that comes while the PLL waits makes its next step (disp_boot_busy()) */
void disp_boot_clock(void) BANKED
{
	uint8_t ms;

	if (!boot.busy) {
		gate_dclk(false);
		dpll_power(false);
		dpll_power(true);
		boot.err = E_OK;
	}
	ms = dpll_set_khz_step(panel_dclk_khz());
	boot.busy = ms != STEP_DONE && ms != STEP_FAIL;
	if (boot.busy)
		k_timer_start(TMR_DISP, ms);
	else if (ms == STEP_DONE)
		gate_dclk(true);
	else
		boot.err = E_ARG; /* the PLL cannot make the clock: the panel faults */
}

bool disp_boot_busy(void) BANKED
{
	return boot.busy;
}
#else
void disp_boot_clock(void) BANKED
{
	gate_dclk(false);
	dpll_power(false); /* the DPLL off */
	dpll_power(true);  /* the DPLL on with the panel's analog settings */
	boot.err = E_OK;
	if (dpll_set_khz_step(panel_dclk_khz()) == STEP_DONE) /* the N.F code of the panel clock */
		gate_dclk(true);
	else
		boot.err = E_ARG; /* no N.F code for the clock: gate stays down, the panel faults */
}
#endif

/*
 * Queries of the panel service (kernel-doc at the prototypes in svc/svc.h). Thin on purpose: the
 * panel service never calls ip/scaler or ip/dpll itself (INTERFACES L3: the display path blocks
 * belong to svc_disp), so these few one-line forwards are the whole display interface it sees.
 */
bool svc_disp_running(void)
{
	/* read first, as in the backlight-on check (spec/seq/backlight_on.tsv step 2) */
	bool timing = scaler_running();

	return dpll_is_on() && timing;
}

void svc_disp_dvs_clear(void)
{
	scaler_dvs_clear();
}

bool svc_disp_dvs_seen(void)
{
	return scaler_dvs_seen();
}

uint8_t svc_disp_crc_read(uint8_t XDATA *out6)
{
	return scaler_crc_read(SCALER_CRC_DISPLAY, out6);
}

void svc_disp_background(uint8_t r, uint8_t g, uint8_t b)
{
	scaler_background_colour(r, g, b);
}

uint8_t svc_disp_error(void)
{
	return boot.err;
}
