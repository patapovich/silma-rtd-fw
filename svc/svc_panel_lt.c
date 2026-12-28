// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel service, link part (see seq/link_training.tsv, eDP 1.4 link training): link
 * configuration (DPCD 0x000-0x00F, 0x100-0x108), clock recovery and channel equalization with the
 * lane adjust requests, the training end. Steps of the panel step machine; svc/svc_panel.c
 * dispatches them (svc/svc_panel_int.h).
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

/* the lane-set bytes of lib/dp_link to the sink (0x103-0x106), after the pattern (0x102) if any */
static void lane_write(uint8_t pattern, uint8_t ok)
{
	const uint8_t XDATA *lane_set = dp_lt_lane_set();
	uint8_t first = 0u; /* aux_wbuf index of L0 */
	uint16_t addr = DPCD_TRAINING_LANE0_SET;
	uint8_t lane;

	if (pattern != 0u) { /* 0x102 = pattern, then L0-L3 */
		aux_wbuf[0] = pattern;
		first = 1u;
		addr = DPCD_TRAINING_PATTERN_SET;
	}
	for (lane = 0u; lane < DPCD_LANES_MAX; lane++)
		aux_wbuf[(uint8_t)(first + lane)] = lane_set[lane];
	pnl_aux_go(AUX_NATIVE_WR, addr, (uint8_t)(first + DPCD_LANES_MAX), 0u, ok, S_LT_FAIL);
}

/*
 * the status bytes 0x202-0x207 just read into st_m1a: the record copy (debug port, fault
 * report); the training decision uses the copy dp_lt_next() takes from aux_rbuf
 */
static void lst_take(void)
{
	uint8_t idx;

	for (idx = 0u; idx < DPCD_LT_STATUS_LEN; idx++)
		st_m1a[(uint8_t)(PL_DPCD(DPCD_LANE0_1_STATUS) + idx)] = aux_rbuf[idx];
}

/*
 * the end of one attempt (pass handled elsewhere): next attempt after 5 ms, or the failed bring-up
 */
static void attempt_failed(uint8_t err)
{
	pnl_error(err);
	pnl_wait_ms(S_ATT_NEXT, ATTEMPT_GAP_MS); /* wait after every attempt */
}

/**
 * pnl_link_config_d0_step() - link configuration: the sink to D0 (R3.AUXWIN)
 *
 * See seq/link_training.tsv steps 2-3.
 *
 * Context: main loop, step machine (main_step()); runs the current state once.
 */
void pnl_link_config_d0_step(void) BANKED
{
	switch (pnl.step) {
	case S_LC:
		if (pnl_divert())
			break;
		if (!pnl.retraining)
			pnl_set_state(PS_LINK_CONFIG);
		pnl.attempts++;
		st_m1a[PL_ATTEMPTS] = pnl.attempts;
		pnl.fault_err = E_AUX_D0;
		pnl_aux_w1(DPCD_SET_POWER, DPCD_POWER_D0, S_LC_D0END, S_LC_D0END);
		break;
	case S_LC_D0W: /* R3.AUXWIN: the same write again (not a new attempt) */
		if (pnl_divert())
			break;
		pnl_aux_w1(DPCD_SET_POWER, DPCD_POWER_D0, S_LC_D0END, S_LC_D0END);
		break;
	case S_LC_D0END:
		/* once per bring-up, after the first 0x600 transaction */
		if (pnl.lc_rec != 0u) {
			pnl.lc_rec = 0u;
			edptx_hpd_record_read((uint8_t XDATA *)&st_m1a[PL_HPD_FLAGS]);
		}
		if (aux_replied)
			pnl.auxwin = 0u; /* a reply of any kind ends the window */
		if (pnl.aux_res == AUX_OK) {
			pnl.auxwin = 0u;
			pnl_wait_ms(S_LC_D0CHK, D0_WAKE_MS); /* sink wake-up */
			break;
		}
		if (pnl.auxwin != 0u && pnl_since(pnl.auxwin_t0) < AUXWIN_MS) {
			/* every 5 ms until a reply or 250 ms after FE21 = 1 */
			pnl_wait_ms(S_LC_D0W, ATTEMPT_GAP_MS);
			break;
		}
		pnl.auxwin = 0u;
		attempt_failed(E_AUX_D0); /* link configuration failed: no training-end steps */
		break;
	default:
		break;
	}
}

