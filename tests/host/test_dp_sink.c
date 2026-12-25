// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/dp_sink: the receiver's training answer against a scripted DisplayPort 1.2
 * source (VESA DP 1.2 section 3.5.1.2: clock recovery with pattern 1 and adjust requests, then
 * equalisation with pattern 2 or 3, rate and lane fallback) and scripted lanes that lock only at a
 * given swing / pre-emphasis level. Cases: the link-training matrix of spec/dp/README.md (RBR, HBR,
 * HBR2 with 1, 2 and 4 lanes, pattern 2 and pattern 3), the adjust loops, a lane that never locks
 * (lane fallback), refused link settings, the exact status byte layout, the request cap of level 3,
 * the link status updated (0x204 bit 7) and sink status (0x205) bytes, and a lock lost after the
 * training.
 */
#include <stdio.h>
#include <string.h>
#include "tests/host/expect.h"
#include "lib/dp_sink.h"
#include "lib/dpcd.h"

#define LEVEL_NEVER     4u    /* a lane that locks at no drive level */
#define CR_LOOPS_MAX    10u   /* DP 1.2 3.5.1.2.1: clock recovery loops of one rate */
#define CR_SAME_MAX     5u    /* DP 1.2 3.5.1.2.1: the same swing asked five times = give up */
#define EQ_LOOPS_MAX    5u    /* DP 1.2 3.5.1.2.2: equalisation loops of one rate */
#define TP_SCRAMBLE_OFF 0x20u /* 0x102 bit 5 */
#define LANE_ENH_FRAME  0x80u /* 0x101 bit 7 */
#define REQ_PRE_SHIFT   2u
#define SET_PRE_SHIFT   3u
#define ODD_SHIFT       4u
/* 0x204 at the end of equalisation: updated + interlane align done */
#define ALIGN_DONE (DPCD_LINK_STATUS_UPDATED | DPCD_LANES_ALIGNED)

/* the scripted lanes: the level each lane needs to lock / to pass the equalisation check */
static uint8_t cr_need[DPCD_LANES_MAX];
static uint8_t eq_need[DPCD_LANES_MAX];
static uint8_t lost_lanes; /* lanes that drop their lock after the training */

/* the scripted source */
static uint8_t drive[DPCD_LANES_MAX];
static unsigned int cr_loops_total;
static unsigned int eq_loops_total;

static uint8_t swing_of(uint8_t set)
{
	return (uint8_t)(set & DPCD_SWING_M);
}

static uint8_t pre_of(uint8_t set)
{
	return (uint8_t)((set >> SET_PRE_SHIFT) & DPCD_SWING_M);
}

/* the lane logic as the receiver driver would report it, for the drive the source sends now */
static void lanes_now(uint8_t lanes, uint8_t *cr, uint8_t *eq)
{
	uint8_t l;

	*cr = 0u;
	*eq = 0u;
	for (l = 0u; l < lanes; l++) {
		if (swing_of(drive[l]) >= cr_need[l])
			*cr |= (uint8_t)(1u << l);
		if (swing_of(drive[l]) >= cr_need[l] && pre_of(drive[l]) >= eq_need[l])
			*eq |= (uint8_t)(1u << l);
	}
}

static uint8_t req_of(const uint8_t *st, uint8_t lane)
{
	uint8_t r = st[DPCD_ADJ_REQ_OFS + (lane >> 1)];

	if (lane & 1u)
		r = (uint8_t)(r >> ODD_SHIFT);
	return (uint8_t)(r & DPCD_ADJ_LANE_M);
}

static uint8_t lane_bits(const uint8_t *st, uint8_t lane)
{
	uint8_t s = st[DPCD_LT_LANE01_IDX + (lane >> 1)];

	if (lane & 1u)
		s = (uint8_t)(s >> ODD_SHIFT);
	return (uint8_t)(s & DPCD_LANE_ALL_DONE);
}

