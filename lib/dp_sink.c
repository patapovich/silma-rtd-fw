// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DisplayPort receiver link training answer: the status bytes a DP 1.2 sink reports to the
 * training source (VESA DisplayPort 1.2 section 3.5.1.3; spec/seq/dprx_train.tsv,
 * spec/dp/README.md "Link-training matrix"). Written for Silma from the standard; no other
 * receiver driver's code (docs/DECISIONS.md, row "M4: rtk_dprx not ported, own link-training
 * FSM").
 *
 * Adjust requests (the levels as the factory firmware asks them): a lane
 * without clock recovery asks for swing level 2, or for level 3 once it has 2 or more; a lane that
 * has its clock but fails the pattern 2 / 3 check asks for one pre-emphasis level more; every other
 * lane asks for the drive it has. A request never sums swing + pre-emphasis above level 3
 * (no drive level pair above that sum): the pre-emphasis is lowered to fit. The source
 * decides when to give up and lower the rate or the lane count.
 *
 * A lane lost after the training asks for level 2 whatever drive it had: nobody trains then, and
 * the first reads of the source's next training may still find these bytes, before the main loop
 * takes its writes. Level 2 is what a lane without a clock asks for first anyway; a level 3 left
 * there made the source give up after its second read (spec/dp/README.md
 * "Link-training matrix").
 *
 * Link status updated and sink status (0x204 bit 7, 0x205 bit 0; as the factory firmware
 * sets them): every answer of a training (pattern 1, 2 / 3 and after it) has 0x204 bit 7
 * set; it is not cleared on the source's read (the factory's stays set too). 0x205 bit 0
 * (receive port 0 in synchronization) is 1 from the end of a good training (pattern 0 with every
 * active lane done and aligned) while the link holds, and 0 at any other time.
 *
 * This is a DP 1.2 receiver, so 0x102 is read as pattern bits 1:0 (DP 1.3 pattern 4 is not
 * declared and never asked for).
 */
#include "lib/dp_sink.h"
#include "lib/dpcd.h"

/* the odd lane of a status / adjust byte (0x202 lanes 0-1, 0x203 lanes 2-3; 0x206 / 0x207) */
#define LANE_ODD 1u
/* the first swing level asked for */
#define SWING_FIRST 2u

static struct {
	uint8_t max_rate;                   /* the declared rate code (DPCD 0x001) */
	uint8_t max_lanes;                  /* the declared lane count (DPCD 0x002) */
	uint8_t lanes;                      /* the accepted lane count, 0 = refused or none */
	uint8_t rate;                       /* the accepted rate code, 0 = refused or none */
	uint8_t phase;                      /* DP_SINK_* */
	bool trained;                       /* DP_SINK_END and every active lane done */
	uint8_t drive[DPCD_LANES_MAX];      /* DPCD 0x103-0x106 as the source wrote them */
	uint8_t status[DPCD_LT_STATUS_LEN]; /* DPCD 0x202-0x207 of the last dp_sink_update() */
} sk;

static void clear_status(void)
{
	uint8_t i;

	for (i = 0u; i < DPCD_LT_STATUS_LEN; i++)
		sk.status[i] = 0u;
}

void dp_sink_begin(uint8_t max_rate, uint8_t max_lanes) BANKED
{
	uint8_t i;

	sk.max_rate = max_rate;
	sk.max_lanes = max_lanes;
	sk.lanes = 0u;
	sk.phase = DP_SINK_IDLE;
	sk.trained = false;
	for (i = 0u; i < DPCD_LANES_MAX; i++)
		sk.drive[i] = 0u;
	clear_status();
}

/* a rate code of DP 1.2 that the receiver declared (codes rise with the rate) */
static bool rate_ok(uint8_t link_bw)
{
	if (link_bw > sk.max_rate)
		return false;
	return link_bw == DPCD_LINK_BW_1_62 || link_bw == DPCD_LINK_BW_2_7 ||
	       link_bw == DPCD_LINK_BW_5_4;
}

