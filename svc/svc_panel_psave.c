// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel service, M2 power saving (spec/power/power.md): the receiver service asks for it after
 * PWR_NOSIGNAL_MS without a signal (EV_PNL_SAVE) and ends it at the next stable TMDS clock
 * (EV_PNL_WAKE), or at a key press (EV_PNL_KEYWAKE, BL-164). Saving is the normal panel off
 * (seq/panel_off.tsv) with the panel held off, the same path as the debug hold C5 11 00 (FE23
 * = 1 first, FE21 = 0 last, rule M1A.BL.FIRST); the wake releases only this hold, through OFF_WAIT,
 * so the VCC off minimum T6 and every M1A.VCC.ON condition stay with the off state's own checks
 * (spec/edp/safety.md). No register is written here. Code bank 6 (docs/banking.md): main context,
 * called once per entry and wake, only common code below.
 */
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/records.h"
#include "svc/svc.h"
#include "svc/svc_panel_int.h"
#include "svc/svc_panel_psave.h"

/* true: the panel's off request or hold is the power-saving one (a debug hold is never released) */
static bool XDATA psave_hold;

/* the bring-up of group A after a sleep is under way (power.md P11) */
#if CHIP_SLEEP_DISPLAY
#define GROUP_COMES() (pnl.gone != 0u && pnl.state == PS_GA_DOWN)

/* a group that did not come up at the last wake is tried again */
static void group_retry(void)
{
	if (GROUP_COMES() && pnl.step == S_REST) {
		pnl.off_req = 0u;
		pnl.ga_try = 0u;
		pnl_go(S_GA_UP);
	}
}

/* power.md P11: group A first, when it is off; the OFF state has the wait T6 too */
static bool group_first(void)
{
	if (pnl.gone == 0u)
		return false;
	pnl.ga_try = 0u;
	pnl_set_state(PS_GA_DOWN);
	pnl_go(S_GA_UP);
	return true;
}
#else
#define GROUP_COMES() false
#define group_retry()
#define group_first() false
#endif

/* spec/power/power.md P3 */
static void psave_enter(void)
{
	/*
	 * no off before display group A is up, none over a hold or a clock fault (as C5 11 00);
	 * nor over the fault of another panel, whose wake would switch its supply on again
	 */
	if (GROUP_COMES()) { /* woken, and already to sleep again: off as soon as it is up */
		psave_hold = true;
		pnl.off_req = 1u;
		return;
	}
	if (pnl.state == PS_GA_DOWN || pnl.state == PS_HELD_OFF || pnl.err_clk != 0u ||
	    pnl.safe_run != 0u || pnl.off_req != 0u || pnl.last_err == E_PANEL_ID)
		return;
	psave_hold = true;
	pnl.off_req = 1u;
	if (pnl.idle != 0u && pnl.job == J_NONE)
		(void)pnl_divert(); /* else the next divert point takes it (step end, job end) */
}

/* spec/power/power.md P5: false = no power-saving hold to end */
static bool psave_wake(void)
{
	if (!psave_hold)
		return false;
	psave_hold = false;
	group_retry();
	pnl.bl_free = false; /* the backlight waits for the picture again (design:boot-hold) */
	if (pnl.state == PS_HELD_OFF) {
		pnl.held = 0u;
		pnl.fails = 0u;
		st_m1a[PL_FAILS] = 0u;
		pnl.backoff = 0u;
		k_timer_stop(TMR_PNL);
		if (group_first())
			return true;
		pnl_set_state(PS_OFF_WAIT);
		pnl_go(S_OFFWAIT);
		return true;
	}
	/*
	 * the panel off sequence still running or not yet taken: it ends in OFF_WAIT and the
	 * power-on follows
	 */
	pnl.off_req = 0u;
	pnl.held = 0u;
	return true;
}

void pnl_psave_run(uint8_t ev) BANKED
{
	if (ev == EV_PNL_SAVE)
		psave_enter();
	else if (psave_wake() && ev == EV_PNL_KEYWAKE)
		/*
		 * KW3: no source picture comes, so the backlight does not wait for one (no boot
		 * hold): it comes on after the free-run picture's backlight check
		 */
		pnl.bl_free = true;
}

bool pnl_psave_held(void) BANKED
{
	return psave_hold && pnl.state == PS_HELD_OFF;
}

#if CHIP_SLEEP_DISPLAY
void pnl_group_gone(void) BANKED
{
	if (!k_ga_up)
		return;
	pnl.gone = 1u;
	pnl_gate_ga(0u);
	pnl_gate_tx(0u);
	pnl.cmu_prog = 0u;
	pnl.cmu_locked = 0u;
	/* not last: a banked call at the end becomes a jump (tools/frame_overlay.py) */
	svc_osd_lost();
	pnl_st_flags();
}
#endif