/* take the requests into the drive bytes, with the max-reached bits; true = the source gives up */
static int adopt(const uint8_t *st, uint8_t lanes, uint8_t *same, int cr_phase)
{
	uint8_t l;
	uint8_t req;
	uint8_t sw;
	uint8_t pr;

	for (l = 0u; l < lanes; l++) {
		req = req_of(st, l);
		sw = (uint8_t)(req & DPCD_SWING_M);
		pr = (uint8_t)(req >> REQ_PRE_SHIFT);
		/* the same swing counts only for a lane still without clock recovery */
		if (cr_phase && (lane_bits(st, l) & DPCD_LANE_CR_DONE) == 0u) {
			if (sw == swing_of(drive[l])) {
				if (sw == DPCD_LEVEL_MAX)
					return 1;
				if (++same[l] >= CR_SAME_MAX)
					return 1;
			} else {
				same[l] = 0u;
			}
		}
		drive[l] = (uint8_t)(sw | (uint8_t)(pr << SET_PRE_SHIFT));
		if (sw == DPCD_LEVEL_MAX)
			drive[l] |= DPCD_MAX_SWING_REACHED;
		if (pr == DPCD_LEVEL_MAX)
			drive[l] |= DPCD_MAX_PREEMPH_REACHED;
	}
	return 0;
}

static int all_bits(const uint8_t *st, uint8_t lanes, uint8_t bits)
{
	uint8_t l;

	for (l = 0u; l < lanes; l++)
		if ((lane_bits(st, l) & bits) != bits)
			return 0;
	return 1;
}

/* one training at one rate and lane count; 1 = trained */
static int train_once(uint8_t rate, uint8_t lanes, uint8_t tp)
{
	uint8_t same[DPCD_LANES_MAX] = { 0 };
	const uint8_t *st;
	uint8_t cr;
	uint8_t eq;
	unsigned int n;

	if (!dp_sink_link(rate, (uint8_t)(lanes | LANE_ENH_FRAME)))
		return 0;
	memset(drive, 0, sizeof(drive));
	EXPECT(dp_sink_pattern((uint8_t)(DPCD_TP_1 | TP_SCRAMBLE_OFF)) == DP_SINK_CR,
	       "pattern 1 = CR");
	dp_sink_drive(drive);
	for (n = 0u;; n++) {
		if (n >= CR_LOOPS_MAX)
			return 0;
		cr_loops_total++;
		lanes_now(lanes, &cr, &eq);
		st = dp_sink_update(cr, eq, eq, true);
		EXPECT(st[DPCD_LT_ALIGN_IDX] == DPCD_LINK_STATUS_UPDATED,
		       "pattern 1: updated, no alignment (%02X)", st[DPCD_LT_ALIGN_IDX]);
		EXPECT(st[DPCD_LT_SINK_IDX] == 0u, "pattern 1: not in sync");
		if (all_bits(st, lanes, DPCD_LANE_CR_DONE))
			break;
		if (adopt(st, lanes, same, 1))
			return 0;
		dp_sink_drive(drive);
	}
	EXPECT(dp_sink_pattern((uint8_t)(tp | TP_SCRAMBLE_OFF)) == DP_SINK_EQ, "pattern %u = EQ",
	       tp);
	dp_sink_drive(drive);
	for (n = 0u; n < EQ_LOOPS_MAX; n++) {
		eq_loops_total++;
		lanes_now(lanes, &cr, &eq);
		st = dp_sink_update(cr, eq, eq, true);
		if (!all_bits(st, lanes, DPCD_LANE_CR_DONE))
			return 0;
		if (all_bits(st, lanes, DPCD_LANE_ALL_DONE) &&
		    st[DPCD_LT_ALIGN_IDX] == ALIGN_DONE) {
			/* the factory's order: in sync only once the source ends the pattern */
			EXPECT(st[DPCD_LT_SINK_IDX] == 0u, "EQ done: not in sync yet");
			EXPECT(dp_sink_pattern(DPCD_TP_OFF) == DP_SINK_END, "pattern 0 = END");
			EXPECT(dp_sink_trained(), "trained at pattern 0");
			lanes_now(lanes, &cr, &eq);
			st = dp_sink_update(cr, eq, eq, true);
			EXPECT(!dp_sink_trained() || (st[DPCD_LT_ALIGN_IDX] == ALIGN_DONE &&
						      st[DPCD_LT_SINK_IDX] == DPCD_SINK_IN_SYNC),
			       "END: %02X %02X", st[DPCD_LT_ALIGN_IDX], st[DPCD_LT_SINK_IDX]);
			return dp_sink_trained();
		}
		(void)adopt(st, lanes, same, 0);
		dp_sink_drive(drive);
	}
	return 0;
}

