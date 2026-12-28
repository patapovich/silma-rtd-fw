// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * panel service: side jobs between steps: link monitor and retrain, debug AUX requests,
 * frame CRC copy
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

/* the panel states in which the debug AUX request is answered "not available" */
static uint8_t aux_req_unavailable(void)
{
	return (pnl.state == PS_OFF || pnl.state == PS_GA_DOWN || pnl.state == PS_OFF_WAIT ||
		pnl.state == PS_POWERING_OFF || pnl.state == PS_FAULT || pnl.state == PS_HELD_OFF) ?
		       1u :
		       0u;
}

static void job_go(uint8_t next)
{
	pnl.job = next;
	k_post(SVC_PANEL, EV_JOB);
}

static void job_wait(uint8_t next, uint16_t ms)
{
	pnl.job = next;
	k_timer_start(TMR_PNL_JOB, ms);
}

static void job_aux(uint8_t ah, uint8_t am, uint8_t al, uint8_t n, uint8_t next)
{
	aux_rq.cmd = AUX_NATIVE_RD; /* jobs issue native reads only */
	aux_rq.addr_hi = ah;
	aux_rq.addr_mid = am;
	aux_rq.addr_lo = al;
	aux_rq.n = n;
	dp_aux_start(0u);
	pnl.aux_job_next = next;
	job_go(J_AUX);
}

static void job_end(void)
{
	pnl.job = J_NONE;
	if (pnl.main_due != 0u) { /* the step machine's event came while the job ran */
		pnl.main_due = 0u;
		pnl_main_step();
		return;
	}
	if (pnl.idle != 0u && (pnl.off_req != 0u || pnl.rt_req != 0u || SVC_STREAM_GAP())) {
		if (pnl_divert())
			return;
	}
	pnl_jobs_kick();
}

/*
 * Debug AUX request (debug_panel.md): the request block is taken with INT1 masked; the service
 * checks it again before it uses it
 */
static void aux_req_take(void)
{
	uint8_t addr_hi;
	uint8_t addr_mid;
	uint8_t addr_lo;
	uint8_t len;
	uint8_t state;
	uint8_t run = 0u;

	k_int1_off();
	state = aux_req[AR_STATE];
	addr_hi = aux_req[AR_ADDR];
	addr_mid = aux_req[AR_ADDR_MID];
	addr_lo = aux_req[AR_ADDR_LO];
	len = aux_req[AR_N];
	if (state == ARS_PENDING) {
		if (addr_hi > DPCD_ADDR_HI_MAX || len == 0u || len > AUX_MAX) {
			aux_req[AR_STATE] = ARS_BAD;
		} else if (aux_req_unavailable()) {
			aux_req[AR_STATE] = ARS_NA;
		} else {
			aux_req[AR_STATE] = ARS_RUNNING;
			run = 1u;
		}
	}
	k_int1_on();
	if (run) {
		/* the block lies in the DEBUG poke range: the length is kept here */
		pnl.req_n = len;
		job_aux(addr_hi, addr_mid, addr_lo, len, J_AUX_REQ_END);
	} else {
		job_end();
	}
}

/* debug AUX request done (debug_panel.md): result back to the request block */
static void aux_req_end(void)
{
	uint8_t idx;
	uint8_t len = pnl.req_n;

	if (pnl.job_res == AUX_OK)
		for (idx = 0u; idx < len && idx < AUX_MAX; idx++)
			aux_req[(uint8_t)(AR_DATA + idx)] = aux_rbuf[idx];
	aux_req[AR_EVENT] = aux_last_event;
	aux_req[AR_REPLY] = aux_last_reply;
	aux_req[AR_ATTEMPTS] = aux_attempts;
	aux_req[AR_ERR] = pnl.job_res;
	aux_req[AR_STATE] = (pnl.job_res == AUX_OK) ? ARS_DONE : ARS_FAILED; /* last */
	job_end();
}

/* link monitor, see seq/link_monitor.tsv steps 2-8: every 1000 ms in VIDEO and LIT */
static void mon_check(void)
{
	uint8_t idx;
	uint8_t bad;

	if (pnl.job_res == AUX_OK)
		for (idx = 0u; idx < DPCD_STATUS_LEN; idx++)
			st_m1a[(uint8_t)(PL_LINK + idx)] = aux_rbuf[idx];
	bad = (pnl.job_res != AUX_OK || pnl.mon_hpd == 0u ||
	       !dp_link_status_ok(&aux_rbuf[DPCD_ST_LANE01_IDX])) ?
		      1u :
		      0u;
	if (bad != 0u)
		pnl.mon_bad++;
	else
		pnl.mon_bad = 0u;
	/* two bad reads in a row: link lost */
	if (pnl.mon_bad >= MON_BAD_N && pnl_video_running()) {
		pnl.mon_bad = 0u;
		pnl.job = J_NONE;
		pnl_error(E_LINK_LOST);
		pnl_retrain(pnl.mon_hpd ? 0u : 1u);
		return;
	}
	job_end();
}