/* 1, 2 or 4 lanes, no more than declared */
static bool lanes_ok(uint8_t lanes)
{
	if (lanes == 0u || lanes > sk.max_lanes)
		return false;
	return lanes == 1u || lanes == 2u || lanes == DPCD_LANES_MAX;
}

/*
 * A new link setting restarts the answer: the status bytes go to 0 until the next pattern. A
 * setting the receiver did not offer leaves every lane silent, so the source's clock recovery
 * fails and it lowers the rate or the lane count itself (DP 1.2 section 3.5.1.2.1).
 */
bool dp_sink_link(uint8_t link_bw, uint8_t lane_count) BANKED
{
	uint8_t lanes = (uint8_t)(lane_count & DPCD_LANE_COUNT_M);

	sk.phase = DP_SINK_IDLE;
	sk.trained = false;
	clear_status();
	if (!rate_ok(link_bw) || !lanes_ok(lanes)) {
		sk.lanes = 0u;
		sk.rate = 0u;
		return false;
	}
	sk.lanes = lanes;
	sk.rate = link_bw;
	return true;
}

uint8_t dp_sink_lanes(void) BANKED
{
	return sk.lanes;
}

uint8_t dp_sink_rate(void) BANKED
{
	return sk.rate;
}

/*
 * Pattern 1 starts clock recovery with clean status bytes; pattern 2 or 3 starts equalisation
 * (the clock recovery bits stay as the lanes report them); pattern 0 after a training ends it.
 * Pattern 0 with no training running and any write while the setting is refused stay idle.
 */
uint8_t dp_sink_pattern(uint8_t pattern_set) BANKED
{
	uint8_t tp = (uint8_t)(pattern_set & DPCD_TP_M);

	if (sk.lanes == 0u) {
		sk.phase = DP_SINK_IDLE;
		return sk.phase;
	}
	if (tp == DPCD_TP_1) {
		sk.phase = DP_SINK_CR;
		sk.trained = false;
		clear_status();
	} else if (tp == DPCD_TP_2 || tp == DPCD_TP_3) {
		sk.phase = DP_SINK_EQ;
		sk.trained = false;
	} else if (sk.phase == DP_SINK_CR || sk.phase == DP_SINK_EQ) {
		/* trained when the last answer showed every lane done and aligned */
		sk.phase = DP_SINK_END;
		sk.trained = (sk.status[DPCD_LT_ALIGN_IDX] & DPCD_LANES_ALIGNED) != 0u;
	}
	return sk.phase;
}

void dp_sink_drive(const uint8_t XDATA *lane_set) BANKED
{
	uint8_t i;

	for (i = 0u; i < DPCD_LANES_MAX; i++)
		sk.drive[i] = lane_set[i];
}

/* the adjust request nibble of a lane: its drive, more swing or one pre-emphasis level up */
static uint8_t lane_request(uint8_t lane, bool more_swing, bool more_pre)
{
	uint8_t swing = (uint8_t)(sk.drive[lane] & DPCD_SWING_M);
	uint8_t pre =
		(uint8_t)((uint8_t)(sk.drive[lane] >> DPCD_LANE_SET_PRE_SHIFT) & DPCD_SWING_M);

	if (more_swing)
		swing = (swing < SWING_FIRST) ? SWING_FIRST : DPCD_LEVEL_MAX;
	else if (more_pre && (uint8_t)(swing + pre) < DPCD_LEVEL_MAX)
		pre++;
	if ((uint8_t)(swing + pre) > DPCD_LEVEL_MAX)
		pre = (uint8_t)(DPCD_LEVEL_MAX - swing);
	return (uint8_t)(swing | (uint8_t)(pre << DPCD_ADJ_PRE_SHIFT));
}

