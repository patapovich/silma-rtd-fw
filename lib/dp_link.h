/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * DisplayPort link training decisions (eDP 1.4 / DP 1.4 section 3.5.1.2): the lane-set bytes
 * (swing and pre-emphasis per lane), the clock recovery and channel equalisation pass / fail /
 * repeat rules and the link status check. Pure: the caller reads DPCD 0x202-0x207 over AUX, hands
 * the bytes in and writes the lane-set bytes back (DPCD 0x103-0x106, transmitter drive). Step
 * order, waits, attempts and fault codes stay with the caller (svc/svc_panel_lt.c). State diagram:
 * docs/link_training.md.
 */
#ifndef SILMA_LIB_DP_LINK_H
#define SILMA_LIB_DP_LINK_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* dp_lt_next(): what the caller does next */
#define DP_LT_SET_DRIVE 0u /* write dp_lt_lane_set() to the sink, wait, read the status again */
#define DP_LT_SEND_TPS2 1u /* clock recovery done: channel equalisation with pattern 2 */
#define DP_LT_DONE      2u /* channel equalisation done: training passed */
#define DP_LT_FAIL_CR   3u /* clock recovery failed or lost */
#define DP_LT_FAIL_EQ   4u /* channel equalisation did not finish in its reads */

/*
 * clock recovery: status reads of one attempt, then failed (spec/edp/link_training.md
 * step 4, the DP 1.4 limit of 10 clock-recovery loops)
 */
#define DP_LT_CR_READS_MAX 10u
/*
 * clock recovery: the same swing asked this many times on one lane = failed (
 * spec/edp/link_training.md step 4, E_LT_CR: the DP 1.2 rule of five equal requests)
 */
#define DP_LT_CR_SAME_MAX 5u
/* channel equalisation: status reads of one attempt (spec/edp/link_training.md E_LT_EQ) */
#define DP_LT_EQ_READS_MAX 6u

void dp_lt_begin(void) BANKED;
/* @lt_status: exactly DPCD_LT_STATUS_LEN bytes (0x202-0x207), a fixed DPCD block */
uint8_t dp_lt_next(const uint8_t XDATA *lt_status) BANKED;
const uint8_t XDATA *dp_lt_lane_set(void) BANKED;
bool dp_link_status_ok(const uint8_t XDATA *link_status) BANKED;

#endif /* SILMA_LIB_DP_LINK_H */
