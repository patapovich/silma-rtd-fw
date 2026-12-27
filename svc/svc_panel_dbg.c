// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel service, DEBUG part: the panel commands of the debug port (PNL_BG/HOLD/RETRAIN, LAB
 * LAB_PARK..LAB_WRITE through the LAB hook). Release does not link this file; svc/svc_panel_int.h
 * has the hook.
 */
#include "hal/reg.h"
#include "hal/clk.h"
#include "hal/delay.h"
#include "hal/gpio.h"
#include "ip/pwr/pwr_group.h"
#include "ip/edp/edp.h"
#include "ip/edp/aux.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "kernel/kirq.h"
#include "kernel/bootrec.h"
#include "kernel/dbg_cmd.h"
#include "lib/dpcd.h"
#include "lib/records.h"
#include "panel/panel.h"
#include "svc/svc.h"
#include "svc/svc_cmu.h"
#include "svc/svc_panel_int.h"

#if SILMA_BL_PWM && SILMA_BL_HW
#ifdef BOARD_BL_PWM_DIVS
/* C5 14 and C5 15 on a board with a lower frequency at the dark end */
static bool bl_tune_cmd(uint8_t code)
{
	if (code == DBG_CMD_PNL_BL_FREQ)
		bl_pwm_tune(U16(pnl.cmd_arg0, pnl.cmd_arg1), 0u, 0u, pnl.bl_lit);
	else if (code == DBG_CMD_PNL_BL_PULSE)
		bl_pwm_tune(0u, pnl.cmd_arg0, 0u, pnl.bl_lit);
	else
		return false;
	return true;
}
#else
#define bl_tune_cmd(code) ((void)(code), false)
#endif

bool pnl_bl_pwm_cmd(uint8_t code)
{
	if (code != DBG_CMD_PNL_BL_DUTY)
		return bl_tune_cmd(code);
	bl_pwm_set(pnl.cmd_arg0, pnl.bl_lit);
	return true;
}
#elif SILMA_BL_PWM
STATIC_ASSERT(DBG_BL_PULSE_MIN_US == BL_PWM_FLOOR_US, "command and PWM have one pulse floor");

bool pnl_bl_pwm_cmd(uint8_t code)
{
	switch (code) {
	case DBG_CMD_PNL_BL_DUTY:
		bl_pwm_set(pnl.cmd_arg0, pnl.bl_lit);
		return true;
	case DBG_CMD_PNL_BL_FREQ:
		bl_pwm_tune(U16(pnl.cmd_arg0, pnl.cmd_arg1), 0u, 0u, pnl.bl_lit);
		return true;
	case DBG_CMD_PNL_BL_PULSE:
		bl_pwm_tune(0u, pnl.cmd_arg0, pnl.cmd_arg1, pnl.bl_lit);
		return true;
	case DBG_CMD_PNL_BL_SYNC:
		svc_bl_sync(pnl.cmd_arg0);
		return true;
	default:
		return false;
	}
}
#endif

/* the panel commands of the debug port (gate ifbody: DEBUG code outside function bodies) */
void pnl_dbg_cmd(uint8_t code)
{
	switch (code) {
	case DBG_CMD_PNL_BG: /* background colour */
		if (k_dclk_up) {
			svc_disp_background(pnl.cmd_arg0, pnl.cmd_arg1, pnl.cmd_arg2);
			st_m1a[PL_BG] = pnl.cmd_arg0;
			st_m1a[PL_BG_G] = pnl.cmd_arg1;
			st_m1a[PL_BG_B] = pnl.cmd_arg2;
		}
		return;
	case DBG_CMD_PNL_HOLD:
		if (pnl.cmd_arg0 == DBG_PNL_HOLD_OFF) { /* power off and hold */
			if (pnl.state == PS_HELD_OFF || pnl.state == PS_GA_DOWN ||
			    pnl.err_clk != 0u)
				return;
			pnl.off_req = 1u;
		} else { /* release the hold, clear FAULT and the counter */
			if (pnl.state == PS_HELD_OFF ||
			    (pnl.state == PS_FAULT && pnl.err_clk == 0u)) {
				pnl.held = 0u;
				pnl.fails = 0u;
				st_m1a[PL_FAILS] = 0u;
				pnl.backoff = 0u;
				k_timer_stop(TMR_PNL);
				pnl_set_state(PS_OFF_WAIT);
				pnl_go(S_OFFWAIT);
			} else if (pnl.state == PS_OFF || pnl.state == PS_OFF_WAIT) {
				pnl.fails = 0u;
				st_m1a[PL_FAILS] = 0u;
				pnl.backoff = 0u;
				if (pnl.state == PS_OFF_WAIT && pnl.idle != 0u &&
				    pnl.job == J_NONE) {
					k_timer_stop(TMR_PNL);
					pnl_go(S_OFFWAIT);
				}
			}
			return;
		}
		break;
	case DBG_CMD_PNL_RETRAIN: /* retrain now */
		pnl.rt_req = 1u;
		break;
	default:
		if (!pnl_bl_pwm_cmd(code))
			pnl_lab_dbg_take(code); /* LAB_PARK..LAB_WRITE (LAB) */
		return;
	}
	if (pnl.idle != 0u && pnl.job == J_NONE)
		(void)pnl_divert();
}
