// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel service, LAB part (SILMA_LAB=1, spec/edp/lab.md): the options record, the parked state
 * LAB_PARK and the commands LAB_PARK..LAB_WRITE. Release does not link this file;
 * svc/svc_panel_int.h has the hooks.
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
#include "svc/svc_lab.h"
#include "svc/svc_panel_int.h"

/* LAB (spec/edp/lab.md) */
static uint8_t XDATA lab_opts; /* options in effect this boot */
/* an option in effect, a written LAB_WRITE row or a LAB_CMU restart (status PL_FLAGS2 bit 5) */
static uint8_t XDATA lab_dirty;
/* LAB_PARK(PARK) taken: park at the next point (pnl_lab_park_point) */
static uint8_t XDATA lab_park_req;
/* s until the park ends (120 s after the entry or the last LAB command) */
static uint8_t XDATA lab_park_left;
/* the LAB command that runs (LAB_AUX, LAB_CMU, LAB_WRITE), 0 = none */
static uint8_t XDATA lab_cmd;
static uint8_t XDATA lab_arg;
static uint8_t XDATA lab_lo;
static uint8_t XDATA lab_hi;
static uint8_t XDATA lab_v;
static uint8_t XDATA lab_go; /* LAB_AUX: the probe has started */
/* the running command waits for a side job or the AUX engine: EV_CMD after the next other event */
static uint8_t XDATA lab_wait_job;

/**
 * pnl_lab_opt() - an option bit @b of this boot is in effect
 * @b: the option bit (LABO_*)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
bool pnl_lab_opt(uint8_t b) BANKED
{
	return (lab_opts & b) != 0u;
}

/**
 * pnl_lab_is_dirty() - status PL_FLAGS2 bit 5: an option, a LAB_WRITE row or a LAB_CMU restart
 * changed this boot
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
bool pnl_lab_is_dirty(void) BANKED
{
	return lab_dirty != 0u;
}

/**
 * pnl_lab_aux_alone() - a LAB AUX probe or AUX write runs alone (no panel step may use AUX)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
bool pnl_lab_aux_alone(void) BANKED
{
	return lab_cmd == DBG_CMD_LAB_AUX || lab_cmd == DBG_CMD_LAB_WRITE;
}

/**
 * pnl_lab_park_req_clear() - forget a pending LAB_PARK(PARK) park request (LAB)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
void pnl_lab_park_req_clear(void) BANKED
{
	lab_park_req = 0u;
}

/**
 * pnl_lab_park_unset() - not parked: the park fields of the LAB block (spec/edp/lab.md)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
void pnl_lab_park_unset(void) BANKED
{
	lab_blk[LAB_PARK_WHY] = LAB_PARK_WHY_NONE;
	lab_blk[LAB_PARK_LEFT] = 0u;
}

/*
 * LAB_PARK (spec/edp/lab.md): VCC on, backlight off, idle pattern, PHY as the panel power-on left
 * it; no bring-up step and no link monitor; the debug AUX request, the LAB commands and the park
 * timer only. why: the error code (option bit 6) or PARK_NO_ERROR (LAB_PARK(PARK))
 */
static void lab_park(uint8_t why)
{
	lab_park_req = 0u;
	pnl.retraining = 0u;
	pnl.idle = 0u;
	k_timer_stop(TMR_PNL);
	pnl_bl_off(); /* FE23 = 1 (already) */
	if (k_tx_up)
		edptx_send_idle(); /* P9C_01 = 0x02 */
	lab_park_left = LAB_PARK_S;
	lab_blk[LAB_PARK_WHY] = why;
	lab_blk[LAB_PARK_LEFT] = LAB_PARK_S;
	pnl_set_state(PS_LAB_PARK);
	pnl_rest();
}

/* option bit 6: the errors that park a failing bring-up instead of its fault off */
static bool lab_park_err(uint8_t err)
{
	return err == E_AUX_D0 || err == E_AUX_CAPS || err == E_AUX_LT || err == E_AUX_STUCK ||
	       err == E_LT_CR || err == E_LT_EQ;
}

/**
 * pnl_lab_fault_park() - option bit 6: park a failing bring-up instead of its fault off; return
 * true = parked
 * @e: the error code of the failing bring-up step (E_*)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
bool pnl_lab_fault_park(uint8_t e) BANKED
{
	if (pnl_lab_opt(LABO_PARK_ON_FAIL) && !pnl.retraining && lab_park_err(e) &&
	    (pnl.state == PS_VCC_ON || pnl.state == PS_LINK_CONFIG || pnl.state == PS_TRAINING)) {
		pnl_error(e);
		lab_park(e); /* not a failed bring-up: no count, no back-off */
		return true;
	}
	return false;
}