/* the source's fallback: lower rate; below RBR the lane count halves at the top rate */
static int train(uint8_t max_rate, uint8_t max_lanes, uint8_t tp, uint8_t *got_rate,
		 uint8_t *got_lanes)
{
	static const uint8_t rates[] = { DPCD_LINK_BW_5_4, DPCD_LINK_BW_2_7, DPCD_LINK_BW_1_62 };
	uint8_t lanes = max_lanes;
	unsigned int i;

	while (lanes != 0u) {
		for (i = 0u; i < sizeof(rates); i++) {
			if (rates[i] > max_rate)
				continue;
			if (train_once(rates[i], lanes, tp)) {
				*got_rate = rates[i];
				*got_lanes = lanes;
				return 1;
			}
			(void)dp_sink_pattern(DPCD_TP_OFF);
		}
		lanes = (uint8_t)(lanes >> 1);
	}
	return 0;
}

static void lanes_reset(void)
{
	memset(cr_need, 0, sizeof(cr_need));
	memset(eq_need, 0, sizeof(eq_need));
	lost_lanes = 0u;
}

/* the link-training matrix: each rate and lane count trains at once, patterns 2 and 3 */
static void matrix(void)
{
	static const uint8_t rates[] = { DPCD_LINK_BW_1_62, DPCD_LINK_BW_2_7, DPCD_LINK_BW_5_4 };
	static const uint8_t lanes[] = { 1u, 2u, 4u };
	uint8_t r, l, tp, got_rate, got_lanes;
	unsigned int cells = 0u;

	for (tp = DPCD_TP_2; tp <= DPCD_TP_3; tp++) {
		for (r = 0u; r < sizeof(rates); r++) {
			for (l = 0u; l < sizeof(lanes); l++) {
				lanes_reset();
				dp_sink_begin(DPCD_LINK_BW_5_4, DPCD_LANES_MAX);
				got_rate = 0u;
				got_lanes = 0u;
				EXPECT(train(rates[r], lanes[l], tp, &got_rate, &got_lanes),
				       "cell %02X x%u tp%u", rates[r], lanes[l], tp);
				EXPECT(got_rate == rates[r] && got_lanes == lanes[l],
				       "cell %02X x%u tp%u got %02X x%u", rates[r], lanes[l], tp,
				       got_rate, got_lanes);
				EXPECT(dp_sink_lanes() == lanes[l], "active lanes");
				cells++;
			}
		}
	}
	EXPECT(cells == 18u, "18 cells");
}

