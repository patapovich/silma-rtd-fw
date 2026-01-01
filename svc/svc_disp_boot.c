// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display path service, M1a part: the DPLL part of the panel boot
 * (seq/display_freerun.tsv), asked by the panel service with EV_DISP_BOOT_TIMING /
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
#include "lib/panel.h"
#include "svc/svc.h"
#include "svc/svc_disp_int.h"

static struct {
	uint8_t err; /* E_* of the last boot clock step (E_OK = none), read by svc_disp_error() */
#if CHIP_DPLL_STEPS
	uint8_t job;  /* CLOCK_BOOT or CLOCK_PLAN: the PLL waits between two steps */
	uint8_t wait; /* ms from tick @t to its next step */
	uint16_t t;
	bool due; /* the clock @khz of a plan is still to be set */
	uint32_t khz;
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
 * after the CMU poll: DPLL off and on at the panel clock (seq/display_freerun.tsv steps
 * 34-47); the black background and the display CRC restart follow in svc_disp_run(): ip/scaler
 * is BANKED, and a BANKED function must not end with a BANKED call (docs/banking.md)
 */
#if CHIP_DPLL_STEPS
/* a step of the PLL towards @khz (the first one takes it), and the tick of its wait */
static void clock_go(uint32_t khz)
{
	boot.wait = dpll_set_khz_step(khz);
	boot.t = k_now16();
}

#if CHIP_SLEEP_DISPLAY
/* a wake: the clock of before the sleep, its fine tune too: a held plan may be shown */
static bool clock_again(void)
{
	if (!svc_stream.beside)
		return false;
	boot.wait = dpll_again();
	boot.t = k_now16();
	return boot.wait != 0u;
}
#else
#define clock_again() false
#endif

/* a plan's clock on the way is dropped: its timing is gone too (EV_DISP_BOOT_TIMING) */
void disp_boot_clock(void) BANKED
{
	boot.due = false;
	boot.err = E_OK;
	boot.job = CLOCK_BOOT;
	gate_dclk(false);
	if (clock_again())
		return;
	dpll_power(false);
	dpll_power(true);
	clock_go(panel_dclk_khz());
}

void disp_clock_plan(uint32_t khz) BANKED
{
	boot.khz = khz;
	boot.due = true;
}

/* the first step of a plan's clock; false = the panel still shows frames */
static bool clock_begin(void)
{
	if (!dpll_in_place(boot.khz)) {
		if (!svc_panel_gap())
			return false;
		gate_dclk(false);
	}
	boot.due = false;
	boot.job = CLOCK_PLAN;
	clock_go(boot.khz);
	return true;
}

uint8_t disp_clock_step(void) BANKED
{
	uint8_t end = boot.job;

	if (end == CLOCK_REST) {
		if (!boot.due)
			return CLOCK_REST;
		if (!clock_begin())
			return CLOCK_BUSY;
		end = CLOCK_PLAN;
	} else if ((uint16_t)(k_now16() - boot.t) > boot.wait) {
		clock_go(boot.khz); /* only the first step looks at the clock */
	} else {
		return CLOCK_BUSY;
	}
	if (boot.wait != STEP_DONE && boot.wait != STEP_FAIL)
		return CLOCK_BUSY;
	boot.job = CLOCK_REST;
	if (boot.wait == STEP_FAIL && end == CLOCK_BOOT)
		boot.err = E_ARG; /* the panel faults */
	else if (boot.wait == STEP_FAIL)
		end = CLOCK_FAIL;
	/* a refused clock leaves the one of before as it was, and there may be none */
	if (dpll_code() != 0u)
		gate_dclk(true);
	return end;
}

bool disp_clock_busy(void) BANKED
{
	return boot.due || boot.job != CLOCK_REST;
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
	/* read first, as in the backlight-on check (seq/backlight_on.tsv step 2) */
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