/**
 * pnl_link_caps_step() - link configuration: D0 check, receiver capabilities, T3
 *
 * See seq/link_training.tsv steps 4-6.
 *
 * Context: main loop, step machine (main_step()); runs the current state once.
 */
void pnl_link_caps_step(void) BANKED
{
	uint8_t idx;

	switch (pnl.step) {
	case S_LC_D0CHK:
		pnl.fault_err = E_AUX_D0;
		pnl_aux_go(AUX_NATIVE_RD, DPCD_SET_POWER, 1u, SILMA_DEBUG ? 1u : 0u, S_LC_CAPS,
			   S_LC_FAIL); /* read the power state back */
		break;
	case S_LC_CAPS:
		st_m1a[PL_AUXT_1] = SILMA_DEBUG ? aux_time : REC_NONE;
		if (aux_rbuf[0] != DPCD_POWER_D0) {
			attempt_failed(E_AUX_D0);
			break;
		}
		pnl.fault_err = E_AUX_CAPS;
		pnl_aux_go(AUX_NATIVE_RD, DPCD_RX_CAP_BASE, DPCD_RX_CAP_LEN, SILMA_DEBUG ? 1u : 0u,
			   S_LC_CAPSCHK, S_LC_FAIL); /* receiver capabilities, 16 bytes */
		break;
	case S_LC_CAPSCHK:
		st_m1a[PL_AUXT_16] = SILMA_DEBUG ? aux_time : REC_NONE;
		for (idx = 0u; idx < DPCD_RX_CAP_LEN; idx++)
			st_m1a[(uint8_t)(PL_CAPS + idx)] = aux_rbuf[idx];
		if ((uint8_t)(aux_rbuf[DPCD_CAP_LANES_IDX] & DPCD_MAX_LANE_COUNT_M) < panel.lanes ||
		    aux_rbuf[DPCD_CAP_RATE_IDX] == 0u) {
			attempt_failed(E_AUX_CAPS);
			break;
		}
		pnl.enh_frame =
			((aux_rbuf[DPCD_CAP_LANES_IDX] & DPCD_ENHANCED_FRAME_CAP) != 0u) ? 1u : 0u;
		pnl.framing_change =
			((aux_rbuf[DPCD_EDP_CONFIG_CAP_OFS] & DPCD_EDP_FRAMING_CHANGE_CAP) != 0u) ?
				1u :
				0u;
		pnl.assr = ((aux_rbuf[DPCD_EDP_CONFIG_CAP_OFS] & DPCD_EDP_ASSR_CAP) != 0u) ? 1u :
											     0u;
		/* once per panel power-on: is it the panel of this image (spec/edp/panel_id.md)? */
		pnl_go((pnl.need_t3 != 0u && !pnl.retraining) ? S_ID : S_T3);
		break;
	case S_LC_FAIL: /* AUX failure in the link configuration: no end steps */
		attempt_failed(pnl.fault_err);
		break;
	case S_T3: /* wait T3: >= 50 ms after HPD high (or the T2 timeout) */
		if (pnl_divert())
			break;
		if (pnl.need_t3 != 0u && pnl_since(pnl.t_hpd) < panel.t_lt_after_hpd) {
			pnl_wait_ms(S_T3, (uint16_t)(panel.t_lt_after_hpd - pnl_since(pnl.t_hpd)));
			break;
		}
		pnl.need_t3 = 0u;
		if (!pnl.retraining)
			pnl_set_state(PS_TRAINING);
		pnl_go(S_LT_BW_SET);
		break;
	default:
		break;
	}
}

/**
 * pnl_link_train_setup_step() - training set-up: rate, lanes, framing, spread
 *
 * See seq/link_training.tsv steps 7-29.
 *
 * Context: main loop, step machine (pnl_main_step()); runs the current state once.
 */