/*
 * ================================================================ LAB commands (spec/edp/lab.md)
 */

/**
 * pnl_lab_park_point() - LAB_PARK(PARK) in VCC_ON, LINK_CONFIG or TRAINING: true when the step
 * machine was diverted to the park. VCC_ON: after the panel HPD poll (the PHY is on in LAB_PARK;
 * spec/seq/panel_on.tsv step 25); LINK_CONFIG: at the next step that is not an AUX
 * transaction; TRAINING: the training end steps first (DPCD 0x102 = 00, idle), or after the end
 * steps of a failed or passed attempt
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
bool pnl_lab_park_point(void) BANKED
{
	if (lab_park_req == 0u || pnl.off_req != 0u)
		return false;
	if (pnl.state == PS_VCC_ON) {
		if (pnl.step == S_LC) {
			lab_park(PARK_NO_ERROR);
			return true;
		}
		return false;
	}
	if (pnl.state == PS_LINK_CONFIG) {
		/* the transaction and its record end first */
		if (pnl.step == S_AUX || pnl.step == S_LC_D0END)
			return false;
		lab_park(PARK_NO_ERROR);
		return true;
	}
	if (pnl.state == PS_TRAINING) {
		switch (pnl.step) {
		case S_LT_BW_SET:
		case S_LT_LANE_SET:
		case S_LT_EDP_CFG:
		case S_LT_TX:
		case S_LT_SPREAD_RD:
		case S_LT_SPREAD_WR:
		case S_LT_TPS1:
		case S_LT_CRREAD:
		case S_LT_CRRD:
		case S_LT_CRCHK:
		case S_LT_TPS2:
		case S_LT_EQREAD:
		case S_LT_EQRD:
		case S_LT_EQCHK:
			pnl.step = S_LAB_LTEND; /* the training end steps, then the park */
			return false;
		case S_ATT_NEXT:
		case S_VID_SETUP:
			lab_park(PARK_NO_ERROR);
			return true;
		default:
			return false;
		}
	}
	return false;
}

/*
 * the park command (DBG_CMD_LAB_PARK): @arg 1 = park after link configuration, 0 = leave the park
 * by the normal off, LAB_PARK_ARG_GO = leave it by a normal bring-up from link configuration on.
 */
static void lab_take_park(uint8_t arg)
{
	if (arg == LAB_PARK_ARG_PARK && k_ga_up && pnl.err_clk == 0u &&
	    (pnl.state == PS_OFF || pnl.state == PS_OFF_WAIT || pnl.state == PS_HELD_OFF ||
	     pnl.state == PS_FAULT || pnl.state == PS_VCC_ON || pnl.state == PS_LINK_CONFIG ||
	     pnl.state == PS_TRAINING)) {
		/*
		 * through OFF_WAIT and OFF, the CMU start if needed, the panel power-on up to the
		 * HPD poll, then the park
		 */
		lab_park_req = 1u;
		if (pnl.state == PS_HELD_OFF || pnl.state == PS_FAULT) {
			pnl.held = 0u;
			pnl.fails = 0u;
			st_m1a[PL_FAILS] = 0u;
			pnl.backoff = 0u;
			k_timer_stop(TMR_PNL);
			pnl_set_state(PS_OFF_WAIT);
			pnl_go(S_OFFWAIT);
		}
		lab_cmd_end(LABS_DONE);
	} else if (arg == LAB_PARK_ARG_LEAVE && pnl.state == PS_LAB_PARK) {
		pnl.off_req = 1u; /* the normal off, then HELD_OFF */
		if (pnl.idle != 0u && pnl.job == J_NONE)
			(void)pnl_divert();
		lab_cmd_end(LABS_DONE);
	} else if (arg == LAB_PARK_ARG_GO && pnl.state == PS_LAB_PARK) {
		lab_blk[LAB_PARK_WHY] = LAB_PARK_WHY_NONE;
		lab_blk[LAB_PARK_LEFT] = 0u;
		pnl.attempts = 0u; /* a normal bring-up from link configuration on */
		pnl.retraining = 0u;
		pnl.auxwin = 1u;
		pnl.auxwin_t0 = k_now16(); /* the AUX window counts from this moment */
		pnl_set_state(PS_LINK_CONFIG);
		pnl_go(S_LC);
		lab_cmd_end(LABS_DONE);
	} else {
		lab_cmd_end(LABS_NA);
	}
}

