/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Lane receivers of the DP input in a link training (DP build only; seq/dprx_lanes.tsv): the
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

/**
 * dp_lane_again() - the lanes of a trained link adapted once more, on its stream
 *
 * For the link setting of the last training, about 30 ms after its end; the clock bands stay. The
 * alignment is found anew. About 0.6 ms of busy wait. Without it a link at HBR is lost about 60 ms
 * after its training.
 */
void dp_lane_again(void);

#if SILMA_DEBUG
/**
 * dp_lane_errors() - symbol errors of logical lane 0 since the last call (DEBUG builds)
 *
 * The counter runs on a link in use, as the factory firmware has it.
 *
 * Return: 8b/10b code and disparity errors, 15 bits.
 */
uint16_t dp_lane_errors(void) BANKED;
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
 * dp_lane_alive() - one look at the lanes of a trained link: they carry the source's symbols
 *
 * The flags of the lanes only say what was since they were cleared, so they are cleared here: the
 * alignment must come back at the next control symbol, and no lane may meet an invalid symbol in
 * the next 10 us. The first time the alignment is missing after a training the deskew is switched
 * to its wider range, for the next look. 30 us on a good link, 0.1 ms at most.
 *
 * Return: true when the look was good. One bad look may be a short burst of errors.
 */
bool dp_lane_alive(void);

#endif /* SILMA_IP_DP_LANE_H */