void pnl_link_train_setup_step(void) BANKED
{
	uint8_t val;

	switch (pnl.step) {
	case S_LT_BW_SET:
		pnl.fault_err = E_AUX_LT;
		st_m1a[PL_LINK_BW_SET] = panel.link_rate;
		pnl_aux_w1(DPCD_LINK_BW_SET, panel.link_rate, S_LT_LANE_SET, S_LT_FAIL);
		break;
	case S_LT_LANE_SET:
		val = pnl.framing_change ?
			      panel.lanes :
			      (uint8_t)(panel.lanes |
					(pnl.enh_frame ? DPCD_ENHANCED_FRAME_EN : 0x00u));
		st_m1a[PL_LANE_COUNT_SET] = val;
		/* lane count, plus enhanced framing if the sink has no framing change */
		pnl_aux_w1(DPCD_LANE_COUNT_SET, val, pnl.framing_change ? S_LT_EDP_CFG : S_LT_TX,
			   S_LT_FAIL);
		break;
	case S_LT_EDP_CFG:
		st_m1a[PL_EDP_CONFIG_SET] = DPCD_EDP_FRAMING_CHANGE_EN;
		pnl_aux_w1(DPCD_EDP_CONFIGURATION_SET, DPCD_EDP_FRAMING_CHANGE_EN, S_LT_TX,
			   S_LT_FAIL); /* eDP framing change enable */
		break;
	case S_LT_TX:
		/* framing and lane routing of the transmitter */
		edptx_set_link(pnl.framing_change || pnl.enh_frame);
		/* pre-emphasis and drive of every lane */
		edptx_set_drive(pnl.drive, panel.preemph);
		edptx_training_begin(); /* pattern generator to BIST mode, FIFO reset */
		pnl_aux_go(AUX_NATIVE_RD, DPCD_DOWN_STREAM_PORT_COUNT, 1u, 0u, S_LT_SPREAD_RD,
			   S_LT_FAIL); /* sink support for ignoring the MSA timing */
		break;
	case S_LT_SPREAD_RD:
		pnl.msa_ok = ((aux_rbuf[0] & DPCD_MSA_TIMING_PAR_IGNORED) != 0u) ? 1u : 0u;
		pnl_aux_go(AUX_NATIVE_RD, DPCD_DOWNSPREAD_CTRL, 1u, 0u, S_LT_SPREAD_WR, S_LT_FAIL);
		break;
	case S_LT_SPREAD_WR:
		val = (uint8_t)(aux_rbuf[0] & DPCD_SPREAD_AMP_CLR); /* no downspread */
		/* down-spread only on a profile that asks for it and a sink that takes it */
		if (panel.ssc != 0u && (st_m1a[(uint8_t)(PL_CAPS + DPCD_CAP_SPREAD_IDX)] &
					DPCD_MAX_DOWNSPREAD_05) != 0u)
			val |= DPCD_SPREAD_AMP;
		if (panel.msa_timing_par_ignore != 0u && pnl.msa_ok != 0u)
			val |= DPCD_MSA_TIMING_PAR_IGNORE_EN;
		else
			val &= DPCD_MSA_IGNORE_CLR;
		st_m1a[PL_DOWNSPREAD_SET] = val;
		pnl_aux_w1(DPCD_DOWNSPREAD_CTRL, val, S_LT_TPS1, S_LT_FAIL);
		break;
	default:
		break;
	}
}

/**
 * pnl_link_train_cr_step() - training clock recovery: TPS1, status, drive adjust
 *
 * See seq/link_training.tsv steps 30-35.
 *
 * Context: main loop, step machine (pnl_main_step()); runs the current state once.
 */
void pnl_link_train_cr_step(void) BANKED
{
	uint8_t next;

	switch (pnl.step) {
	case S_LT_TPS1:
		/* transmitter SSC as the 0x107 bit 4 just written (its record copy), pattern 1 */
		edptx_send_tps1((st_m1a[PL_DOWNSPREAD_SET] & DPCD_SPREAD_AMP) != 0u);
		dp_lt_begin();
		lane_write(DPCD_TPS1, S_LT_CRREAD); /* TPS1 and the lane set bytes */
		break;
	case S_LT_CRREAD:
		pnl_wait_ms(S_LT_CRRD, LT_READ_MS); /* training read interval */
		break;
	case S_LT_CRRD:
		pnl_aux_go(AUX_NATIVE_RD, DPCD_LANE0_1_STATUS, DPCD_LT_STATUS_LEN, 0u, S_LT_CRCHK,
			   S_LT_FAIL); /* lane status and adjust requests */
		break;
	case S_LT_CRCHK:
		lst_take();
		next = dp_lt_next(aux_rbuf);
		if (next == DP_LT_SEND_TPS2) {
			pnl_go(S_LT_TPS2);
			break;
		}
		if (next == DP_LT_FAIL_CR) {
			pnl.fault_err = E_LT_CR;
			pnl_go(S_LT_FAIL);
			break;
		}
		lane_write(0x00u, S_LT_CRREAD); /* DP_LT_SET_DRIVE */
		break;
	default:
		break;
	}
}

/**
 * pnl_link_train_eq_step() - link training channel equalisation
 *
 * See seq/link_training.tsv steps 36-41.
 *
 * Context: main loop, step machine (main_step()); runs the current state once.
 */
