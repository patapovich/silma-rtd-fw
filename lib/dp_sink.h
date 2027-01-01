/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * DisplayPort receiver link training answer (the sink side of VESA DisplayPort 1.2 section
 * 3.5.1.3, the training sequence of seq/dprx_train.tsv): Silma's own state machine. The
 * source trains, the receiver answers through its status bytes; this module decides those bytes.
 * Pure: the caller (the DP input driver) hands in what the source wrote to DPCD 0x100-0x106 and
 * what the lane logic reports per lane, and writes the status bytes back to DPCD 0x202-0x207.
 *
 * Lane masks: bit l = logical lane l (0-3), after the board's lane routing. The caller maps the
 * chip's lane bits to this order.
 *
 * Phases: DP_SINK_IDLE (no training yet, or the link setting was refused), DP_SINK_CR (pattern 1,
 * clock recovery), DP_SINK_EQ (pattern 2 or 3, equalisation), DP_SINK_END (pattern 0 after a
 * training: dp_sink_trained() says whether the link came up; the lock is still checked).
 */
#ifndef SILMA_LIB_DP_SINK_H
#define SILMA_LIB_DP_SINK_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* where a training is */
#define DP_SINK_IDLE 0u
#define DP_SINK_CR   1u
#define DP_SINK_EQ   2u
#define DP_SINK_END  3u

/**
 * dp_sink_begin() - start the answer with the receiver's declared capability
 * @max_rate: the DPCD 0x001 rate code the receiver declares
 * @max_lanes: the lane count of DPCD 0x002 bits 4:0 (1, 2 or 4)
 *
 * Context: any (pure).
 */
void dp_sink_begin(uint8_t max_rate, uint8_t max_lanes) BANKED;

/**
 * dp_sink_link() - the source wrote the link setting (DPCD 0x100 / 0x101)
 * @link_bw: DPCD 0x100, the rate code
 * @lane_count: DPCD 0x101 (bits 4:0 the lane count, bit 7 enhanced framing)
 *
 * Context: any (pure).
 *
 * Return: false when the rate or the lane count was not offered (no lane answers then).
 */
bool dp_sink_link(uint8_t link_bw, uint8_t lane_count) BANKED;

/**
 * dp_sink_lanes() - the active lane count of the accepted link setting
 *
 * Context: any (pure).
 *
 * Return: 1, 2 or 4; 0 when no setting was accepted.
 */
uint8_t dp_sink_lanes(void) BANKED;

/**
 * dp_sink_rate() - the rate code of the accepted link setting
 *
 * Context: any (pure).
 *
 * Return: the DPCD 0x100 rate code; 0 when no setting was accepted.
 */
uint8_t dp_sink_rate(void) BANKED;

/**
 * dp_sink_pattern() - the source wrote DPCD 0x102 (training pattern set)
 * @pattern_set: the byte written
 *
 * Context: any (pure).
 *
 * Return: the new phase, DP_SINK_*.
 */
uint8_t dp_sink_pattern(uint8_t pattern_set) BANKED;

/**
 * dp_sink_drive() - the source wrote its drive levels (DPCD 0x103-0x106)
 * @lane_set: DPCD_LANES_MAX bytes, lane 0 first
 *
 * Context: any (pure).
 */
void dp_sink_drive(const uint8_t XDATA *lane_set) BANKED;

/**
 * dp_sink_cr() - the lanes that count as clock recovered now
 * @clk: lanes with their clock locked
 * @tp1: lanes on which pattern 1 is seen
 *
 * In pattern 1 a lane needs @tp1 as well, unless the last dp_sink_update() of this phase
 * already reported its clock recovery (the source may have moved on to pattern 2 / 3 before the
 * caller took that write); in the other phases @clk alone counts. A drive change keeps it; a new
 * link setting or a new pattern 1 clears it.
 *
 * Context: any (pure).
 *
 * Return: the lane mask to hand to dp_sink_update() as @cr.
 */
uint8_t dp_sink_cr(uint8_t clk, uint8_t tp1) BANKED;

/**
 * dp_sink_update() - the status bytes for what the lane logic reports now
 * @cr: lanes with their clock recovered (dp_sink_cr())
 * @eq: lanes that pass the pattern 2 / 3 check
 * @sym: lanes with symbol lock
 * @aligned: the lanes are deskewed
 *
 * Context: any (pure).
 *
 * Return: DPCD_LT_STATUS_LEN bytes for DPCD 0x202-0x207, valid until the next call; all 0 in
 * DP_SINK_IDLE, else 0x204 bit 7 set, and 0x205 bit 0 set while dp_sink_trained().
 */
const uint8_t XDATA *dp_sink_update(uint8_t cr, uint8_t eq, uint8_t sym, bool aligned) BANKED;

/**
 * dp_sink_phase() - the current phase
 *
 * Context: any (pure).
 *
 * Return: DP_SINK_IDLE, DP_SINK_CR, DP_SINK_EQ or DP_SINK_END.
 */
uint8_t dp_sink_phase(void) BANKED;

/**
 * dp_sink_trained() - the link is up
 *
 * Context: any (pure).
 *
 * Return: true in DP_SINK_END while every active lane is done and the lanes are aligned.
 */
bool dp_sink_trained(void) BANKED;

#endif /* SILMA_LIB_DP_SINK_H */
