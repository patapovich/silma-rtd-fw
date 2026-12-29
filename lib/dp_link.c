// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DisplayPort link training decisions (spec/edp/link_training.md and the clock recovery and
 * equalisation steps of seq/link_training.tsv). Moved
 * unchanged out of the panel service (beta-2 eDP re-cut); tests/host/test_dp_link.c compares
 * every decision with the moved code against a scripted panel.
 */
#include "lib/dp_link.h"
#include "lib/dpcd.h"

/* the training phase of dp_lt_next() */
#define PHASE_CR 0u /* clock recovery, pattern 1 */
#define PHASE_EQ 1u /* channel equalisation, pattern 2 */

static struct {
	uint8_t lane_set[DPCD_LANES_MAX]; /* DPCD 0x103-0x106: swing 1:0, pre-emphasis 4:3 */
	uint8_t same[DPCD_LANES_MAX];     /* clock recovery: the same swing asked again, per lane */
	uint8_t reads;                    /* status reads in this phase */
	uint8_t phase;                    /* PHASE_CR / PHASE_EQ */
	uint8_t status[DPCD_LT_STATUS_LEN]; /* DPCD 0x202-0x207 of the last dp_lt_next() */
} lt;

/*
 * the adjust request of a lane (0-3) from the status bytes 0x202-0x207: 0x206 holds lanes 0 and 1,
 * 0x207 lanes 2 and 3, a nibble each (swing in bits 1:0, pre-emphasis in 3:2)
 */
static uint8_t req_of(uint8_t lane)
{
	uint8_t req = lt.status[(uint8_t)(DPCD_ADJ_REQ_OFS + (lane >> DPCD_ADJ_BYTE_SHIFT))];

	if ((lane & 1u) != 0u)
		req = (uint8_t)(req >> DPCD_ADJ_HI_NIBBLE_SHIFT);
	return (uint8_t)(req & DPCD_ADJ_LANE_M);
}

/* the lane-set byte for a swing and pre-emphasis level, with the max-reached bits */
static uint8_t lane_byte(uint8_t swing, uint8_t pre)
{
	uint8_t set = (uint8_t)(swing | (uint8_t)(pre << DPCD_LANE_SET_PRE_SHIFT));

	if (swing == DPCD_LEVEL_MAX)
		set |= DPCD_MAX_SWING_REACHED;
	if (pre == DPCD_LEVEL_MAX)
		set |= DPCD_MAX_PREEMPH_REACHED;
	return set;
}

/*
 * clock recovery: take the requests; true = failed (one lane asked for the same swing
 * DP_LT_CR_SAME_MAX times, or for the highest swing again). Swing + pre-emphasis above level 3:
 * the swing is lowered.
 */
static bool adjust_cr(void)
{
	uint8_t lane;
	uint8_t req;
	uint8_t swing;
	uint8_t pre;
	uint8_t cur;

	for (lane = 0u; lane < DPCD_LANES_MAX; lane++) {
		req = req_of(lane);
		swing = (uint8_t)(req & DPCD_SWING_M);
		pre = (uint8_t)(req >> DPCD_ADJ_PRE_SHIFT);
		cur = (uint8_t)(lt.lane_set[lane] & DPCD_SWING_M);
		if (swing == cur) {
			if (cur == DPCD_LEVEL_MAX)
				return true;
			lt.same[lane]++;
			if (lt.same[lane] >= DP_LT_CR_SAME_MAX)
				return true;
		} else {
			lt.same[lane] = 0u;
		}
		if ((uint8_t)(swing + pre) > DPCD_LEVEL_MAX)
			swing = (uint8_t)(DPCD_LEVEL_MAX - pre);
		lt.lane_set[lane] = lane_byte(swing, pre);
	}
	return false;
}

/*
 * channel equalisation: take the requests; swing + pre-emphasis above level 3 lowers the
 * pre-emphasis
 */
static void adjust_eq(void)
{
	uint8_t lane;
	uint8_t req;
	uint8_t swing;
	uint8_t pre;

	for (lane = 0u; lane < DPCD_LANES_MAX; lane++) {
		req = req_of(lane);
		swing = (uint8_t)(req & DPCD_SWING_M);
		pre = (uint8_t)(req >> DPCD_ADJ_PRE_SHIFT);
		if ((uint8_t)(swing + pre) > DPCD_LEVEL_MAX)
			pre = (uint8_t)(DPCD_LEVEL_MAX - swing);
		lt.lane_set[lane] = lane_byte(swing, pre);
	}
}

