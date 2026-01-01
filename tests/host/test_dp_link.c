// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/dp_link: link training against a scripted panel (pass at the first attempt,
 * adjust requests walking swing / pre-emphasis, maximum swing asked again, clock recovery stuck
 * at one level, equalisation failing then the next attempt passing) and a differential run of
 * random status bytes against the pre-move decision code (tests/host/ref/dp_link_ref.c).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tests/host/expect.h"
#include "tests/host/ref/dp_link_ref.h"
#include "lib/dp_link.h"
#include "lib/dpcd.h"

#define REQ_LANE1_SHIFT 4u /* DPCD 0x206 / 0x207: the odd lane's request in bits 7:4 */
#define REQ_PRE_SHIFT   2u /* adjust request: pre-emphasis in bits 3:2 */
#define SET_PRE_SHIFT   3u /* lane set: pre-emphasis in bits 4:3 */
#define RANDOM_RUNS     200000u
#define RANDOM_SEED     12345u /* any fixed seed, the run is repeatable */

/* a scripted panel status: clock recovery / all done flags, the same request on every lane */
static void status(uint8_t *lst, bool cr_ok, bool all_done, uint8_t swing, uint8_t pre)
{
	uint8_t req = (uint8_t)(swing | (uint8_t)(pre << REQ_PRE_SHIFT));

	memset(lst, 0, DPCD_LT_STATUS_LEN);
	if (cr_ok) {
		lst[DPCD_LT_LANE01_IDX] = DPCD_LANE01_CLK_OK;
		lst[DPCD_LT_LANE23_IDX] = DPCD_LANE23_CLK_OK;
	}
	if (all_done) {
		lst[DPCD_LT_LANE01_IDX] = DPCD_LANE01_DONE;
		lst[DPCD_LT_LANE23_IDX] = DPCD_LANE23_DONE;
		lst[DPCD_LT_ALIGN_IDX] = DPCD_LANES_ALIGNED;
	}
	lst[DPCD_ADJ_REQ_OFS] = (uint8_t)(req | (uint8_t)(req << REQ_LANE1_SHIFT));
	lst[DPCD_ADJ_REQ_OFS + 1u] = lst[DPCD_ADJ_REQ_OFS];
}

static uint8_t lane0_swing(void)
{
	return (uint8_t)(dp_lt_lane_set()[0] & DPCD_SWING_M);
}

