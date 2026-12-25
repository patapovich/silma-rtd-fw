// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel service (M1a, spec/edp): display group A power-up, transmitter safe-off, internal
 * clock and eDP pins, display free run with the DPLL, link clock, AUX and HPD set-up, panel
 * power-on, link training, video, backlight after its check window, link monitor and D CRC copy,
 * normal and fault power-off, the deferred debug AUX read and the DEBUG commands
 * PNL_BG/HOLD/RETRAIN. The sequences are the tables spec/seq/display_power.tsv to
 * spec/seq/fault_paths.tsv. In safe mode only the group A power-up and the transmitter off
 * (the safe-mode path of spec/seq/fault_paths.tsv) run, with every gate closed. Round 3
 * (spec/edp/aux_cmu_findings.md): the GDI clock (on from the clock and eDP pin step, back to the
 * crystal at the end of the group A power-up), the ADC bandgap, the order clock and eDP pins, AUX
 * and HPD set-up, display free run (link clock inside), the advisory CMU lock poll ("CMU
 * programmed" gates VCC on), the HPD record around FE21 = 1 and the 250 ms window for the first
 * 0x600 write. LAB builds (SILMA_LAB=1, spec/edp/lab.md) add the options record, the parked state
 * LAB_PARK and the commands LAB_PARK..LAB_WRITE (svc/svc_panel_lab.c, svc/svc_lab.c, ip/edp/aux.c).
 * Files: svc/svc_panel_int.h (module state, shared helpers, LAB / DEBUG hooks),
 * svc/svc_panel_power.c (power-up, power-on, power-off), svc/svc_panel_lt.c (link configuration and
 * training), svc/svc_panel_jobs.c (side jobs), svc/svc_panel_lab.c (LAB only), svc/svc_panel_dbg.c
 * (DEBUG only: the panel commands of the debug port). State diagram: docs/panel_states.md
 * (generated and checked by tools/panel_states.py).
 *
 * One step machine for the bring-up and power-off sequences (timer TMR_PNL, or the next pass), and
 * side jobs that run only while the step machine waits at an idle point (VIDEO before its backlight
 * check, LIT, the off states): the link monitor and the debug AUX read (both use AUX) and the D CRC
 * copy (timer TMR_PNL_JOB). Only one of them uses the AUX engine at a time. Every wait longer than
 * 50 us is a kernel timer; no step busy-waits more than 1 ms (coding rule 10). The panel pins have
 * four writers here: pnl_vcc_on (FE21 = 1), pnl_vcc_off (FE23 = 1, then FE21 = 0), pnl_bl_on (FE23
 * = 0) and pnl_bl_off (FE23 = 1) (rules M1A.VCC.ON, M1A.BL.ON, M1A.BL.FIRST; gate neverwrite).
 * While the DEBUG backlight PWM runs, its handler (kernel/isr_timer1.s) writes FE23 (BLD.PIN).
 * Decisions never read the status blocks: every timer, counter and flag is a variable of its own
 * here.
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
#include "lib/dp_link.h"
#include "lib/dpcd.h"
#include "lib/records.h"
#include "panel/panel.h"
#include "svc/svc.h"
#include "svc/svc_cmu.h"
#include "svc/svc_panel_int.h"
#include "svc/svc_panel_psave.h"

struct panel_state PDATA pnl;
uint8_t XDATA pnl_crc[PL_CRC_LEN];

/* ================================================================ status block (export only) */

void pnl_st_flags(void)
{
	uint8_t flags = 0u;

	if (k_ga_up)
		flags |= PLF_GA_UP;
	if (pnl.cmu_locked != 0u)
		flags |= PLF_CMU_LOCKED;
	if (pnl.cmu_prog != 0u)
		flags |= PLF_CMU_PROG;
	if (pnl.crc_armed != 0u)
		flags |= PLF_DCRC_ARMED;
	if (pnl.state == PS_VCC_ON || pnl.state == PS_LINK_CONFIG || pnl.state == PS_TRAINING ||
	    pnl.state == PS_VIDEO || pnl.state == PS_RETRAIN) {
		flags |= PLF_BRINGUP;
	}
	if (k_tx_up)
		flags |= PLF_TX_UP;
	if (k_dclk_up)
		flags |= PLF_DCLK_UP;
	st_m1a[PL_FLAGS] = (uint8_t)((uint8_t)(st_m1a[PL_FLAGS] & PLF_HPD) | flags);
	flags = (uint8_t)(st_m1a[PL_FLAGS2] & (uint8_t)(U8_MAX ^ (PLF2_LAB_DIRTY | PLF2_GDI_KEPT)));
	if (pnl_lab_is_dirty())
		flags |= PLF2_LAB_DIRTY;
	if (pnl.gdi_kept != 0u)
		flags |= PLF2_GDI_KEPT;
	st_m1a[PL_FLAGS2] = flags;
}

void pnl_set_state(uint8_t s)
{
	pnl.state = s;
	k_pnl_state = s; /* one byte: INT1 reads it for the C5 refusals */
	st_m1a[PL_STATE] = s;
	pnl_st_flags();
}

void pnl_error(uint8_t e)
{
	pnl.last_err = e;
	st_m1a[PL_ERROR] = e;
	if (st_m1a[PL_ERRCOUNT] != U8_MAX)
		st_m1a[PL_ERRCOUNT]++;
}

static void st_tick(uint8_t off)
{
	k_now32((uint8_t XDATA *)&st_m1a[off]);
}

void pnl_st_hpd(uint8_t h)
{
	if (h)
		st_m1a[PL_FLAGS] |= PLF_HPD;
	else
		st_m1a[PL_FLAGS] &= (uint8_t)(U8_MAX ^ PLF_HPD);
}

/*
 * ================================================================ gate bits (INT1 masked for every
 * write)
 */

void pnl_gate_ga(uint8_t on)
{
	k_int1_off();
	k_ga_up = on ? 1 : 0;
	k_int1_on();
}

void pnl_gate_tx(uint8_t on)
{
	k_int1_off();
	k_tx_up = on ? 1 : 0;
	k_int1_on();
}

void pnl_gate_ps(uint8_t on)
{
	k_int1_off();
	k_pnl_aux_ok = on ? 1 : 0;
	k_int1_on();
}

/*
 * ================================================================ panel pins (the only writers of
 * FE21 / FE23)
 */

void pnl_vcc_on(void)
{
	/*
	 * panel VCC on (spec/seq/panel_on.tsv step 3), rule M1A.VCC.ON (caller: state OFF,
	 * all conditions)
	 */
	gpio_panel_vcc_on();
	pnl.vcc = 1u;
	pnl.t_vcc_on = k_now16();
	st_tick(PL_T_VCC_ON);
}

void pnl_vcc_off(void)
{
	/* rule M1A.BL.FIRST: the backlight off before VCC, on this path too */
	pnl_bl_pwm_stop();
	gpio_backlight_off();
	gpio_panel_vcc_off(); /* panel VCC off */
	pnl_bl_pwm_end();
	pnl.vcc = 0u;
	pnl.t6_ref = k_now16();
	st_tick(PL_T_VCC_OFF);
}

/*
 * pnl_video_running - kernel-doc at the prototype in svc_panel_int.h. (size): a function,
 * not static inline in the header: SDCC emits a static inline body in every file that includes
 * the header (docs/proofs/b-budget-size.md).
 */
bool pnl_video_running(void)
{
	return pnl.state == PS_VIDEO || pnl.state == PS_LIT;
}

static void pnl_bl_on(void)
{
	/*
	 * backlight on (spec/seq/backlight_on.tsv step 10), rule M1A.BL.ON (caller: the
	 * check window passed)
	 */
	gpio_backlight_on();
	pnl_bl_pwm_start();
	pnl.bl_lit = true;
	st_tick(PL_T_BL_ON);
}

void pnl_bl_off(void)
{
	pnl_bl_pwm_stop(); /* no PWM edge after the write (rule BLD.ORDER) */
	gpio_backlight_off();
	pnl.bl_lit = false;
}

bool svc_panel_bl_lit(void)
{
	return pnl.bl_lit;
}

/* ================================================================ step machine helpers */

/*
 * A new step supersedes an event of the old step that came while a side job ran (main_due): it is
 * cleared here, so that job_end never runs a step twice.
 */
void pnl_wait_ms(uint8_t next, uint16_t ms)
{
	pnl.step = next;
	pnl.main_due = 0u;
	k_timer_start(TMR_PNL, ms);
}

void pnl_go(uint8_t next)
{
	pnl.step = next;
	pnl.main_due = 0u;
	k_timer_stop(TMR_PNL); /* no timer event of an older step follows */
	k_post(SVC_PANEL, EV_STEP);
}

/* a wait at which side jobs may run */
void pnl_wait_idle(uint8_t next, uint16_t ms)
{
	pnl.idle = 1u;
	pnl_wait_ms(next, ms);
	pnl_jobs_kick();
}

void pnl_rest(void)
{
	pnl.step = S_REST;
	pnl.main_due = 0u;
	k_timer_stop(TMR_PNL);
	pnl.idle = 1u;
	pnl_jobs_kick();
}

/* AUX through the step machine: ok / fail are the next steps; aux_res holds the result */
void pnl_aux_go(uint8_t rd, uint16_t addr, uint8_t n, uint8_t timed, uint8_t ok, uint8_t fail)
{
	aux_rq.rd = rd;
	aux_rq.addr_hi = 0u;
	aux_rq.addr_mid = HI8(addr);
	aux_rq.addr_lo = LO8(addr);
	aux_rq.n = n;
	dp_aux_start(timed);
	pnl.aux_ok_step = ok;
	pnl.aux_fail_step = fail;
	pnl_go(S_AUX);
}

void pnl_aux_w1(uint16_t addr, uint8_t v, uint8_t ok, uint8_t fail)
{
	aux_wbuf[0] = v;
	pnl_aux_go(0u, addr, 1u, 0u, ok, fail);
}

/* two AUX_STUCK results in a row: 1 (aux.md) */
uint8_t pnl_aux_note(uint8_t r)
{
	if (r == AUX_STUCK) {
		if (pnl.stuck_n < U8_MAX)
			pnl.stuck_n++;
	} else {
		pnl.stuck_n = 0u;
	}
	return (pnl.stuck_n >= AUX_STUCK_N) ? 1u : 0u;
}

uint16_t pnl_since(uint16_t t)
{
	return (uint16_t)(k_now16() - t);
}

/* the states with panel VCC on (PNL_HOLD(OFF) gives the normal off; LAB_PARK in LAB builds) */
static uint8_t pnl_on(void)
{
	return (pnl.state == PS_VCC_ON || pnl.state == PS_LINK_CONFIG || pnl.state == PS_TRAINING ||
		pnl.state == PS_VIDEO || pnl.state == PS_LIT || pnl.state == PS_RETRAIN ||
		pnl.state == PS_LAB_PARK) ?
		       1u :
		       0u;
}

/* ================================================================ off paths: normal and fault */

void pnl_off_end(void)
{
	pnl_lab_park_unset();
	if (pnl.off_req != 0u || pnl.held != 0u) {
		pnl.off_req = 0u;
		pnl.held = 1u;
		pnl_lab_park_req_clear();
		pnl_set_state(PS_HELD_OFF);
		pnl_rest();
		return;
	}
	if (pnl.fault_path != 0u) {
		if (pnl.fails >= FAILS_MAX) {
			pnl_error(E_RETRY_LIMIT);
			pnl_lab_park_req_clear();
			pnl_set_state(PS_FAULT);
			pnl_rest();
			return;
		}
		/* 1 s, 2 s, 4 s before bring-up 2, 3, 4 */
		pnl.backoff = (uint16_t)(PERIOD_MS << (uint8_t)(pnl.fails - 1u));
	} else {
		pnl.backoff = 0u;
	}
	pnl_set_state(PS_OFF_WAIT);
	pnl_go(S_OFFWAIT);
}

/*
 * Failed bring-up path (spec/seq/fault_paths.tsv), no waits. A fault with the backlight on
 * (link lost while lit, a stuck AUX job) takes the waits of the normal off instead: T9 backlight
 * off -> video off and the idle time before VCC off (spec/seq/panel_off.tsv steps 3-6;
 * m1b close).
 */
void pnl_fault_off(uint8_t err)
{
	bool lit = pnl.bl_lit;

	if (pnl_lab_fault_park(err))
		/* parked (LAB option bit 6): not a failed bring-up, no count, no back-off */
		return;
	pnl_error(err);
	if (pnl.fails < U8_MAX)
		pnl.fails++;
	st_m1a[PL_FAILS] = pnl.fails;
	pnl.fault_path = 1u;
	pnl.retraining = 0u;
	pnl.idle = 0u;
	k_timer_stop(TMR_PNL);
	pnl_set_state(PS_POWERING_OFF);
	pnl_bl_off(); /* the backlight goes off again */
	if (lit) {
		pnl_wait_idle(S_OFF1, panel.t_video_after_bl_off); /* wait T9 */
		return;
	}
	if (k_tx_up)
		edptx_send_idle(); /* idle pattern (pages 9C/9D only with the eDP clock on) */
	pnl.off_aux_ms = 0u;
	pnl_go(S_OFF3); /* transmitter off and VCC off, without the waits of the normal off */
}

/* normal off (PNL_HOLD(OFF)), see spec/seq/panel_off.tsv */
static void normal_off(void)
{
	pnl.fault_path = 0u;
	pnl.retraining = 0u;
	k_timer_stop(TMR_PNL);
	pnl_set_state(PS_POWERING_OFF);
	pnl_bl_off();                                      /* the backlight goes off first */
	pnl_wait_idle(S_OFF1, panel.t_video_after_bl_off); /* wait T9: backlight off to video off */
}

/* ================================================================ retrain */

void pnl_retrain(uint8_t hpd_low)
{
	uint8_t slot;
	uint8_t in_window = 0u;

	pnl_bl_off(); /* the backlight goes off first */
	pnl.idle = 0u;
	pnl.rt_req = 0u;
	k_timer_stop(TMR_PNL);
	pnl_set_state(PS_RETRAIN);
	edptx_send_idle(); /* idle pattern */
	/*
	 * at most 3 retrains in any 60 s window; a 4th link loss inside it is a failed bring-up
	 */
	for (slot = 0u; slot < pnl.rt_n; slot++)
		if ((uint16_t)(pnl.sec - pnl.rt_sec[slot]) < WINDOW_S)
			in_window++;
	if (in_window >= RETRAIN_MAX) {
		pnl_fault_off(E_LINK_LOST);
		return;
	}
	pnl.rt_sec[pnl.rt_i] = pnl.sec;
	pnl.rt_i = (pnl.rt_i >= (uint8_t)(RETRAIN_MAX - 1u)) ? 0u : (uint8_t)(pnl.rt_i + 1u);
	if (pnl.rt_n < RETRAIN_MAX)
		pnl.rt_n++;
	if (st_m1a[PL_RETRAINS] != U8_MAX)
		st_m1a[PL_RETRAINS]++;
	pnl.retraining = 1u;
	pnl.attempts = 0u;
	pnl.mon_bad = 0u;
	if (hpd_low) {
		pnl.need_t3 = 1u;
		pnl.t_wait = k_now16();
		pnl_go(S_HPD);
	} else {
		pnl.need_t3 = 0u;
		pnl_go(S_LC);
	}
}

/*
 * ================================================================ commands (debug_panel.md,
 * PNL_HOLD by state)
 */

/* a held-off or retrain request takes effect between steps: true = the step machine was diverted */
bool pnl_divert(void)
{
	if (pnl.off_req != 0u) {
		switch (pnl.state) {
		case PS_VCC_ON:
		case PS_LINK_CONFIG:
		case PS_TRAINING:
		case PS_VIDEO:
		case PS_LIT:
		case PS_RETRAIN:
		case PS_LAB_PARK:
			normal_off();
			return true;
		case PS_OFF:
		case PS_OFF_WAIT:
		case PS_FAULT:
			pnl.off_req = 0u;
			pnl.held = 1u;
			pnl_set_state(PS_HELD_OFF);
			pnl_rest();
			return true;
		default:
			break;
		}
	}
	if (pnl.rt_req != 0u) {
		pnl.rt_req = 0u;
		if (pnl_video_running()) {
			pnl_retrain(edptx_hpd() ? 0u : 1u);
			return true;
		}
	}
	if (pnl_gap())
		return true;
	return false;
}

static void cmd_run(void)
{
	uint8_t cmd;

	if (pnl_lab_cmd_busy())
		return; /* one command at a time: the next one stays pending (INT1 refuses more) */
	__critical {
		cmd = k_pnl_req;
		pnl.cmd_arg0 = k_pnl_arg1;
		pnl.cmd_arg1 = k_pnl_arg2;
		pnl.cmd_arg2 = k_pnl_arg3;
		k_pnl_req = 0u;
	}
	pnl_dbg_cmd(cmd);
}

/* ================================================================ the step machine */

/**
 * video_on_step() - video on and the start of the backlight check (spec/seq/video_on.tsv,
 * spec/seq/backlight_on.tsv steps 1-4)
 *
 * S_BLCHK checks HPD low (link lost) also while the boot hold of design:boot-hold runs: the hold
 * skips the link check of S_BLCHK_LINK, so without HPD only the monitor (2 reads, >= 2 s) found the
 * loss and each retrain waited the hold again; 4 bring-ups of 3 retrains then outlast 40 s with
 * VCC on (spec/edp/link_training.md link monitor, safety.md give-up, seen in emu2 E1a.6
 * no_hpd, nightly 2026-12-11).
 *
 * Context: main loop, step machine (pnl_main_step()); runs the current state once.
 */
static void video_on_step(void)
{
	switch (pnl.step) {
	case S_VID_SETUP:
		if (pnl_divert())
			break;
		if (SVC_STREAM_GAP()) { /* no display clock: look again */
			pnl_wait_ms(S_VID_SETUP, 1u);
			break;
		}
		edptx_video_setup();               /* video set-up registers */
		pnl_stream_replay();               /* retrain after the handover */
		pnl_wait_ms(S_VID_ON, TU_WAIT_MS); /* one frame for the new TU set-up */
		break;
	case S_VID_ON:
		if (pnl_divert()) /* PNL_HOLD(OFF) that came during the TU wait */
			break;
		if (SVC_STREAM_GAP()) { /* the display clock went during it */
			pnl_go(S_VID_SETUP);
			break;
		}
		edptx_send_video(); /* arbiter end count and video pattern */
		pnl_bl_pwm_ready();
		pnl.video_t = k_now16();
		pnl.retraining = 0u;
		pnl_set_state(PS_VIDEO);
		k_post(SVC_DISP, EV_PNL_VIDEO); /* a refused plan stream is set up again */
		pnl_wait_idle(S_BLCHK, panel.t_bl_after_video); /* wait T8: video on to backlight */
		break;
	/* ---- backlight check window */
	case S_BLCHK:
		pnl.idle = 0u;
		if (pnl_divert())
			break;
		if (!pnl.bl_free && edptx_hpd() == 0u) { /* HPD low: also in the boot hold */
			pnl_st_hpd(0u);
			pnl_error(E_LINK_LOST);
			pnl_retrain(1u);
			break;
		}
		if (pnl_bl_hold()) /* boot hold of design:boot-hold */
			break;
		pnl.chk_t0 = k_now16();
		if (!svc_disp_running()) { /* display timing and DPLL must run */
			pnl_fault_off(E_DVS);
			break;
		}
		svc_disp_dvs_clear(); /* clear the D V sync event */
		pnl.t_wait = k_now16();
		pnl_wait_ms(S_BLCHK_DVS, 1u);
		break;
	case S_BLCHK_DVS: /* poll for the D V sync, 50 ms timeout */
		if (svc_disp_dvs_seen()) {
			st_m1a[PL_DVS_MS] = (uint8_t)pnl_since(pnl.t_wait);
			pnl_go(S_BLCHK_FIFO);
		} else if (pnl_since(pnl.t_wait) >= DVS_TIMEOUT_MS) {
			st_m1a[PL_DVS_MS] = REC_NONE;
			pnl_fault_off(E_DVS);
		} else {
			pnl_wait_ms(S_BLCHK_DVS, 1u);
		}
		break;
	default:
		break;
	}
}

/**
 * backlight_check_step() - backlight check: FIFO, link status, backlight on
 * (spec/seq/backlight_on.tsv steps 5-10)
 *
 * Context: main loop, step machine (pnl_main_step()); runs the current state once.
 */
static void backlight_check_step(void)
{
	uint8_t val;

	switch (pnl.step) {
	case S_BLCHK_FIFO:
		val = edptx_fifo_flags(); /* FIFO error flags must be clear */
		st_m1a[PL_FIFO] = val;
		/* P9C.A4.err: spec/seq/backlight_on.tsv step 5 */
		if (edptx_fifo_error(val)) {
			pnl_error(E_FIFO);
			edptx_fifo_clear();
			pnl_retrain(edptx_hpd() ? 0u : 1u);
			break;
		}
		pnl_aux_go(1u, DPCD_LANE0_1_STATUS, DPCD_LINK_STATUS_LEN, 0u, S_BLCHK_LINK,
			   S_BLCHK_LINK); /* lane status in the check window */
		break;
	case S_BLCHK_LINK:
		if (pnl.aux_res != AUX_OK) {
			pnl_error(E_LINK_LOST);
			pnl_retrain(edptx_hpd() ? 0u : 1u);
			break;
		}
		st_m1a[PL_DPCD(DPCD_LANE0_1_STATUS)] = aux_rbuf[DPCD_LT_LANE01_IDX];
		st_m1a[PL_DPCD(DPCD_LANE23_STATUS)] = aux_rbuf[DPCD_LT_LANE23_IDX];
		st_m1a[PL_DPCD(DPCD_ALIGN_STATUS)] = aux_rbuf[DPCD_LT_ALIGN_IDX];
		val = edptx_hpd();
		pnl_st_hpd(val);
		/* lane status, video still on, HPD still high */
		if (!dp_link_status_ok(aux_rbuf) || edptx_pattern() != EDP_PATTERN_VIDEO_RUN ||
		    val == 0u) {
			pnl_error(E_LINK_LOST);
			pnl_retrain(val ? 0u : 1u);
			break;
		}
		if (pnl.vcc == 0u || pnl.state != PS_VIDEO) { /* VCC still on */
			pnl_fault_off(E_DVS);
			break;
		}
		/* the window is over: the check starts again */
		if (pnl_since(pnl.chk_t0) > BLCHK_WINDOW_MS) {
			pnl_go(S_BLCHK);
			break;
		}
		if (pnl.rt_req != 0u || pnl.off_req != 0u || SVC_STREAM_GAP()) {
			(void)pnl_divert();
			break;
		}
		pnl_bl_on();
		pnl.lit_sec = 0u;
		pnl.mon_bad = 0u;
		pnl_set_state(PS_LIT);
		pnl_rest();
		break;
	default:
		break;
	}
}

/**
 * aux_end_step() - the end of an AUX transaction of the step machine (S_AUX, spec/edp/aux.md)
 *
 * Context: main loop, step machine (pnl_main_step()).
 */
static void aux_end_step(void)
{
	uint8_t res;

	res = dp_aux_poll();
	if (res == AUX_BUSY) {
		pnl_go(S_AUX); /* look again in the next pass (< 1 ms apart) */
		return;
	}
	pnl.aux_res = res;
	if (pnl.rep_open != 0u && aux_replied && !pnl.retraining) {
		/* status 0x5E/0x5F: the first transaction of this bring-up with a reply */
		pnl.rep_open = 0u;
		st_m1a[PL_REPLY_MS] = HI8(pnl_since(pnl.t_vcc_on));
		st_m1a[PL_REPLY_MS + 1u] = LO8(pnl_since(pnl.t_vcc_on));
	}
	if (pnl_aux_note(res)) {
		pnl_fault_off(E_AUX_STUCK);
		return;
	}
	/* PNL_HOLD(OFF): the running transaction has ended, now the normal off */
	if (pnl.off_req != 0u && pnl_on()) {
		normal_off();
		return;
	}
	pnl_go((res == AUX_OK) ? pnl.aux_ok_step : pnl.aux_fail_step);
}

/**
 * pnl_main_step() - run the current state of the step machine (docs/panel_states.md)
 *
 * Dispatch only: each phase is one contiguous range of S_* numbers and one step function.
 *
 * Context: main loop (svc_panel_run()), timer TMR_PNL or the next pass.
 */
void pnl_main_step(void)
{
	if (pnl.step == S_REST) { /* nothing to do; side jobs keep running */
		pnl.idle = 1u;
		return;
	}
	pnl.idle = 0u; /* a wait that allows side jobs sets it again */
	if (pnl_lab_park_point())
		return;
	if (pnl.step <= S_CMU_POLL)
		pnl_ga_up_step();
	else if (pnl.step <= S_OFFWAIT)
		pnl_off_state_step();
	else if (pnl.step <= S_HPD)
		pnl_power_on_step();
	else if (pnl.step <= S_LC_D0END)
		pnl_link_config_d0_step();
	else if (pnl.step <= S_T3)
		pnl_link_caps_step();
	else if (pnl.step <= S_LT_SPREAD_WR)
		pnl_link_train_setup_step();
	else if (pnl.step <= S_LT_CRCHK)
		pnl_link_train_cr_step();
	else if (pnl.step <= S_LT_EQCHK)
		pnl_link_train_eq_step();
	else if (pnl.step <= S_ATT_NEXT)
		pnl_link_train_end_step();
	else if (pnl.step <= S_BLCHK_DVS)
		video_on_step();
	else if (pnl.step <= S_BLCHK_LINK)
		backlight_check_step();
	else if (pnl.step <= S_OFF3)
		pnl_power_off_step();
	else if (pnl.step == S_AUX)
		aux_end_step();
	else if (pnl.step == S_DISP_TIMING || pnl.step == S_DISP_CLOCK)
		pnl_ga_up_step();
	else if (CHIP_DPLL_STEPS && pnl.step >= S_GAP_IDLE)
		pnl_gap_step();
	else
		pnl_lab_end_step(pnl.step); /* S_LAB_LTEND, S_LAB_LTEND2 (LAB) */
}

/* ========================================== the 1000 ms period (side jobs: svc_panel_jobs.c) */

/* the 1000 ms period */
static void period(void)
{
	k_timer_start(TMR_PNL_PER, PERIOD_MS);
	pnl.sec++;
	if (pnl.state == PS_LIT) {
		if (pnl.lit_sec < U8_MAX)
			pnl.lit_sec++;
		/* 60 s in LIT without a break */
		if (pnl.lit_sec >= LIT_CLEAR_S && pnl.fails != 0u) {
			pnl.fails = 0u;
			st_m1a[PL_FAILS] = 0u;
		}
	}
	if (pnl_video_running())
		pnl.mon_due = 1u;
	if (k_dclk_up)
		pnl.crc_due = 1u;
	pnl_lab_park_tick();
	pnl_jobs_kick();
}

/* ================================================================ entry */

void svc_panel_run(uint8_t ev)
{
	switch (ev) {
	/* end of M0 phase 07 (safe mode: of phase 06, spec/seq/fault_paths.tsv) */
	case EV_START:
		pnl.ga_try = 0u;
		pnl.bl_free = false;
		pnl.safe_run = k_safe ? 1u : 0u;
		pnl.step = S_GA_UP;
		pnl_main_step();
		break;
	case EV_TIMER:
	case EV_STEP:
		if (pnl.job != J_NONE)
			pnl.main_due = 1u;
		else
			pnl_main_step();
		break;
	case EV_RUNCLK: /* M0 phase 08 has its result: clock and eDP pins, display free run */
		pnl_tx_power_up();
		break;
	case EV_MON:
		period();
		break;
	case EV_CMD:
		cmd_run();
		break;
	case EV_A0:
		pnl_jobs_kick();
		break;
	case EV_JOB:
		pnl_job_run();
		break;
	case EV_DISP_STREAM: /* M1b handover: stream of a display plan */
		pnl_disp_stream();
		break;
	case EV_DISP_SHOW: /* the picture is on: the boot backlight hold ends (design:boot-hold) */
		pnl_disp_show();
		break;
	case EV_PNL_SAVE: /* M2: no signal, power saving (svc/svc_panel_psave.c) */
	case EV_PNL_WAKE:
	case EV_PNL_KEYWAKE: /* BL-164: a key wake (spec/power/power.md KW3) */
		pnl_psave_run(ev);
		break;
	default:
		/* svc_panel_gap(); between two steps pnl_divert() is asked anyway */
		if (CHIP_DPLL_STEPS && ev == EV_DISP_GAP && pnl.idle != 0u && pnl.job == J_NONE)
			(void)pnl_divert();
		break;
	}
	pnl_lab_after_event(ev);
}
