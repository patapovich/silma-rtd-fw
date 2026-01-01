/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * What the equaliser adaptation of the RL6432's receiver PHY found, read back, and the start values
 * of the second start of the equaliser from it (phy_rl6432.c, clocks from CHIP_TMDS_FEED_100KHZ
 * on). For both HDMI connectors: the one the receiver is on (ip/hdmi_rx/port3.h). Main context
 * only.
 */
#ifndef SILMA_IP_HDMI_RX_PHY_FEED_H
#define SILMA_IP_HDMI_RX_PHY_FEED_H

#include "lib/records.h" /* bool */
#include "port/compiler.h"

#define HDMIRX_PHY_LANES 3u /* data lanes */

/**
 * hdmirx_phy_record() - limits of the running adaptation recorded
 * @on: recording on, or off and the limits kept for hdmirx_phy_feed()
 */
void hdmirx_phy_record(bool on) BANKED;

/**
 * hdmirx_phy_feed() - recorded limits taken as start values of the taps 1 and 2
 *
 * The loops of the adaptation must be off. A lane with a small limit keeps its start values.
 */
void hdmirx_phy_feed(void) BANKED;

#endif /* SILMA_IP_HDMI_RX_PHY_FEED_H */
