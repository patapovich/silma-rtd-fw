// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Read-back of the equaliser adaptation of the RL6432's receiver PHY (ip/hdmi_rx/phy_feed.h), spec:
 * seq/rx_phy_rl6432.tsv and seq/rx_phy_port3.tsv, the limits recorded and fed back. In a code bank,
 * one body for both ports: the registers have the same fields on the pages 7A and 7C.
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/phy_feed.h"
#include "ip/hdmi_rx/port3.h"

/* a recorded limit of tap 1 from here on moves the start values of a lane */
#define FEED_FROM 0x10u
#define FEED_TAP2 0x06u
#define FEED_LOAD 0x06u /* loads the taps 1 and 2, one bit a loop */

#define TAP1_M RXPHY_DFE_L0_INIT3_TAP1_INIT_MASK /* the same place in every lane */

/* a register of the port the receiver is on */
#define FEED_RD(r) (RX_PORT3 ? reg_rd(RXPHY_PORT3_##r##_REG) : reg_rd(RXPHY_##r##_REG))
#define FEED_WR(r, v)                                     \
	do {                                              \
		if (RX_PORT3)                             \
			reg_wr(RXPHY_PORT3_##r##_REG, v); \
		else                                      \
			reg_wr(RXPHY_##r##_REG, v);       \
	} while (0)
/* start values of one lane, loaded */
#define FEED_LANE(l, tap1)                           \
	do {                                         \
		FEED_WR(DFE_##l##_INIT4, FEED_TAP2); \
		FEED_WR(DFE_##l##_INIT3, tap1);      \
		FEED_WR(DFE_##l##_LOAD, FEED_LOAD);  \
		FEED_WR(DFE_##l##_LOAD, 0u);         \
	} while (0)

void hdmirx_phy_record(bool on) BANKED
{
	/* lane and limit are chosen anew before every read */
	FEED_WR(DFE_READ_LANE, on ? RXPHY_DFE_READ_LANE_RECORD_MASK : 0u);
}

/* a recorded limit of a lane, RXPHY_DFE_READ_LANE_LIMIT_SEL_* */
static uint8_t feed_limit(uint8_t lane, uint8_t limit)
{
	FEED_WR(DFE_READ_LANE, (uint8_t)(reg_fval_rt(RXPHY_DFE_READ_LANE_LANE, lane) | limit));
	return FEED_RD(DFE_READ_LIMIT);
}

/*
 * tap 1 starts at the sum of its two limits on both ports and at every clock; the factory
 * firmware leaves the second one out on port D2 below 340 MHz only
 */
void hdmirx_phy_feed(void) BANKED
{
	uint8_t lane;
	uint8_t tap1;

	for (lane = 0u; lane < HDMIRX_PHY_LANES; lane++) {
		tap1 = feed_limit(lane, RXPHY_DFE_READ_LANE_LIMIT_SEL_TAP1);
		if (tap1 < FEED_FROM)
			continue;
		tap1 += feed_limit(lane, RXPHY_DFE_READ_LANE_LIMIT_SEL_TAP1_ADD);
		tap1 &= TAP1_M;
		if (lane == 0u)
			FEED_LANE(L0, tap1);
		else if (lane == 1u)
			FEED_LANE(L1, tap1);
		else
			FEED_LANE(L2, tap1);
	}
}