static void scripted(void)
{
	uint8_t lst[DPCD_LT_STATUS_LEN];
	uint8_t i;
	uint8_t r = DP_LT_SET_DRIVE;

	/* pass at the first attempt */
	dp_lt_begin();
	status(lst, true, false, 0u, 0u);
	EXPECT(dp_lt_next(lst) == DP_LT_SEND_TPS2, "first CR read passes");
	status(lst, true, true, 0u, 0u);
	EXPECT(dp_lt_next(lst) == DP_LT_DONE, "first EQ read passes");

	/* requests walk the swing 1, 2, then clock recovery is done; EQ asks for pre-emphasis 1 */
	dp_lt_begin();
	status(lst, false, false, 1u, 0u);
	EXPECT(dp_lt_next(lst) == DP_LT_SET_DRIVE && lane0_swing() == 1u, "swing 1 taken");
	status(lst, false, false, 2u, 0u);
	EXPECT(dp_lt_next(lst) == DP_LT_SET_DRIVE && lane0_swing() == 2u, "swing 2 taken");
	status(lst, true, false, 2u, 1u);
	EXPECT(dp_lt_next(lst) == DP_LT_SEND_TPS2, "CR done after the walk");
	EXPECT(dp_lt_next(lst) == DP_LT_SET_DRIVE &&
		       dp_lt_lane_set()[0] == (uint8_t)(2u | (1u << SET_PRE_SHIFT)),
	       "EQ takes pre-emphasis 1");

	/* maximum swing reached and asked again: failed */
	dp_lt_begin();
	status(lst, false, false, DPCD_LEVEL_MAX, 0u);
	EXPECT(dp_lt_next(lst) == DP_LT_SET_DRIVE &&
		       (dp_lt_lane_set()[0] & DPCD_MAX_SWING_REACHED) != 0u,
	       "max swing flagged");
	EXPECT(dp_lt_next(lst) == DP_LT_FAIL_CR, "max swing asked again fails CR");

	/* clock recovery stuck at swing 1: the fifth repeat fails */
	dp_lt_begin();
	status(lst, false, false, 1u, 0u);
	for (i = 0u; i < DP_LT_CR_SAME_MAX && r == DP_LT_SET_DRIVE; i++)
		r = dp_lt_next(lst);
	EXPECT(r == DP_LT_SET_DRIVE && dp_lt_next(lst) == DP_LT_FAIL_CR, "same swing fails CR");

	/* equalisation never done: DP_LT_EQ_READS_MAX reads, then the next attempt passes */
	dp_lt_begin();
	status(lst, true, false, 0u, 0u);
	EXPECT(dp_lt_next(lst) == DP_LT_SEND_TPS2, "CR done");
	r = DP_LT_SET_DRIVE;
	for (i = 0u; i < DP_LT_EQ_READS_MAX && r == DP_LT_SET_DRIVE; i++)
		r = dp_lt_next(lst);
	EXPECT(r == DP_LT_FAIL_EQ && i == DP_LT_EQ_READS_MAX, "EQ fails after its reads");
	dp_lt_begin();
	EXPECT(dp_lt_lane_set()[0] == 0u, "new attempt starts at level 0");
	EXPECT(dp_lt_next(lst) == DP_LT_SEND_TPS2, "next attempt CR");
	status(lst, true, true, 0u, 0u);
	EXPECT(dp_lt_next(lst) == DP_LT_DONE, "next attempt passes");
	status(lst, false, false, 0u, 0u);
	EXPECT(!dp_link_status_ok(lst), "untrained status not ok");
}

/* random status bytes, CR / done bits biased to set; lib/dp_link and the pre-move form step alike
 */
static void differential(void)
{
	uint8_t lst[DPCD_LT_STATUS_LEN];
	uint8_t phase_eq = 0u;
	uint8_t a;
	uint8_t b;
	uint32_t n;
	uint32_t bad = 0u;
	uint8_t i;

	srand(RANDOM_SEED);
	dp_lt_begin();
	ref_lt_tps1();
	for (n = 0u; n < RANDOM_RUNS; n++) {
		for (i = 0u; i < DPCD_LT_STATUS_LEN; i++)
			lst[i] = (uint8_t)rand();
		if ((rand() & 1) != 0)
			lst[DPCD_LT_LANE01_IDX] |= DPCD_LANE01_CLK_OK;
		if ((rand() & 1) != 0)
			lst[DPCD_LT_LANE23_IDX] |= DPCD_LANE23_CLK_OK;
		if ((rand() & 3) == 0) {
			lst[DPCD_LT_LANE01_IDX] = DPCD_LANE01_DONE;
			lst[DPCD_LT_LANE23_IDX] = DPCD_LANE23_DONE;
		}
		a = dp_lt_next(lst);
		b = phase_eq ? ref_lt_eq_check(lst) : ref_lt_cr_check(lst);
		if (a != b || memcmp(dp_lt_lane_set(), ref_lset, DPCD_LANES_MAX) != 0)
			bad++;
		if (a == DP_LT_SEND_TPS2) {
			phase_eq = 1u;
			ref_lt_tps2();
		} else if (a != DP_LT_SET_DRIVE) {
			phase_eq = 0u;
			dp_lt_begin();
			ref_lt_tps1();
		}
	}
	EXPECT(bad == 0u, "random steps: %u of %u differ from the pre-move form", (unsigned int)bad,
	       (unsigned int)RANDOM_RUNS);
}

int main(void)
{
	scripted();
	differential();
	return expect_summary("test_dp_link");
}