void pnl_link_train_eq_step(void) BANKED
{
	uint8_t next;

	switch (pnl.step) {
	case S_LT_TPS2:
		edptx_send_tps2();                  /* send pattern 2 */
		lane_write(DPCD_TPS2, S_LT_EQREAD); /* TPS2 and the lane set bytes */
		break;
	case S_LT_EQREAD:
		pnl_wait_ms(S_LT_EQRD, LT_READ_MS); /* training read interval */
		break;
	case S_LT_EQRD:
		pnl_aux_go(AUX_NATIVE_RD, DPCD_LANE0_1_STATUS, DPCD_LT_STATUS_LEN, 0u, S_LT_EQCHK,
			   S_LT_FAIL); /* lane status */
		break;
	case S_LT_EQCHK:
		lst_take();
		next = dp_lt_next(aux_rbuf);
		if (next == DP_LT_DONE) {
			pnl_go(S_LT_PASS);
			break;
		}
		if (next != DP_LT_SET_DRIVE) { /* DP_LT_FAIL_CR: CR lost; DP_LT_FAIL_EQ */
			pnl.fault_err = (next == DP_LT_FAIL_CR) ? E_LT_CR : E_LT_EQ;
			pnl_go(S_LT_FAIL);
			break;
		}
		lane_write(0x00u, S_LT_EQREAD);
		break;
	default:
		break;
	}
}

/**
 * pnl_link_train_end_step() - link training end: pass, ASSR, fail, next attempt
 *
 * See seq/link_training.tsv steps 42-49.
 *
 * Context: main loop, step machine (main_step()); runs the current state once.
 */
void pnl_link_train_end_step(void) BANKED
{
	switch (pnl.step) {
	case S_LT_PASS:
		pnl.fault_err = E_AUX_LT;
		/* training pattern off */
		pnl_aux_w1(DPCD_TRAINING_PATTERN_SET, DPCD_TP_OFF,
			   pnl.assr ? S_LT_ASSR : S_LT_ENDPASS, S_LT_FAIL_TPS_OFF);
		break;
	case S_LT_ASSR:
		st_m1a[PL_EDP_CONFIG_SET] = DPCD_EDP_ASSR_FRAMING;
		pnl_aux_w1(DPCD_EDP_CONFIGURATION_SET, DPCD_EDP_ASSR_FRAMING, S_LT_ASSRR,
			   S_LT_FAIL); /* framing change and alternate scrambler reset */
		break;
	case S_LT_ASSRR:
		/* read the eDP configuration back */
		pnl_aux_go(AUX_NATIVE_RD, DPCD_EDP_CONFIGURATION_SET, 1u, 0u, S_LT_ASSRCHK,
			   S_LT_FAIL);
		break;
	case S_LT_ASSRCHK:
		if (aux_rbuf[0] != DPCD_EDP_ASSR_FRAMING) {
			pnl.fault_err = E_AUX_LT;
			pnl_go(S_LT_FAIL);
			break;
		}
		pnl_go(S_LT_ENDPASS);
		break;
	case S_LT_ENDPASS:
		edptx_scrambler_on(pnl.assr);             /* scrambler seed, scrambling on */
		edptx_training_off();                     /* idle pattern, BIST off */
		pnl_wait_ms(S_VID_SETUP, ATTEMPT_GAP_MS); /* wait after every attempt */
		break;
	case S_LT_FAIL: /* fail path: 0x102 = 00 once, its result only recorded */
		pnl_error(pnl.fault_err);
		pnl_aux_w1(DPCD_TRAINING_PATTERN_SET, DPCD_TP_OFF, S_LT_FAILEND, S_LT_FAILEND);
		break;
	case S_LT_FAIL_TPS_OFF: /* the pass path's 0x102 = 00 failed: no second 0x102 write */
		pnl_error(E_AUX_LT);
		pnl_go(S_LT_FAILEND);
		break;
	case S_LT_FAILEND:
		edptx_training_off();                    /* idle pattern, BIST off */
		pnl_wait_ms(S_ATT_NEXT, ATTEMPT_GAP_MS); /* wait after every attempt */
		break;
	case S_ATT_NEXT:
		if (pnl_divert())
			break;
		if (pnl.attempts >= ATTEMPTS_MAX) {
			pnl_fault_off(pnl.last_err);
			break;
		}
		pnl_go(S_LC);
		break;
	default:
		break;
	}
}