/* lanes that need swing / pre-emphasis steps: the requests walk them there */
static void adjust_loops(void)
{
	uint8_t got_rate = 0u, got_lanes = 0u;

	lanes_reset();
	cr_need[1] = 2u;
	cr_need[3] = 1u;
	eq_need[0] = 1u;
	eq_need[2] = 1u;
	cr_loops_total = 0u;
	eq_loops_total = 0u;
	dp_sink_begin(DPCD_LINK_BW_5_4, DPCD_LANES_MAX);
	EXPECT(train(DPCD_LINK_BW_5_4, DPCD_LANES_MAX, DPCD_TP_3, &got_rate, &got_lanes),
	       "adjust: trained");
	EXPECT(got_rate == DPCD_LINK_BW_5_4 && got_lanes == DPCD_LANES_MAX,
	       "adjust: no fallback (%02X x%u)", got_rate, got_lanes);
	/* lanes 1 and 3 are asked for level 2 at once */
	EXPECT(cr_loops_total == 2u, "adjust: 2 clock recovery reads (%u)", cr_loops_total);
	EXPECT(eq_loops_total == 2u, "adjust: 2 equalisation reads (%u)", eq_loops_total);
	EXPECT(swing_of(drive[1]) == 2u && pre_of(drive[0]) == 1u, "adjust: drive reached");

	/* the swing levels asked for without a clock: 0 and 1 ask for 2, 2 and 3 ask for 3 */
	lanes_reset();
	cr_need[2] = 3u;
	cr_loops_total = 0u;
	dp_sink_begin(DPCD_LINK_BW_5_4, DPCD_LANES_MAX);
	EXPECT(train(DPCD_LINK_BW_5_4, DPCD_LANES_MAX, DPCD_TP_3, &got_rate, &got_lanes),
	       "swing 3: trained");
	EXPECT(cr_loops_total == 3u && swing_of(drive[2]) == 3u, "swing 3: levels 0, 2, 3 (%u)",
	       cr_loops_total);
}

/* lane 3 never locks: 4 lanes fail at every rate, the source ends at HBR2 with 2 lanes */
static void dead_lane(void)
{
	uint8_t got_rate = 0u, got_lanes = 0u;

	lanes_reset();
	cr_need[3] = LEVEL_NEVER;
	dp_sink_begin(DPCD_LINK_BW_5_4, DPCD_LANES_MAX);
	EXPECT(train(DPCD_LINK_BW_5_4, DPCD_LANES_MAX, DPCD_TP_2, &got_rate, &got_lanes),
	       "dead lane: trained");
	EXPECT(got_rate == DPCD_LINK_BW_5_4 && got_lanes == 2u, "dead lane: HBR2 x2 (%02X x%u)",
	       got_rate, got_lanes);

	/* a pre-emphasis the lane never reaches: equalisation fails, also a fallback */
	lanes_reset();
	eq_need[0] = LEVEL_NEVER;
	dp_sink_begin(DPCD_LINK_BW_5_4, DPCD_LANES_MAX);
	EXPECT(!train(DPCD_LINK_BW_5_4, DPCD_LANES_MAX, DPCD_TP_2, &got_rate, &got_lanes),
	       "lane 0 never EQ: no link");
}

/* settings the receiver did not offer leave every lane silent */
static void refused(void)
{
	const uint8_t *st;

	dp_sink_begin(DPCD_LINK_BW_2_7, 2u);
	EXPECT(!dp_sink_link(DPCD_LINK_BW_5_4, 2u), "rate above the declared one");
	EXPECT(!dp_sink_link(0x1Eu, 2u), "HBR3 code");
	EXPECT(!dp_sink_link(0x08u, 2u), "not a DP 1.2 rate code");
	EXPECT(!dp_sink_link(DPCD_LINK_BW_2_7, DPCD_LANES_MAX), "4 lanes, 2 declared");
	EXPECT(!dp_sink_link(DPCD_LINK_BW_2_7, 3u), "3 lanes");
	EXPECT(!dp_sink_link(DPCD_LINK_BW_2_7, 0u), "0 lanes");
	EXPECT(dp_sink_lanes() == 0u, "no lanes after a refusal");
	EXPECT(dp_sink_pattern((uint8_t)(DPCD_TP_1 | TP_SCRAMBLE_OFF)) == DP_SINK_IDLE,
	       "stays idle after a refusal");
	st = dp_sink_update(0x0Fu, 0x0Fu, 0x0Fu, true);
	EXPECT(st[0] == 0u && st[1] == 0u && st[2] == 0u && st[3] == 0u && st[4] == 0u &&
		       st[5] == 0u,
	       "status and requests 0 after a refusal");
	EXPECT(dp_sink_link(DPCD_LINK_BW_1_62, (uint8_t)(2u | LANE_ENH_FRAME)),
	       "RBR x2 with enhanced framing");
	EXPECT(dp_sink_lanes() == 2u, "2 lanes");

	dp_sink_begin(DPCD_LINK_BW_5_4, DPCD_LANES_MAX);
	EXPECT(dp_sink_pattern(DPCD_TP_OFF) == DP_SINK_IDLE, "pattern 0 before a setting");
}