/*
 * D CRC copy, see seq/link_monitor.tsv steps 9-13: 2 ms after a D V sync event, with the
 * sequence byte odd while it is written
 */
static void crc_copy(void)
{
	uint8_t idx;

	pnl.crc_seq++;
	st_m1a[PL_CRC_SEQ] = pnl.crc_seq;         /* odd */
	if (svc_disp_crc_read(pnl_crc) != E_OK) { /* sequence byte stays odd: no valid copy */
		st_m1a[PL_FLAGS2] &= (uint8_t)(U8_MAX ^ PLF2_CRC_VALID);
		return;
	}
	for (idx = 0u; idx < PL_CRC_LEN; idx++)
		st_m1a[(uint8_t)(PL_CRC + idx)] = pnl_crc[idx];
	pnl.crc_seq++;
	st_m1a[PL_CRC_SEQ] = pnl.crc_seq; /* even */
	st_m1a[PL_FLAGS2] |= PLF2_CRC_VALID;
}

/*
 * J_AUX: one poll of the AUX transfer; at its end the result goes to the job that asked for it, or
 * a stuck AUX (pnl_aux_note()) ends the job with a fault-off
 */
static void aux_job_poll(void)
{
	uint8_t res;

	res = dp_aux_poll();
	if (res == AUX_BUSY) {
		job_go(J_AUX); /* look again in the next pass */
		return;
	}
	pnl.job_res = res;
	if (pnl_aux_note(res)) {
		pnl.job = J_NONE;
		pnl_fault_off(E_AUX_STUCK);
		return;
	}
	job_go(pnl.aux_job_next);
}

void pnl_job_run(void)
{
	switch (pnl.job) {
	case J_MON:
		pnl.mon_hpd = edptx_hpd();
		pnl_st_hpd(pnl.mon_hpd);
		job_aux(DPCD_ADDR_HI(DPCD_SINK_COUNT), DPCD_ADDR_MID(DPCD_SINK_COUNT),
			DPCD_ADDR_LO(DPCD_SINK_COUNT), DPCD_STATUS_LEN, J_MONCHK);
		break;
	case J_MONCHK:
		mon_check();
		break;
	case J_AUX_REQ:
		aux_req_take();
		break;
	case J_AUX_REQ_END:
		aux_req_end();
		break;
	case J_CRC:
		if (!k_dclk_up || !svc_disp_running()) {
			st_m1a[PL_FLAGS2] &= (uint8_t)(U8_MAX ^ PLF2_CRC_VALID);
			job_end();
			break;
		}
		svc_disp_dvs_clear(); /* clear the D V sync event */
		pnl.job_t0 = k_now16();
		job_wait(J_CRCPOLL, 1u);
		break;
	case J_CRCPOLL: /* poll for the D V sync, 50 ms timeout */
		if (svc_disp_dvs_seen()) {
			/* the CRC result settles after the D V sync */
			job_wait(J_CRCCOPY, CRC_SETTLE_MS);
		} else if (pnl_since(pnl.job_t0) >= DVS_TIMEOUT_MS) {
			st_m1a[PL_FLAGS2] &= (uint8_t)(U8_MAX ^ PLF2_CRC_VALID);
			job_end();
		} else {
			job_wait(J_CRCPOLL, 1u);
		}
		break;
	case J_CRCCOPY:
		crc_copy(); /* copy the six D CRC bytes, then mark the copy valid */
		job_end();
		break;
	case J_AUX:
		aux_job_poll();
		break;
	default:
		pnl.job = J_NONE;
		break;
	}
}

void pnl_jobs_kick(void)
{
	if (pnl.job != J_NONE)
		return;
	if (pnl_lab_aux_alone())
		return; /* the LAB probe or write runs alone (no AUX of a side job meanwhile) */
	if (aux_req[AR_STATE] == ARS_PENDING && aux_req_unavailable()) {
		job_go(J_AUX_REQ); /* answered "not available" in the next pass, no register access
				    */
		return;
	}
	if (pnl.idle == 0u)
		return;
	if (pnl.mon_due != 0u && pnl_video_running()) {
		pnl.mon_due = 0u;
		job_go(J_MON);
		return;
	}
	if (aux_req[AR_STATE] == ARS_PENDING &&
	    (pnl.state == PS_VIDEO || pnl.state == PS_LIT || pnl.state == PS_LAB_PARK)) {
		job_go(J_AUX_REQ);
		return;
	}
	if (pnl.crc_due != 0u) {
		pnl.crc_due = 0u;
		if (k_dclk_up)
			job_go(J_CRC);
	}
}
