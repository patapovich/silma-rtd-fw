/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Lane receivers of the DP input in a link training (DP build only; spec/seq/dprx_lanes.tsv): the
 * set-up of each training pattern for the link rate, the pattern checks and the lane alignment.
 * Lane masks: bit l = logical lane l. The plain calls come from ip/dp_rx/dp_rx.c in the same code
 * area. Every set-up is a busy wait of 2 to 4 ms with the lanes' own time constants; the caller
 * keeps the AUX replies off meanwhile. Context: main.
 */
#ifndef SILMA_IP_DP_LANE_H
#define SILMA_IP_DP_LANE_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/**
 * dp_lane_cr() - pattern 1: the lanes' clock recovery set up for the link rate and adapted
 * @rate: the rate code (DPCD 0x100)
 * @lanes: the lane count
 */
void dp_lane_cr(uint8_t rate, uint8_t lanes);

/**
 * dp_lane_eq() - pattern 2 or 3: the lanes' equalizers adapted, the clock band corrected
 * @rate: the rate code (DPCD 0x100)
 * @lanes: the lane count
 * @lane_set: DPCD 0x101 as the source wrote it (bit 7: enhanced framing)
 * @pattern_set: DPCD 0x102 as the source wrote it (bit 5: scrambling off)
 *
 * Needs a dp_lane_cr() of the same link setting before it (its clock counts).
 */
void dp_lane_eq(uint8_t rate, uint8_t lanes, uint8_t lane_set, uint8_t pattern_set);

/**
 * dp_lane_end() - the source ended the training: deskew started again, descrambler on
 */
void dp_lane_end(void);

#if SILMA_DEBUG
/**
 * dp_lane_errors() - symbol errors of logical lane 0 since the last call (DEBUG builds)
 *
 * The counter runs on a link in use, as the factory firmware has it.
 *
 * Return: 8b/10b code and disparity errors, 15 bits.
 */
uint16_t dp_lane_errors(void) BANKED;

/**
 * dp_lane_swap_try() - the lanes that fail pattern 2 / 3 with P and N the other way round (DEBUG)
 *
 * On the board both lanes with the P / N swap on had a clock and no pattern 2 / 3 at HBR2
 * (OF-M4-09). An inverted lane looks just so: pattern 1 inverted is the same
 * pattern. A lane that passes with the other polarity keeps it until the next DP Configure; the
 * result stays in RAM (dp_swap). About 1 ms of busy wait. Release builds have no such test.
 *
 * Return: the lane mask of the lanes good now.
 */
uint8_t dp_lane_swap_try(void);
#endif

/**
 * dp_lane_cr_ok() - the lanes that see pattern 1
 *
 * Return: the lane mask.
 */
uint8_t dp_lane_cr_ok(void);

/**
 * dp_lane_eq_ok() - the lanes whose pattern 2 / 3 check passes (about 0.4 ms of busy wait)
 *
 * Return: the lane mask.
 */
uint8_t dp_lane_eq_ok(void);

/**
 * dp_lane_aligned() - the lanes of a trained link are aligned to each other
 *
 * The first time they are not, the deskew is switched to its wider range and given 3 ms.
 *
 * Return: true while they are.
 */
bool dp_lane_aligned(void);

#endif /* SILMA_IP_DP_LANE_H */