/* the exact bytes for HBR2 x2 after equalisation, lane 1 one pre-emphasis level short */
static void layout(void)
{
	/* lane 0 swing 1 pre-emphasis 1, lane 1 swing 2 pre-emphasis 1 */
	const uint8_t set[DPCD_LANES_MAX] = { 0x09u, 0x0Au, 0u, 0u };
	const uint8_t lower[DPCD_LANES_MAX] = { 0x09u, 0x02u, 0u, 0u };
	const uint8_t *st;

	dp_sink_begin(DPCD_LINK_BW_5_4, DPCD_LANES_MAX);
	EXPECT(dp_sink_link(DPCD_LINK_BW_5_4, 2u), "HBR2 x2");
	(void)dp_sink_pattern((uint8_t)(DPCD_TP_1 | TP_SCRAMBLE_OFF));
	dp_sink_drive(set);
	st = dp_sink_update(0x01u, 0u, 0u, false);
	/* lane 0 done, lane 1 not: lane 1 asks swing 3, its pre-emphasis 1 trimmed to 0 (sum cap)
	 */
	EXPECT(st[0] == 0x01u && st[1] == 0u && st[2] == 0x80u && st[3] == 0u,
	       "CR status %02X %02X %02X %02X", st[0], st[1], st[2], st[3]);
	EXPECT(st[4] == 0x35u && st[5] == 0u, "CR requests %02X %02X", st[4], st[5]);
	(void)dp_sink_pattern((uint8_t)(DPCD_TP_2 | TP_SCRAMBLE_OFF));
	st = dp_sink_update(0x03u, 0x01u, 0x03u, true);
	EXPECT(st[0] == 0x57u && st[2] == 0x80u && st[3] == 0u, "EQ status %02X align %02X", st[0],
	       st[2]);
	/*
	 * the source kept its drive: lane 0 done asks for it (swing 1, pre 1); lane 1 fails the
	 * pattern check at swing 2 + pre 1 = 3, no level left: it asks for its drive too
	 */
	EXPECT(st[4] == 0x65u, "EQ requests %02X", st[4]);
	dp_sink_drive(lower);
	st = dp_sink_update(0x03u, 0x01u, 0x03u, true);
	/* lane 1 at swing 2 + pre 0 asks one pre-emphasis level more */
	EXPECT(st[4] == 0x65u, "EQ requests after a lower drive %02X", st[4]);
	dp_sink_drive(set);
	st = dp_sink_update(0x03u, 0x03u, 0x03u, true);
	/* the factory's bytes at EQ done: 0x204 = 81, 0x205 still 00 (fac-read) */
	EXPECT(st[0] == 0x77u && st[1] == 0u && st[2] == 0x81u && st[3] == 0u,
	       "done %02X %02X %02X", st[0], st[2], st[3]);
	st = dp_sink_update(0x03u, 0x03u, 0x03u, false);
	EXPECT(st[2] == 0x80u, "not deskewed: no alignment");
	/* pattern 0 after it: in sync (0x205 = 01) while the lanes hold, out of sync without */
	(void)dp_sink_update(0x03u, 0x03u, 0x03u, true);
	(void)dp_sink_pattern(DPCD_TP_OFF);
	st = dp_sink_update(0x03u, 0u, 0x03u, true);
	EXPECT(st[0] == 0x77u && st[2] == 0x81u && st[3] == 0x01u, "END %02X %02X %02X", st[0],
	       st[2], st[3]);
	st = dp_sink_update(0x03u, 0u, 0x03u, false);
	EXPECT(st[2] == 0x80u && st[3] == 0u, "END not deskewed %02X %02X", st[2], st[3]);
	/* a new link setting clears all, the next update of a training sets bit 7 only */
	EXPECT(dp_sink_link(DPCD_LINK_BW_5_4, 2u), "HBR2 x2 again");
	st = dp_sink_update(0x03u, 0x03u, 0x03u, true);
	EXPECT(st[2] == 0u && st[3] == 0u, "idle after a new setting %02X %02X", st[2], st[3]);
	(void)dp_sink_pattern((uint8_t)(DPCD_TP_1 | TP_SCRAMBLE_OFF));
	st = dp_sink_update(0x03u, 0u, 0u, false);
	EXPECT(st[2] == 0x80u && st[3] == 0u, "new pattern 1 %02X %02X", st[2], st[3]);
}