/* put a lane's nibble into its byte of a two-lane block starting at status index @base */
static void put_nibble(uint8_t base, uint8_t lane, uint8_t nib)
{
	uint8_t idx = (uint8_t)(base + (uint8_t)(lane >> DPCD_ADJ_BYTE_SHIFT));

	if ((lane & LANE_ODD) != 0u)
		nib = (uint8_t)(nib << DPCD_ADJ_HI_NIBBLE_SHIFT);
	sk.status[idx] |= nib;
}

/*
 * In pattern 1 a lane counts with its clock and the pattern seen on it, or with its clock alone
 * once this phase reported its clock recovery: the source may send pattern 2 / 3 before the
 * receiver takes that write, and the pattern 1 check of a locked lane then fails (emu2 m4-17:
 * the source read "clock recovery lost" at its first equalisation read).
 */
uint8_t dp_sink_cr(uint8_t clk, uint8_t tp1) BANKED
{
	uint8_t lane;
	uint8_t bit = 1u;
	uint8_t nib;

	if (sk.phase != DP_SINK_CR)
		return clk;
	for (lane = 0u; lane < sk.lanes; lane++) {
		nib = sk.status[DPCD_LT_LANE01_IDX + (uint8_t)(lane >> DPCD_ADJ_BYTE_SHIFT)];
		if ((lane & LANE_ODD) != 0u)
			nib = (uint8_t)(nib >> DPCD_ADJ_HI_NIBBLE_SHIFT);
		if ((nib & DPCD_LANE_CR_DONE) != 0u)
			tp1 |= bit;
		bit = (uint8_t)(bit << 1u);
	}
	return (uint8_t)(clk & tp1);
}

/*
 * After the training (DP_SINK_END) there is no pattern to check: @sym stands for the
 * equalisation bit, so a lane that loses its lock clears its bits, dp_sink_trained() turns
 * false and 0x205 says "out of synchronization" again.
 */
const uint8_t XDATA *dp_sink_update(uint8_t cr, uint8_t eq, uint8_t sym, bool aligned) BANKED
{
	uint8_t lane;
	uint8_t bit;
	uint8_t nib;
	bool all = true;

	clear_status();
	if (sk.phase == DP_SINK_IDLE)
		return sk.status;
	if (sk.phase == DP_SINK_END)
		eq = sym;
	for (lane = 0u; lane < sk.lanes; lane++) {
		bit = (uint8_t)(1u << lane);
		nib = 0u;
		if ((cr & bit) != 0u) {
			nib = DPCD_LANE_CR_DONE;
			if (sk.phase != DP_SINK_CR) {
				if ((eq & bit) != 0u)
					nib |= DPCD_LANE_EQ_DONE;
				if ((sym & bit) != 0u)
					nib |= DPCD_LANE_SYM_LOCKED;
			}
		}
		if (nib != DPCD_LANE_ALL_DONE)
			all = false;
		put_nibble(DPCD_LT_LANE01_IDX, lane, nib);
		if (sk.phase == DP_SINK_END && nib == 0u)
			nib = SWING_FIRST;
		else
			nib = lane_request(lane, (cr & bit) == 0u,
					   sk.phase == DP_SINK_EQ &&
						   (nib & DPCD_LANE_EQ_DONE) == 0u);
		put_nibble(DPCD_ADJ_REQ_OFS, lane, nib);
	}
	sk.status[DPCD_LT_ALIGN_IDX] = DPCD_LINK_STATUS_UPDATED;
	if (sk.phase != DP_SINK_CR && all && aligned)
		sk.status[DPCD_LT_ALIGN_IDX] |= DPCD_LANES_ALIGNED;
	if (sk.phase == DP_SINK_END) {
		sk.trained = (sk.status[DPCD_LT_ALIGN_IDX] & DPCD_LANES_ALIGNED) != 0u;
		if (sk.trained)
			sk.status[DPCD_LT_SINK_IDX] = DPCD_SINK_IN_SYNC;
	}
	return sk.status;
}

uint8_t dp_sink_phase(void) BANKED
{
	return sk.phase;
}

bool dp_sink_trained(void) BANKED
{
	return sk.trained;
}
