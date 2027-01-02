// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display path service, power saving part (spec/power/power.md P7, P8): the display clock stops
 * while the panel is off for the saving and starts again before every wake. A part of svc_disp in
 * its own code bank: the receiver's power part (svc/svc_hdmi_pwr.c) calls it, main context only; it
 * calls the common area and BANKED entries.
 */
#include "ip/dpll/dpll.h"
#include "kernel/kirq.h"
#include "kernel/kshared.h"
#include "svc/svc.h"
#include "svc/svc_disp_int.h" /* disp_clock_busy */
#include "svc/svc_panel_psave.h"

/* the DCLK_UP gate of the INT1 handler changes with INT1 masked, as in svc/svc_disp_boot.c */
bool svc_disp_sleep(void) BANKED
{
	if (disp_clock_busy())
		return false;
	/* k_dclk_up false: stopped already, or no display clock since the boot */
	if (!k_dclk_up)
		return true;
	if (!pnl_psave_held() || !svc_osd_at_rest())
		return false;
	/* P11: the frame memory to sleep first, but not out of its start */
	if (CHIP_SLEEP_DISPLAY && !svc_mem_sleep())
		return false;
	k_int1_off();
	k_dclk_up = 0;
	dpll_sleep();
	k_int1_on();
	return true;
}

void svc_disp_wake(void) BANKED
{
	/* a key wake: the RUN clock first, the panel's power-on needs it (power.md P10) */
	(void)svc_clk_wake();
	svc_mem_wake();
	/* P11: the group was off: the panel service sets the display clock up as after a start */
	if (CHIP_SLEEP_DISPLAY && !k_ga_up)
		return;
	if (k_dclk_up || !dpll_wake())
		return;
	k_int1_off();
	k_dclk_up = 1;
	k_int1_on();
}
