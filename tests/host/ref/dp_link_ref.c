// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Frozen copy (host reference, not built into any image): the decision code of
 * svc/svc_panel_lt.c at 3ca8506 (req_of, lane_byte, adjust_cr, adjust_eq and the S_LT_CRCHK /
 * S_LT_EQCHK checks), with pnl.lset / same / reads / lst as the file's own state. The step
 * results are returned as the DP_LT_* codes of lib/dp_link.h instead of pnl_go() targets.
 */
#include "tests/host/ref/dp_link_ref.h"
#include "lib/dp_link.h"
#include "lib/dpcd.h"

#define CR_READS_MAX DP_LT_CR_READS_MAX
#define CR_SAME_MAX  DP_LT_CR_SAME_MAX
#define EQ_READS_MAX DP_LT_EQ_READS_MAX

uint8_t ref_lset[4];
static uint8_t same[4];
static uint8_t reads;
static const uint8_t *lst;

static uint8_t req_of(uint8_t lane)
{
	uint8_t req = lst[(uint8_t)(DPCD_ADJ_REQ_OFS + (lane >> 1))];

	if ((lane & 1u) != 0u)
		req = (uint8_t)(req >> 4);
	return (uint8_t)(req & DPCD_ADJ_LANE_M);
}

static uint8_t lane_byte(uint8_t swing, uint8_t pre)
{
	uint8_t set = (uint8_t)(swing | (uint8_t)(pre << 3));

	if (swing == DPCD_LEVEL_MAX)
		set |= DPCD_MAX_SWING_REACHED;
	if (pre == DPCD_LEVEL_MAX)
		set |= DPCD_MAX_PREEMPH_REACHED;
	return set;
}

static uint8_t adjust_cr(void)
{
	uint8_t lane, req, swing, pre, cur;

	for (lane = 0u; lane < DPCD_LANES_MAX; lane++) {
		req = req_of(lane);
		swing = (uint8_t)(req & DPCD_SWING_M);
		pre = (uint8_t)(req >> 2);
		cur = (uint8_t)(ref_lset[lane] & DPCD_SWING_M);
		if (swing == cur) {
			if (cur == DPCD_LEVEL_MAX)
				return 1u;
			same[lane]++;
			if (same[lane] >= CR_SAME_MAX)
				return 1u;
		} else {
			same[lane] = 0u;
		}
		if ((uint8_t)(swing + pre) > DPCD_LEVEL_MAX)
			swing = (uint8_t)(DPCD_LEVEL_MAX - pre);
		ref_lset[lane] = lane_byte(swing, pre);
	}
	return 0u;
}

static void adjust_eq(void)
{
	uint8_t lane, req, swing, pre;

	for (lane = 0u; lane < DPCD_LANES_MAX; lane++) {
		req = req_of(lane);
		swing = (uint8_t)(req & DPCD_SWING_M);
		pre = (uint8_t)(req >> 2);
		if ((uint8_t)(swing + pre) > DPCD_LEVEL_MAX)
			pre = (uint8_t)(DPCD_LEVEL_MAX - swing);
		ref_lset[lane] = lane_byte(swing, pre);
	}
}

void ref_lt_tps1(void)
{
	uint8_t lane;

	for (lane = 0u; lane < DPCD_LANES_MAX; lane++) {
		ref_lset[lane] = 0u;
		same[lane] = 0u;
	}
	reads = 0u;
}

void ref_lt_tps2(void)
{
	reads = 0u;
}

uint8_t ref_lt_cr_check(const uint8_t *status)
{
	lst = status;
	reads++;
	if ((lst[DPCD_LT_LANE01_IDX] & DPCD_LANE01_CLK_OK) == DPCD_LANE01_CLK_OK &&
	    (lst[DPCD_LT_LANE23_IDX] & DPCD_LANE23_CLK_OK) == DPCD_LANE23_CLK_OK)
		return DP_LT_SEND_TPS2;
	if (adjust_cr() != 0u || reads >= CR_READS_MAX)
		return DP_LT_FAIL_CR;
	return DP_LT_SET_DRIVE;
}

uint8_t ref_lt_eq_check(const uint8_t *status)
{
	lst = status;
	reads++;
	if ((lst[DPCD_LT_LANE01_IDX] & DPCD_LANE01_CLK_OK) != DPCD_LANE01_CLK_OK ||
	    (lst[DPCD_LT_LANE23_IDX] & DPCD_LANE23_CLK_OK) != DPCD_LANE23_CLK_OK)
		return DP_LT_FAIL_CR;
	if (lst[DPCD_LT_LANE01_IDX] == DPCD_LANE01_DONE &&
	    lst[DPCD_LT_LANE23_IDX] == DPCD_LANE23_DONE &&
	    (lst[DPCD_LT_ALIGN_IDX] & DPCD_LANES_ALIGNED) != 0u)
		return DP_LT_DONE;
	if (reads >= EQ_READS_MAX)
		return DP_LT_FAIL_EQ;
	adjust_eq();
	return DP_LT_SET_DRIVE;
}
