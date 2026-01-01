/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * LAB-only part of the INT1 handler (spec/edp/lab.md): the checks of C5 20-23 and of the sweep
 * commands C5 30 / 33 / 34 / 35 / 36 (design:lab-sweep, design:cdr-learning; spec/debug_cmds.tsv).
 * Included through kernel/int1.h by kernel/isr_exint1.c only, in LAB builds; release and DEBUG
 * builds do not compile it. Plain C99 inline: SDCC inlines it into the handler and emits no body,
 * so the handler makes no call (its rule: no calls, no runtime helpers).
 */
#ifndef SILMA_KERNEL_INT1_LAB_H
#define SILMA_KERNEL_INT1_LAB_H

#include "kernel/dbg_cmd.h"

/**
 * int1_lab_sweep_test() - check a LAB sweep command (C5 30 / 33 / 34 / 35 / 36) in INT1
 * @b: the sweep code (first argument byte of C5)
 *
 * Checks the argument count, the sweep state the receiver service published in k_lab_st and, for
 * C5 35 / 36, the register and value against the generated CDR write table (lab_cdr_tab,
 * spec/video/lab_write_cdr.tsv); the row rule is checked again by the receiver service on a fresh
 * read. Refused while an earlier sweep command has not run yet. Writes no register (rule M1A.ISR).
 * Context: INT1 handler only.
 * Return: true when the command may be handed to the receiver service.
 */
inline bool int1_lab_sweep_test(uint8_t b)
{
	uint8_t s;
	uint8_t j;
	uint8_t pg;
	const uint8_t CODE *p;
	uint8_t ok = 0u;

	s = d_arg[1];
	if (k_lab_req != 0u) {
		ok = 0u;
	} else if (b == DBG_CMD_LAB_RX_RESET && d_n == DBG_CMD_LAB_RX_RESET_NARGS) {
		/* C5 30: restore the touched registers, then a whole re-search */
		ok = 1u;
	} else if (b == DBG_CMD_LAB_SWEEP_ARM && d_n == DBG_CMD_LAB_SWEEP_ARM_NARGS) {
		/* C5 33 s: s seconds armed (at most DBG_SWEEP_ARM_MAX_S), 0 = disarm */
		if (s == DBG_SWEEP_DISARM)
			ok = ((k_lab_st & K_LAB_ARMED) != 0u) ? 1u : 0u;
		else if (s <= DBG_SWEEP_ARM_MAX_S && (k_lab_st & K_LAB_RESEARCH) == 0u)
			ok = 1u;
	} else if (b == DBG_CMD_LAB_SWEEP_RETRIG && d_n == DBG_CMD_LAB_SWEEP_RETRIG_NARGS) {
		/* C5 34 k: only armed, k only of the named option bits */
		ok = ((k_lab_st & K_LAB_ARMED) != 0u &&
		      (s & (uint8_t)~(DBG_RETRIG_KEEP_ADAPT | DBG_RETRIG_SKIP_KOFS)) == 0u) ?
			     1u :
			     0u;
	} else if (b == DBG_CMD_LAB_LEARN && d_n == DBG_CMD_LAB_LEARN_NARGS) {
		/* C5 38 n: learning off / on */
		ok = (s <= DBG_LEARN_ON) ? 1u : 0u;
	} else if (b == DBG_CMD_LAB_L1_FORCE && d_n == DBG_CMD_LAB_L1_FORCE_NARGS) {
		/* C5 39 s: level 1 forced for s seconds (test L2b), 0 = stop */
		ok = (s <= DBG_SWEEP_ARM_MAX_S) ? 1u : 0u;
	} else if (b == DBG_CMD_LAB_L15 && d_n == DBG_CMD_LAB_L15_NARGS) {
		/* C5 3A v: ride-through option (test L15) */
		ok = (s <= DBG_L15_RIDE) ? 1u : 0u;
	} else if (b == DBG_CMD_LAB_LQ_HOST && d_n == DBG_CMD_LAB_LQ_HOST_NARGS) {
		/* C5 3C n: LQ-host off / on / read twice (test L2); the gates are checked in main
		 */
		ok = (s <= DBG_LQ_HOST_READ2) ? 1u : 0u;
	} else if (b == DBG_CMD_LAB_TMDS_CRC && d_n == DBG_CMD_LAB_TMDS_CRC_NARGS) {
		/*
		 * C5 3D t: TMDS CRC-48 with crcts t (spec/video/lab_tmds_crc.md); the lock and
		 * a running calculation are checked in main
		 */
		ok = (s <= DBG_TCRC_T_MAX) ? 1u : 0u;
	} else if (((b == DBG_CMD_LAB_SWEEP_WRITE && d_n == DBG_CMD_LAB_SWEEP_WRITE_NARGS) ||
		    (b == DBG_CMD_LAB_SWEEP_WRITE_MAC &&
		     d_n == DBG_CMD_LAB_SWEEP_WRITE_MAC_NARGS)) &&
		   (k_lab_st & K_LAB_ARMED) != 0u) {
		/*
		 * C5 35 lo v (page 1D) / C5 36 lo v (page 02): a row of the CDR write table
		 * on the command's page, v inside its mask
		 */
		pg = (b == DBG_CMD_LAB_SWEEP_WRITE) ? LAB_CDR_PAGE_PHY : LAB_CDR_PAGE_MAC;
		p = lab_cdr_tab;
		for (j = 0u; j < LAB_CDR_ENTRIES; j++) {
			if (pg == p[LAB_CDR_ROW_PAGE] && s == p[LAB_CDR_ROW_LO] &&
			    (d_arg[2] & (uint8_t)(U8_MAX ^ p[LAB_CDR_ROW_MASK])) == 0u) {
				ok = 1u;
				break;
			}
			p += LAB_CDR_ENTRY_SIZE;
		}
	}
	return ok != 0u;
}

