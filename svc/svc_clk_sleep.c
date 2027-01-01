// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Clock service, power saving part (spec/power/power.md P10, seq/clock_save.tsv): while the
 * receiver sleeps the block clocks and the MCU run from the crystal and the M2PLL is off. The
 * receiver service stops the PLL after its power groups went off and starts it before they come up;
 * a key wake starts it before the display clock. In a DP build only while no source is attached to
 * the USB-C port, whose CC and PD block runs from the internal oscillator: an attach is seen
 * without the PLL. Not while an update session is open (svc/svc_upd.h): a sector CRC takes six
 * times as long on the crystal, longer than the host waits for it.
 */
#include "hal/clk.h"
#include "hal/delay.h"
#include "ip/edp/edp.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "svc/svc.h"
#include "svc/svc_cec.h"
#include "svc/svc_upd.h"

/*
 * the crystal profile's delay loops from the RUN profile's: 87698 / 14318 kHz = 6.1,
 * rounded down, so a wait gets longer and never shorter
 */
#define RUN_TO_XTAL ((uint16_t)(CHIP_MCU_RUN_KHZ / CHIP_XTAL_KHZ))

/* the delay calibration of the RUN clock while the PLL is off; 0 = the PLL is not stopped */
static uint16_t XDATA loops_run;

void svc_clk_sleep(void) BANKED
{
	if (k_get_clock() != CLK_PROFILE_RUN || svc_cec_listens())
		return;
	if (svc_upd_hold())
		return;
	edp_sysclk_xtal();
	(void)edp_gdiclk_xtal();
	clk_pll_stop();
	loops_run = hal_loops5;
	hal_loops5_set((uint16_t)(loops_run / RUN_TO_XTAL + 1u));
	k_set_clock(CLK_PROFILE_XTAL);
	st_put16(ST_RELOAD, T2_RELOAD_XTAL);
}

bool svc_clk_wake(void) BANKED
{
	if (loops_run == 0u)
		return true;
	if (!clk_pll_resume()) {
		st_set_error(ERR_M2PLL);
		return false;
	}
	hal_loops5_set(loops_run);
	loops_run = 0u;
	k_set_clock(CLK_PROFILE_RUN);
	st_put16(ST_RELOAD, T2_RELOAD_RUN);
	edp_sysclk_select();
	edp_gdiclk_select();
	return true;
}