/* clock recovery done on all four lanes (0x202, 0x203: the clock-ok bit of each lane) */
static bool clock_ok(void)
{
	return (lt.status[DPCD_LT_LANE01_IDX] & DPCD_LANE01_CLK_OK) == DPCD_LANE01_CLK_OK &&
	       (lt.status[DPCD_LT_LANE23_IDX] & DPCD_LANE23_CLK_OK) == DPCD_LANE23_CLK_OK;
}

/**
 * dp_lt_begin() - start a training attempt in clock recovery at the lowest drive (both levels 0)
 *
 * Pattern 1 and the first lane set follow: seq/link_training.tsv steps 30-33.
 *
 * Context: any (pure); the caller sends pattern 1 and dp_lt_lane_set() next.
 */
void dp_lt_begin(void) BANKED
{
	uint8_t lane;

	for (lane = 0u; lane < DPCD_LANES_MAX; lane++) {
		lt.lane_set[lane] = 0u;
		lt.same[lane] = 0u;
	}
	lt.reads = 0u;
	lt.phase = PHASE_CR;
}

/**
 * dp_lt_next() - decide the next training step from the status just read
 * @lt_status: DPCD 0x202-0x207 (DPCD_LT_STATUS_LEN bytes) read after the last lane-set write
 *
 * Clock recovery: every lane clock-ok -> channel equalisation; else the requests are
 * taken, and a repeated or maximum swing or DP_LT_CR_READS_MAX reads fail it. Channel
 * equalisation: clock recovery lost fails it; dp_link_status_ok() passes it; else
 * DP_LT_EQ_READS_MAX reads fail it, or the requests are taken.
 * See seq/link_training.tsv steps 35 (clock recovery) and 41 (equalisation).
 * Context: any (pure).
 *
 * Return: DP_LT_SET_DRIVE, DP_LT_SEND_TPS2, DP_LT_DONE, DP_LT_FAIL_CR or DP_LT_FAIL_EQ.
 */
uint8_t dp_lt_next(const uint8_t XDATA *lt_status) BANKED
{
	uint8_t idx;

	for (idx = 0u; idx < DPCD_LT_STATUS_LEN; idx++)
		lt.status[idx] = lt_status[idx];
	lt.reads++;
	if (lt.phase == PHASE_CR) {
		if (clock_ok()) {
			lt.phase = PHASE_EQ;
			lt.reads = 0u;
			return DP_LT_SEND_TPS2;
		}
		if (adjust_cr() || lt.reads >= DP_LT_CR_READS_MAX)
			return DP_LT_FAIL_CR;
		return DP_LT_SET_DRIVE;
	}
	if (!clock_ok())
		return DP_LT_FAIL_CR; /* clock recovery lost */
	if (dp_link_status_ok(lt.status))
		return DP_LT_DONE;
	if (lt.reads >= DP_LT_EQ_READS_MAX)
		return DP_LT_FAIL_EQ;
	adjust_eq();
	return DP_LT_SET_DRIVE;
}

/**
 * dp_lt_lane_set() - the lane-set bytes of the current drive levels
 *
 * Context: any (pure).
 *
 * Return: DPCD_LANES_MAX bytes for DPCD 0x103-0x106 (lane 0 first), valid until the next
 * dp_lt_begin() / dp_lt_next().
 */
const uint8_t XDATA *dp_lt_lane_set(void) BANKED
{
	return lt.lane_set;
}

/**
 * dp_link_status_ok() - the link is trained: every lane CR, EQ and symbol lock done, lanes aligned
 * @link_status: DPCD 0x202-0x204 (DPCD_LINK_STATUS_LEN bytes)
 *
 * Context: any (pure).
 *
 * Return: true when 0x202 and 0x203 show all three done bits of each lane and 0x204 bit 0 is set.
 */
bool dp_link_status_ok(const uint8_t XDATA *link_status) BANKED
{
	return link_status[DPCD_LT_LANE01_IDX] == DPCD_LANE01_DONE &&
	       link_status[DPCD_LT_LANE23_IDX] == DPCD_LANE23_DONE &&
	       (link_status[DPCD_LT_ALIGN_IDX] & DPCD_LANES_ALIGNED) != 0u;
}