/**
 * int1_lab_post() - hand an accepted LAB sweep command to the receiver service
 * @b: the accepted test code
 *
 * Context: INT1 handler only, after the command was accepted.
 * Return: true when @b is a sweep command (posted here), false for every other code.
 */
inline bool int1_lab_post(uint8_t b)
{
	if (!DBG_CMD_TO_HDMI(b))
		return false;
	k_lab_arg1 = d_arg[1];
	k_lab_arg2 = d_arg[2];
	k_lab_req = b;
	K_RAW_POST(K_RAW_LAB1D);
	return true;
}

/**
 * int1_lab_armed() - the LAB sweep is armed (80 01 is refused while it is)
 *
 * Context: INT1 handler only.
 * Return: true while C5 33 holds the sweep armed.
 */
inline bool int1_lab_armed(void)
{
	return (k_lab_st & K_LAB_ARMED) != 0u;
}

/**
 * int1_lab_test() - check a LAB test command (C5 20-23) in the INT1 handler
 * @b: the test code (first argument byte of C5)
 * @n: the panel state (PS_*) read once by the caller
 * @g: the allowlist gates in force (GATE_* bits)
 *
 * Checks the argument count and ranges, the panel state, GA_UP and, for C5 23, the address, value
 * and gate against the generated LAB write table; C5 30 / 33 / 34 / 35 go to int1_lab_sweep_test().
 *
 * - C5 20 p: 01 park (from the off states, not E_CLK, or a running bring-up); 00, 02 in LAB_PARK.
 * - C5 21 k: the AUX probe, k bits 6:2 = 0, only in LAB_PARK with the eDP clock on.
 * - C5 22 v: v 3 reads only (GA_UP); v 0-2, 4 only with panel VCC off (HELD_OFF, FAULT not E_CLK).
 * - C5 23 lo hi v: a row of the generated LAB write table, v inside its mask, its gate in force;
 *   only in LAB_PARK or HELD_OFF.
 *
 * Writes no register (rule M1A.ISR). Context: INT1 handler only. Return: true when the command may
 * be handed to the panel service.
 */
inline bool int1_lab_test(uint8_t b, uint8_t n, uint8_t g)
{
	uint8_t lv;
	uint8_t j;
	uint16_t a;
	const uint8_t CODE *p;
	uint8_t ok = 0u;

	if (d_n == DBG_CMD_LAB_PARK_NARGS && b == DBG_CMD_LAB_PARK) { /* C5 20 p */
		lv = d_arg[1];
		if (lv == DBG_LAB_PARK_ENTER) {
			ok = (k_ga_up && !k_pnl_eclk &&
			      (n == PS_OFF || n == PS_OFF_WAIT || n == PS_HELD_OFF ||
			       n == PS_FAULT || n == PS_VCC_ON || n == PS_LINK_CONFIG ||
			       n == PS_TRAINING)) ?
				     1u :
				     0u;
		} else if (lv == DBG_LAB_PARK_LEAVE || lv == DBG_LAB_PARK_GO_ON) {
			ok = (n == PS_LAB_PARK) ? 1u : 0u;
		}
	} else if (d_n == DBG_CMD_LAB_AUX_NARGS && b == DBG_CMD_LAB_AUX) { /* C5 21 k */
		ok = ((d_arg[1] & DBG_LAB_AUX_ZERO_MASK) == 0u && n == PS_LAB_PARK && k_tx_up) ?
			     1u :
			     0u;
	} else if (d_n == DBG_CMD_LAB_CMU_NARGS && b == DBG_CMD_LAB_CMU) { /* C5 22 v */
		lv = d_arg[1];
		if (lv == DBG_LAB_CMU_READ) {
			ok = k_ga_up ? 1u : 0u;
		} else if (lv <= DBG_LAB_CMU_MAX) {
			ok = (k_ga_up && !k_pnl_eclk && (n == PS_HELD_OFF || n == PS_FAULT)) ? 1u :
											       0u;
		}
	} else if (d_n == DBG_CMD_LAB_WRITE_NARGS && b == DBG_CMD_LAB_WRITE) { /* C5 23 lo hi v */
		if (k_ga_up && (n == PS_LAB_PARK || n == PS_HELD_OFF)) {
			a = U16(d_arg[2], d_arg[1]);
			lv = d_arg[3];
			p = lab_tab;
			for (j = 0u; j < LAB_ENTRIES; j++) {
				if (a == U16(p[0], p[1]) && (lv & (uint8_t)(U8_MAX ^ p[2])) == 0u &&
				    (p[4] & (uint8_t)(U8_MAX ^ g)) == 0u) {
					ok = 1u;
					break;
				}
				p += LAB_ENTRY_SIZE;
			}
		}
	} else if (DBG_CMD_TO_HDMI(b)) {
		ok = int1_lab_sweep_test(b) ? 1u : 0u;
	}
	return ok != 0u;
}

#endif /* SILMA_KERNEL_INT1_LAB_H */