/*
 * the second check of a LAB command on the service's own copy (lab_arg/lab_lo/lab_hi/lab_v), then
 * its start. A command that cannot run in this state ends with LAB state 5 (not available).
 */
static void lab_take(uint8_t cmd)
{
	uint8_t arg = lab_arg;

	lab_cmd_begin(cmd);
	switch (cmd) {
	case DBG_CMD_LAB_PARK:
		lab_take_park(arg);
		return;
	case DBG_CMD_LAB_AUX:
		if (pnl.state == PS_LAB_PARK && k_ga_up && k_tx_up &&
		    (arg & LAB_AUX_ARG_ZERO) == 0u) {
			lab_park_left = LAB_PARK_S;
			lab_go = 0u;
			/* starts once no side job and no AUX transaction runs (lab_service) */
			lab_cmd = cmd;
			k_post(SVC_PANEL, EV_CMD);
			return;
		}
		lab_cmd_end(LABS_NA);
		return;
	case DBG_CMD_LAB_CMU:
		if (arg <= LAB_CMU_V_LATE && k_ga_up &&
		    (arg == LAB_CMU_V_READ ||
		     ((pnl.state == PS_HELD_OFF || pnl.state == PS_FAULT) && pnl.err_clk == 0u))) {
			if (pnl.state == PS_LAB_PARK)
				lab_park_left = LAB_PARK_S;
			if (arg != LAB_CMU_V_READ) {
				/*
				 * the next bring-up programs the CMU again with the release values
				 */
				pnl.cmu_prog = 0u;
				pnl.cmu_locked = 0u;
				lab_dirty = 1u;
				pnl_st_flags();
			}
			lab_cmd = cmd;
			lab_cmu_start(arg);
			return;
		}
		lab_cmd_end(LABS_NA);
		return;
	case DBG_CMD_LAB_WRITE:
		if ((pnl.state == PS_LAB_PARK || pnl.state == PS_HELD_OFF) && k_ga_up) {
			if (pnl.state == PS_LAB_PARK)
				lab_park_left = LAB_PARK_S;
			lab_cmd = cmd; /* runs alone in a pass with no side job (lab_service) */
			k_post(SVC_PANEL, EV_CMD);
			return;
		}
		lab_blk[LAB_W_ADDR] = lab_hi;
		lab_blk[(uint8_t)(LAB_W_ADDR + 1u)] = lab_lo;
		lab_blk[LAB_W_VALUE] = lab_v;
		lab_blk[LAB_W_RESULT] = LAB_W_NA;
		lab_cmd_end(LABS_NA);
		return;
	default:
		lab_cmd_end(LABS_NA);
		return;
	}
}

/*
 * One pass of the AUX probe (C5 21): sets lab_wait_job while a side job or the AUX engine is busy,
 * posts EV_CMD again while the probe runs. Return: LABS_REFUSED, the probe's result, or LAB_BUSY.
 */
static uint8_t lab_aux_step(void)
{
	uint8_t res;

	if (lab_go == 0u) { /* not started yet: wait for the AUX engine and the side jobs */
		if (pnl.job != J_NONE || dp_aux_busy()) {
			lab_wait_job = 1u;
			return LAB_BUSY;
		}
		if (pnl.state != PS_LAB_PARK || !k_tx_up)
			return LABS_REFUSED;
		lab_go = 1u;
		res = lab_aux_probe_start(lab_arg);
	} else {
		res = lab_aux_probe_run();
	}
	if (res != AUX_BUSY)
		return res;
	k_post(SVC_PANEL, EV_CMD);
	return LAB_BUSY;
}

/* the running LAB command, once per EV_CMD; at its end the next pending command is taken */
static void lab_service(void)
{
	uint8_t res = LAB_BUSY;
	uint8_t gates = 0u;

	switch (lab_cmd) {
	case DBG_CMD_LAB_AUX:
		res = lab_aux_step();
		break;
	case DBG_CMD_LAB_CMU:
		res = lab_cmu_run();
		break;
	case DBG_CMD_LAB_WRITE:
		if (pnl.job != J_NONE || dp_aux_busy()) { /* nothing else in the same pass */
			lab_wait_job = 1u;
			return;
		}
		if (!((pnl.state == PS_LAB_PARK || pnl.state == PS_HELD_OFF) && k_ga_up)) {
			lab_blk[LAB_W_RESULT] = LAB_W_NA;
			res = LABS_NA;
			break;
		}
		if (k_ga_up)
			gates |= LAB_GATE_GA;
		if (k_tx_up)
			gates |= LAB_GATE_TX;
		res = lab_write(lab_lo, lab_hi, lab_v, gates);
		if (res == LABS_DONE) {
			lab_dirty = 1u;
			pnl_st_flags();
		}
		break;
	default:
		res = LABS_FAILED;
		break;
	}
	if (res == LAB_BUSY)
		return;
	lab_cmd_end(res);
	lab_cmd = 0u;
	k_post(SVC_PANEL, EV_CMD); /* a command that waited behind this one */
	pnl_jobs_kick();
}