/* a lane that loses its lock after the training clears its bits and the trained flag */
static void lost_lock(void)
{
	/* swing 2 on every lane, two of them with pre-emphasis 1 */
	const uint8_t set[DPCD_LANES_MAX] = { 0x02u, 0x0Au, 0x02u, 0x0Au };
	uint8_t got_rate = 0u, got_lanes = 0u;
	const uint8_t *st;

	lanes_reset();
	dp_sink_begin(DPCD_LINK_BW_5_4, DPCD_LANES_MAX);
	EXPECT(train(DPCD_LINK_BW_5_4, DPCD_LANES_MAX, DPCD_TP_3, &got_rate, &got_lanes),
	       "lost: trained");
	EXPECT(dp_sink_phase() == DP_SINK_END && dp_sink_trained(), "lost: END, trained");
	/* lane 2 lost its symbol lock; after the training there is no pattern check */
	st = dp_sink_update(0x0Fu, 0u, 0x0Bu, true);
	EXPECT(!dp_sink_trained(), "lost: not trained");
	EXPECT(st[1] == 0x71u && st[2] == DPCD_LINK_STATUS_UPDATED && st[3] == 0u,
	       "lost: lane 2 CR only, out of sync (%02X %02X %02X)", st[1], st[2], st[3]);
	st = dp_sink_update(0x0Fu, 0u, 0x0Fu, true);
	EXPECT(dp_sink_trained(), "lock back: trained");
	EXPECT(st[2] == ALIGN_DONE && st[3] == DPCD_SINK_IN_SYNC, "lock back: in sync (%02X %02X)",
	       st[2], st[3]);
	/*
	 * the clocks gone too (the source asleep): the requests wait for its next training, so
	 * they are the first answer of one, not level 3 because the last one ended at level 2
	 */
	dp_sink_drive(set);
	st = dp_sink_update(0u, 0u, 0u, false);
	EXPECT(!dp_sink_trained() && st[0] == 0u && st[1] == 0u, "gone: %02X %02X", st[0], st[1]);
	EXPECT(st[4] == 0x22u && st[5] == 0x22u, "gone: requests %02X %02X", st[4], st[5]);
	/* the same drive in a running pattern 1 still gets level 3 */
	EXPECT(dp_sink_pattern((uint8_t)(DPCD_TP_1 | TP_SCRAMBLE_OFF)) == DP_SINK_CR &&
		       !dp_sink_trained(),
	       "a new training clears the flag");
	st = dp_sink_update(0u, 0u, 0u, false);
	EXPECT(st[4] == 0x33u && st[5] == 0x33u, "CR at level 2: %02X %02X", st[4], st[5]);
}

/*
 * The source sends pattern 3 before the receiver takes that write: the pattern 1 check fails on
 * the locked lanes, and the clock recovery they reported stays while their clock holds (emu2
 * m4-17: the source read "clock recovery lost" at its first equalisation read)
 */