/**
 * pnl_lab_cmd_busy() - runs the pending LAB command; return true = it still runs (the next panel
 * command waits)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
bool pnl_lab_cmd_busy(void) BANKED
{
	if (lab_cmd == 0u)
		return false;
	lab_service();
	return lab_cmd != 0u;
}

/**
 * pnl_lab_after_event() - a LAB command that waits for a side job or the AUX engine is run again
 * after the next other panel event (review C1, m1b close)
 * @ev: the panel event just handled
 *
 * A self-posted EV_CMD would win every dispatch pass (lowest bit first) and starve EV_JOB, the
 * only event that ends a side job. Context: main context only; BANKED: LAB main area, called
 * through the bank trampoline (docs/banking.md), never from an ISR
 */
void pnl_lab_after_event(uint8_t ev) BANKED
{
	if (lab_wait_job == 0u || ev == EV_CMD)
		return;
	lab_wait_job = 0u;
	k_post(SVC_PANEL, EV_CMD);
}

/**
 * pnl_lab_dbg_take() - LAB_PARK..LAB_WRITE (spec/edp/lab.md): a LAB command of the debug port;
 * other commands: nothing
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 * @cmd: the debug-port command byte
 */
void pnl_lab_dbg_take(uint8_t cmd) BANKED
{
	if (cmd != DBG_CMD_LAB_PARK && cmd != DBG_CMD_LAB_AUX && cmd != DBG_CMD_LAB_CMU &&
	    cmd != DBG_CMD_LAB_WRITE)
		return;
	/* the service's own copy (taken with interrupts masked in cmd_run) */
	lab_arg = pnl.cmd_arg0;
	lab_lo = pnl.cmd_arg0;
	lab_hi = pnl.cmd_arg1;
	lab_v = (cmd == DBG_CMD_LAB_WRITE) ? pnl.cmd_arg2 : 0u;
	lab_take(cmd);
}

/**
 * pnl_lab_opts_take() - the options record, before any option step (rule M1A.LABOPT)
 * @run: 1 = the RUN clock profile is in use (spec/seq/sysclk_txoff.tsv step 12), else 0
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
void pnl_lab_opts_take(uint8_t run) BANKED
{
	lab_opts = lab_options(run);
	if (lab_opts != 0u)
		lab_dirty = 1u;
}

/**
 * pnl_lab_run_opt_steps() - option bits 2-4, after the SOG bias step, only with the RUN clock
 * @run: 1 = the RUN clock profile is in use (spec/seq/sysclk_txoff.tsv step 12), else 0
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
void pnl_lab_run_opt_steps(uint8_t run) BANKED
{
	if (run)
		lab_opt_steps(lab_opts);
}

/**
 * pnl_lab_end_step() - LAB_PARK(PARK) in TRAINING: the training end steps, then LAB_PARK
 * @s: the panel step (S_LAB_LTEND or S_LAB_LTEND2)
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
void pnl_lab_end_step(uint8_t s) BANKED
{
	if (s == S_LAB_LTEND) {
		pnl_aux_w1(DPCD_TRAINING_PATTERN_SET, DPCD_TP_OFF, S_LAB_LTEND2, S_LAB_LTEND2);
	} else if (s == S_LAB_LTEND2) {
		edptx_training_off(); /* idle pattern, BIST off */
		lab_park(PARK_NO_ERROR);
	}
}

/**
 * pnl_lab_park_tick() - the park timer of the 1000 ms period: 120 s without a LAB command, the
 * normal off, then HELD_OFF
 *
 * Context: main context only; BANKED: LAB main area, called through the bank trampoline
 * (docs/banking.md), never from an ISR
 */
void pnl_lab_park_tick(void) BANKED
{
	if (pnl.state != PS_LAB_PARK || lab_cmd != 0u || pnl.off_req != 0u)
		return;
	if (lab_park_left != 0u)
		lab_park_left--;
	lab_blk[LAB_PARK_LEFT] = lab_park_left;
	if (lab_park_left == 0u) {
		pnl.off_req = 1u;
		if (pnl.idle != 0u && pnl.job == J_NONE)
			(void)pnl_divert();
	}
}