static void tp1_gone(void)
{
	const uint8_t *st;

	lanes_reset();
	dp_sink_begin(DPCD_LINK_BW_5_4, DPCD_LANES_MAX);
	EXPECT(dp_sink_link(DPCD_LINK_BW_5_4, DPCD_LANES_MAX), "tp1: link");
	EXPECT(dp_sink_pattern((uint8_t)(DPCD_TP_1 | TP_SCRAMBLE_OFF)) == DP_SINK_CR, "tp1: CR");
	/* nothing reported yet: the clock alone is not enough in pattern 1 */
	EXPECT(dp_sink_cr(0x0Fu, 0x03u) == 0x03u, "tp1: pattern 1 needed (%02X)",
	       dp_sink_cr(0x0Fu, 0x03u));
	st = dp_sink_update(dp_sink_cr(0x0Fu, 0x03u), 0u, 0u, false);
	EXPECT(st[0] == 0x11u && st[1] == 0u, "tp1: lanes 0-1 done (%02X %02X)", st[0], st[1]);
	/* pattern 3 on the lanes, write not taken: 0-1 keep it, 2-3 still need pattern 1 */
	EXPECT(dp_sink_cr(0x0Fu, 0u) == 0x03u, "tp1: reported lanes kept (%02X)",
	       dp_sink_cr(0x0Fu, 0u));
	st = dp_sink_update(dp_sink_cr(0x0Fu, 0x0Fu), 0u, 0u, false);
	EXPECT(st[0] == 0x11u && st[1] == 0x11u, "tp1: all done (%02X %02X)", st[0], st[1]);
	st = dp_sink_update(dp_sink_cr(0x0Fu, 0u), 0u, 0u, false);
	EXPECT(st[0] == 0x11u && st[1] == 0x11u, "tp1: kept without pattern 1 (%02X %02X)", st[0],
	       st[1]);
	/* a lane whose clock goes loses it, and does not get it back without pattern 1 */
	st = dp_sink_update(dp_sink_cr(0x0Bu, 0u), 0u, 0u, false);
	EXPECT(st[0] == 0x11u && st[1] == 0x10u, "tp1: lane 2 clock gone (%02X)", st[1]);
	EXPECT(dp_sink_cr(0x0Fu, 0u) == 0x0Bu, "tp1: lane 2 needs pattern 1 again (%02X)",
	       dp_sink_cr(0x0Fu, 0u));
	/* the pattern write taken: equalisation counts the clock alone */
	EXPECT(dp_sink_pattern((uint8_t)(DPCD_TP_3 | TP_SCRAMBLE_OFF)) == DP_SINK_EQ, "tp1: EQ");
	EXPECT(dp_sink_cr(0x0Fu, 0u) == 0x0Fu, "tp1: EQ clock alone");
	/* a new pattern 1 starts clean */
	EXPECT(dp_sink_pattern((uint8_t)(DPCD_TP_1 | TP_SCRAMBLE_OFF)) == DP_SINK_CR, "tp1: again");
	EXPECT(dp_sink_cr(0x0Fu, 0u) == 0u, "tp1: a new phase keeps nothing (%02X)",
	       dp_sink_cr(0x0Fu, 0u));
	/* a new link setting in the middle of pattern 1 clears the kept lanes too */
	(void)dp_sink_update(dp_sink_cr(0x0Fu, 0x0Fu), 0u, 0u, false);
	EXPECT(dp_sink_link(DPCD_LINK_BW_2_7, DPCD_LANES_MAX), "tp1: new link");
	EXPECT(dp_sink_pattern((uint8_t)(DPCD_TP_1 | TP_SCRAMBLE_OFF)) == DP_SINK_CR, "tp1: CR 2");
	EXPECT(dp_sink_cr(0x0Fu, 0u) == 0u, "tp1: the link clears them");
	/* after the training (END) and with nothing running (IDLE) the clock alone counts */
	EXPECT(dp_sink_pattern(0u) == DP_SINK_END, "tp1: END");
	EXPECT(dp_sink_cr(0x0Fu, 0u) == 0x0Fu, "tp1: END clock alone");
	dp_sink_begin(DPCD_LINK_BW_5_4, DPCD_LANES_MAX);
	EXPECT(dp_sink_phase() == DP_SINK_IDLE && dp_sink_cr(0x05u, 0u) == 0x05u,
	       "tp1: IDLE clock alone");
}

int main(void)
{
	matrix();
	adjust_loops();
	dead_lane();
	refused();
	layout();
	lost_lock();
	tp1_gone();
	return expect_summary("dp_sink");
}
