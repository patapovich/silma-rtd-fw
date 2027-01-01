// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The input look (spec/first.md "The input look"): the receiver of the HDMI connector far enough
 * for a clock count and a lock of its PHY (loader/first_rxphy.c). A source looks for the
 * terminations before it sends anything; with them on the detector counts the TMDS clock against
 * the M2PLL; behind the lock loader/first_rxmac.c measures the picture. The main loop looks at all
 * of it; INT0 (loader/first_rxirq.c) only makes a look come at once. No key. Its pins: the supply
 * of power group A, without which the analog part stays dead, the panel held off, and the hot plug
 * let go some times (loader/first_rxdrop.c).
 */
#include "board_pins.h"
#include "chip_fields.h"
#include "hal/clk.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/clkdet.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "loader/first_block.h"
#include "loader/first_core.h"
#include "loader/first_input.h"

/* record numbers after those of loader/first_colour.c */
#define IN_T_FOUND  0x45u /* power groups and reference clock, a = 0: found, 1: set up */
#define IN_T_PORT   0x46u /* the receiver's registers, a = 0: found, 1: set up */
#define IN_T_CLOCK  0x47u /* the clock: this record goes on changing in the log */
#define IN_T_LOCK   0x48u /* the lock of the PHY: this record goes on changing too */
#define IN_OK       0u
#define IN_NO_RUN   1u /* detail: not on the RUN clock, nothing written */
#define IN_NO_POWER 2u /* detail of the record 45: the group never took the probe */

#define IN_GROUP_MS 10u /* supply of power group A on, until it can be used */
#define IN_PROBES   30u /* tries of the ready probe; has 21 */
#define IN_FOUND_N  12u /* bytes of the records 45 and 46 */

#define IN_CLOCK_MS 8u /* detector clock on, before the rest */
/*
 * seq/rx_clkdet.tsv steps 7 to 10: the widest window in counts, 24 to 353 MHz. A
 * count outside it is no clock of a source
 */
#define IN_WIN_LO  888u
#define IN_WIN_HI  13096u
#define IN_LOOK_MS 64u /* ticks between two looks, many counts of 74 us apart */
#define IN_REC_N   16u /* bytes of the records 47 and 48 */
/* a clock that runs gives the same count or the next one; a source that starts does not */
#define IN_SETTLED 2u

/* bytes of the record 47, high byte first; the counters stop at 255 */
#define CK_SEEN   0u /* 1: a settled clock now, 2: one at some look */
#define CK_IRQ    1u /* HDMIRX_DET_STABLE_IRQ at this look */
#define CK_CTRL   2u /* HDMIRX_DET_CTRL at this look */
#define CK_STATUS 3u /* HDMIRX_CLK_STATUS at this look */
#define CK_FIRST  4u /* 2: ms from the start to the first clock */
#define CK_NOW    6u /* 2: the count at this look */
#define CK_MIN    8u /* 2: the lowest and the highest count with a clock */
#define CK_MAX    10u
#define CK_GONE   12u /* looks without a clock right after one with it */
#define CK_MOVED  13u /* looks that found the unstable flag set, a clock before and now */
#define CK_LOOKS  14u /* 2: looks, wraps */

/* bits of CK_SEEN */
#define CK_SEEN_NOW  0x01u
#define CK_SEEN_EVER 0x02u

/* bytes of the record 48, high byte first */
#define LK_STATE  0u /* LK_* bits */
#define LK_TRIES  1u /* locks tried */
#define LK_SEEN   2u /* HDMIRX_VIDEO_SEEN, what came since the look before */
#define LK_STATUS 3u /* HDMIRX_STATUS at this look */
#define LK_CLOCK  4u /* 2: count of the clock lane, then red, blue and green */
#define LK_RED    6u
#define LK_BLUE   8u
#define LK_GREEN  10u
#define LK_OFS    12u /* 3: offsets the calibration found for the lanes 0 to 2 */
#define LK_OFS_L2 14u
#define LK_LOST   15u /* looks without a lock right after one with it */

/* bits of LK_STATE */
#define LK_NOW  0x01u /* locked at this look */
#define LK_EVER 0x02u
#define LK_BAND 0x04u /* a clock came that is outside the band */
#define LK_DATA 0x08u /* locked, and the three lanes carried a picture since the look before */

#define LK_SEEN_RGB                                                      \
	(HDMIRX_VIDEO_SEEN_B_SEEN_MASK | HDMIRX_VIDEO_SEEN_G_SEEN_MASK | \
	 HDMIRX_VIDEO_SEEN_R_SEEN_MASK)
#define LK_SEEN_ALL (LK_SEEN_RGB | HDMIRX_VIDEO_SEEN_H_SEEN_MASK | HDMIRX_VIDEO_SEEN_V_SEEN_MASK)

static uint8_t XDATA lk_buf[IN_REC_N];
static uint8_t XDATA in_buf[IN_REC_N];
static uint8_t XDATA in_probe; /* tries of the ready probe before this one held */
static uint16_t XDATA in_from; /* tick at which the terminations came on */
static uint16_t XDATA in_last; /* the count of the look before, 0 = no clock */
static uint16_t XDATA in_look; /* tick of the look before */
static uint16_t XDATA in_at;   /* place of the record 47's bytes in the log, 0 = none */
static uint16_t XDATA lk_at;   /* the same of the record 48 */

static void in_found(uint8_t a)
{
	in_buf[0] = reg_rd(PWR_ISO_CTRL0_REG);
	in_buf[1] = reg_rd(PWR_ISO_CTRL1_REG);
	in_buf[2] = reg_rd(PWR_RXPORT_FIRST_GROUP_REG);
	in_buf[3] = reg_rd(PWR_RXPORT_SECOND_GROUP_REG);
	in_buf[4] = reg_rd(PWR_RXPORT_THIRD_GROUP_REG);
	in_buf[5] = reg_rd(PWR_RXPORT_FOURTH_GROUP_REG);
	in_buf[6] = reg_rd(PWR_HDMIRX_GROUP_REG);
	in_buf[7] = reg_rd(CLK_GDI_REG);
	in_buf[8] = in_probe;
	in_buf[9] = reg_rd(RXPHY_OFS_L0_REG);
	in_buf[10] = reg_rd(RXPHY_OFS_L1_REG);
	in_buf[11] = reg_rd(RXPHY_OFS_L2_REG);
	first_core_rec(IN_T_FOUND, a, in_probe < IN_PROBES ? IN_OK : IN_NO_POWER, in_buf,
		       IN_FOUND_N);
}

void first_input_wait(uint8_t ms)
{
	uint16_t t = k_now16();

	while ((uint16_t)(k_now16() - t) <= ms)
		k_checkin = 1;
}

uint16_t first_input_rec(uint8_t t, const uint8_t XDATA *res, uint8_t n)
{
	first_core_rec(t, 0u, IN_OK, res, n);
	return U16(st_m1a[FI_CORE_LOGN], st_m1a[FI_CORE_LOGN + 1u]) - n;
}

/*
 * supply of power group A, ready probe (spec/chip/rl6432/power.md), and the panel held off: the
 * pins of the group keep nothing written before it
 */
static void in_group_on(void)
{
	gpio_group_a_on();
	first_input_wait(IN_GROUP_MS);
	for (in_probe = 0u; in_probe < IN_PROBES; in_probe++) {
		reg_upd(EDPTX_OUT_TYPE_REG, EDPTX_OUT_TYPE_TYPE_MASK, EDPTX_OUT_TYPE_TYPE_LVDS);
		first_input_wait(1u);
		if ((reg_rd(EDPTX_OUT_TYPE_REG) & EDPTX_OUT_TYPE_TYPE_MASK) ==
		    EDPTX_OUT_TYPE_TYPE_LVDS)
			break;
	}
	reg_upd(EDPTX_OUT_TYPE_REG, EDPTX_OUT_TYPE_TYPE_MASK, EDPTX_OUT_TYPE_TYPE_EDP);
	gpio_panel_bl_off();
	gpio_panel_vcc_off();
}

static void in_port(uint8_t a, uint8_t detail)
{
	in_buf[0] = reg_rd(RXPHY_BIAS_CTRL_REG);
	in_buf[1] = reg_rd(RXPHY_TERM_REG);
	in_buf[2] = reg_rd(RXPHY_TERM_CM_REG);
	in_buf[3] = reg_rd(RXPHY_LANE_EN_REG);
	in_buf[4] = reg_rd(RXPHY_CMU_CTRL_REG);
	in_buf[5] = reg_rd(HDMIRX_INPUT_CTRL_REG);
	in_buf[6] = reg_rd(HDMIRX_CLKMEAS_CTRL_REG);
	in_buf[7] = reg_rd(HDMIRX_CLK_STATUS_REG);
	in_buf[8] = reg_rd(HDMIRX_DET_CLK_CTRL_REG);
	in_buf[9] = reg_rd(HDMIRX_DET_CTRL_REG);
	in_buf[10] = reg_rd(HDMIRX_DET_TOLERANCE_REG);
	in_buf[11] = reg_rd(RXPHY_CDR_MODE_REG);
	in_buf[12] = reg_rd(HDMIRX_DDC_FILTER_REG);
	in_buf[13] = reg_rd(HDMIRX_DET_STABLE_REG);
	in_buf[14] = reg_rd(HDMIRX_DET_STABLE_IRQ_REG);
	in_buf[15] = reg_rd(HDMIRX_DET_RANGE_REG);
	first_core_rec(IN_T_PORT, a, detail, in_buf, IN_REC_N);
}

/* HDMI mode, common mode and termination code as the factory firmware sets them */
static void in_phy_on(void)
{
	reg_fwr_name(RXPHY_BIAS_CTRL_DP_MODE, RXPHY_BIAS_CTRL_DP_MODE_HDMI);
	reg_fwr(RXPHY_CDR_MODE_HDMI, 1u); /* no clock comes through without it */
	reg_fwr_name(RXPHY_BIAS_CTRL_VCOM, RXPHY_BIAS_CTRL_VCOM_HDMI);
	reg_fwr(RXPHY_TERM_CM_LEVEL_MANUAL, 1u);
	reg_fwr_name(RXPHY_TERM_LEVEL, RXPHY_TERM_LEVEL_HDMI);
	reg_fwr_name(RXPHY_TERM_CM_CM_LEVEL, RXPHY_TERM_CM_CM_LEVEL_HDMI);
	reg_fwr(RXPHY_BIAS_CTRL_P_PAIR_EN, 1u);
	reg_fwr(RXPHY_BIAS_CTRL_N_PAIR_EN, 1u);
	reg_fwr(RXPHY_BIAS_CTRL_MHL_MODE, 0u);
	reg_fwr(RXPHY_CMU_CTRL_MHL_AMP_EN, 0u);
	/* the clock lane alone, no clock recovery */
	reg_wr_byte(RXPHY_LANE_EN, RXPHY_LANE_EN_RX_EN_CLOCK_ONLY);
}

/* the detector as in seq/rx_clkdet.tsv, both interrupts off, and the divider of this chip */
static void in_detector_on(void)
{
	reg_fwr(HDMIRX_DET_CTRL_START, 0u);
	reg_fwr(HDMIRX_DET_CTRL_UNSTABLE_IRQ_EN, 0u);
	reg_fwr(HDMIRX_DET_CTRL_UNSTABLE_WDG_EN, 0u);
	reg_fwr(HDMIRX_DET_STABLE_IRQ_STABLE_IRQ_EN, 0u);
	reg_fwr_name(HDMIRX_DET_CTRL_SOURCE, HDMIRX_DET_CTRL_SOURCE_TMDS_CLK);
	reg_wr_byte(HDMIRX_DET_RANGE, HDMIRX_DET_RANGE_REF_COUNT_RX_DEFAULT);
	reg_fwr(HDMIRX_DET_TOLERANCE_CLK_DIV, 1u);
	reg_fwr_name(HDMIRX_DET_TOLERANCE_TOLERANCE, HDMIRX_DET_TOLERANCE_TOLERANCE_RX_DEFAULT);
	reg_wr(HDMIRX_DET_WINDOW_HI_M_REG, HI8(IN_WIN_HI));
	reg_wr(HDMIRX_DET_WINDOW_HI_L_REG, LO8(IN_WIN_HI));
	reg_wr(HDMIRX_DET_WINDOW_LO_M_REG, HI8(IN_WIN_LO));
	reg_wr(HDMIRX_DET_WINDOW_LO_L_REG, LO8(IN_WIN_LO));
	reg_wr_byte(HDMIRX_DET_STABLE, HDMIRX_DET_STABLE_TIME_RX_4MS7);
	reg_clear(HDMIRX_DET_CTRL_UNSTABLE_FLAG);
	reg_clear(HDMIRX_DET_STABLE_IRQ_STABLE_FLAG);
	reg_fwr(HDMIRX_DET_CTRL_START, 1u);
}

void first_input_start(void)
{
	uint8_t i;

	if (st_blk[ST_CLOCK] != CLK_PROFILE_RUN) {
		in_port(0u, IN_NO_RUN);
		return;
	}
	in_probe = 0u;
	in_last = 0u;
	in_found(0u);
	in_port(0u, IN_OK);
	in_group_on();
	reg_upd(CLK_GDI_REG, CLK_GDI_SEL_MASK | CLK_GDI_DIV_MASK,
		CLK_GDI_SEL_M2PLL | CLK_GDI_DIV_DIV_13);
	reg_fwr(RXPHY_BIAS_CTRL_CK_BIAS_BOOST, 1u);
	reg_fwr(RXPHY_BIAS_CTRL_POWER_SAVE, 1u);
	reg_fwr(HDMIRX_DET_CLK_CTRL_REF_SEL, 1u);
	reg_fwr(HDMIRX_DET_CLK_CTRL_CLK_EN, 1u);
	first_input_wait(IN_CLOCK_MS);
	in_phy_on();
	reg_fwr(HDMIRX_CLKMEAS_CTRL_POWER_DOWN, 0u);
	reg_fwr(HDMIRX_DDC_FILTER_HDE, 1u); /* the next register keeps nothing without it */
	reg_fwr_name(HDMIRX_INPUT_CTRL_LANES, HDMIRX_INPUT_CTRL_LANES_ALL_ON);
	in_detector_on();
	reg_fwr_name(RXPHY_TERM_EN, RXPHY_TERM_EN_ALL_ON);
	in_from = k_now16();
	in_look = in_from;
	in_found(1u);
	in_port(1u, IN_OK);
	for (i = 0u; i < IN_REC_N; i++) {
		in_buf[i] = 0u;
		lk_buf[i] = 0u;
	}
	in_at = first_input_rec(IN_T_CLOCK, in_buf, IN_REC_N);
	lk_at = first_input_rec(IN_T_LOCK, lk_buf, IN_REC_N);
	first_rxmac_start();
	first_rxirq_start();
	first_rxdrop_start();
	first_rxcap_start();
	first_display_start();
	first_show_start();
}

static void in_put(uint8_t at, uint16_t v)
{
	in_buf[at] = HI8(v);
	in_buf[at + 1u] = LO8(v);
}

static void in_count(uint8_t at)
{
	if (in_buf[at] != U8_MAX)
		in_buf[at]++;
}

/* the clock of this look; @was: there was one at the look before */
static void in_clock(uint16_t now, uint16_t n, bool was)
{
	if ((in_buf[CK_SEEN] & CK_SEEN_EVER) == 0u) {
		in_put(CK_FIRST, now - in_from);
		in_put(CK_MIN, n);
		in_put(CK_MAX, n);
	}
	in_buf[CK_SEEN] = CK_SEEN_NOW | CK_SEEN_EVER;
	if (n < U16(in_buf[CK_MIN], in_buf[CK_MIN + 1u]))
		in_put(CK_MIN, n);
	if (n > U16(in_buf[CK_MAX], in_buf[CK_MAX + 1u]))
		in_put(CK_MAX, n);
	if (was && (in_buf[CK_CTRL] & HDMIRX_DET_CTRL_UNSTABLE_FLAG_MASK) != 0u)
		in_count(CK_MOVED);
}

/* the count of a lane into the record 48; true when it is the clock of the clock lane */
static bool lk_lane(uint8_t at, uint8_t lane, uint16_t clock)
{
	uint16_t n = first_rxphy_count(lane);

	lk_buf[at] = HI8(n);
	lk_buf[at + 1u] = LO8(n);
	return first_rxphy_same(clock, n);
}

/* is the PHY locked? The record 48, with the clock of all lanes counted again */
static bool lk_look(void)
{
	uint16_t clock = first_rxphy_count(FIRST_LANE_CLOCK);
	bool ok = lk_lane(LK_CLOCK, FIRST_LANE_CLOCK, clock);

	ok = lk_lane(LK_RED, FIRST_LANE_RED, clock) && ok;
	ok = lk_lane(LK_BLUE, FIRST_LANE_BLUE, clock) && ok;
	ok = lk_lane(LK_GREEN, FIRST_LANE_GREEN, clock) && ok;
	lk_buf[LK_SEEN] = reg_rd(HDMIRX_VIDEO_SEEN_REG);
	/* the bits below the flags are the decoder's CRC, which may be under way */
	reg_wr(HDMIRX_VIDEO_SEEN_REG, lk_buf[LK_SEEN] | LK_SEEN_ALL);
	lk_buf[LK_SEEN] &= LK_SEEN_ALL;
	lk_buf[LK_STATUS] = reg_rd(HDMIRX_STATUS_REG);
	lk_buf[LK_OFS] = reg_rd(RXPHY_OFS_L0_REG);
	lk_buf[LK_OFS + 1u] = reg_rd(RXPHY_OFS_L1_REG);
	lk_buf[LK_OFS_L2] = reg_rd(RXPHY_OFS_L2_REG);
	lk_buf[LK_STATE] &= LK_EVER | LK_BAND;
	if (!ok)
		return false;
	lk_buf[LK_STATE] |= LK_NOW | LK_EVER;
	if ((lk_buf[LK_SEEN] & LK_SEEN_RGB) == LK_SEEN_RGB)
		lk_buf[LK_STATE] |= LK_DATA;
	return true;
}

/* lock the PHY when the clock is stable and it is not locked; @n: the clock now, 0 = none */
static void lk_pass(uint16_t n, bool was)
{
	uint8_t i;
	bool held = (lk_buf[LK_STATE] & LK_NOW) != 0u;

	if (n == 0u || n > FIRST_RXPHY_TOP) {
		lk_buf[LK_STATE] &= LK_EVER | LK_BAND;
		if (n != 0u)
			lk_buf[LK_STATE] |= LK_BAND;
	} else if (!was) {
		return; /* one more look with the clock, then the lock */
	} else if (!held || first_rxmac_relock() || !lk_look()) {
		first_rxphy_lock(n);
		/* its pulse of the lane inputs stopped the detector's clock for a moment */
		reg_clear(HDMIRX_DET_CTRL_UNSTABLE_FLAG);
		if (lk_buf[LK_TRIES] != U8_MAX)
			lk_buf[LK_TRIES]++;
		(void)lk_look();
	}
	if (held && (lk_buf[LK_STATE] & LK_NOW) == 0u && lk_buf[LK_LOST] != U8_MAX)
		lk_buf[LK_LOST]++;
	for (i = 0u; i < IN_REC_N; i++)
		first_core_log[lk_at + i] = lk_buf[i];
}

/* what the last look saw, FIRST_SEEN_* bits */
static uint8_t in_seen(void)
{
	uint8_t seen = 0u;

	if ((in_buf[CK_SEEN] & CK_SEEN_NOW) != 0u)
		seen |= FIRST_SEEN_CLOCK;
	if ((lk_buf[LK_STATE] & LK_NOW) != 0u)
		seen |= FIRST_SEEN_LOCK;
	if (first_rxmac_picture())
		seen |= FIRST_SEEN_PICTURE;
	return seen;
}

/* one look at the clock, the lock and the picture; INT0 is closed */
static void in_look_all(uint16_t now)
{
	uint8_t i;
	uint8_t tries;
	uint16_t n;
	bool was = (in_buf[CK_SEEN] & CK_SEEN_NOW) != 0u;
	bool settled;

	in_buf[CK_IRQ] = reg_rd(HDMIRX_DET_STABLE_IRQ_REG);
	in_buf[CK_CTRL] = reg_rd(HDMIRX_DET_CTRL_REG);
	in_buf[CK_STATUS] = reg_rd(HDMIRX_CLK_STATUS_REG);
	/* before the count: what happens after it is seen by the next look, or by INT0 at once */
	reg_clear(HDMIRX_DET_CTRL_UNSTABLE_FLAG);
	reg_fwr(HDMIRX_DET_STABLE_LATCH, 1u);
	n = U16(reg_rd(HDMIRX_DET_COUNT_M_REG), reg_rd(HDMIRX_DET_COUNT_L_REG));
	in_put(CK_NOW, n);
	in_put(CK_LOOKS, U16(in_buf[CK_LOOKS], in_buf[CK_LOOKS + 1u]) + 1u);
	if ((in_buf[CK_IRQ] & HDMIRX_DET_STABLE_IRQ_NO_CLOCK_MASK) != 0u || n < IN_WIN_LO ||
	    n > IN_WIN_HI)
		n = 0u;
	settled = n != 0u && (uint16_t)(n + IN_SETTLED - in_last) <= IN_SETTLED + IN_SETTLED;
	in_last = n;
	if (settled) {
		in_clock(now, n, was);
	} else {
		in_buf[CK_SEEN] &= CK_SEEN_EVER;
		if (was)
			in_count(CK_GONE);
		n = 0u;
	}
	for (i = 0u; i < IN_REC_N; i++)
		first_core_log[in_at + i] = in_buf[i];
	tries = lk_buf[LK_TRIES];
	lk_pass(n, was);
	/* a lock made at this look: the MAC and the measure start afresh at the next */
	first_rxmac_pass((lk_buf[LK_STATE] & LK_NOW) != 0u && lk_buf[LK_TRIES] == tries, n);
	first_rxcap_pass(n);
	first_display_pass(n);
	first_show_pass(first_scale_on());
	/* a count that is not settled yet waits for the next look */
	if (settled)
		first_rxirq_arm(CLKDET_WATCH_UNSTABLE);
	else
		first_rxirq_arm(in_last == 0u ? CLKDET_WATCH_STABLE : CLKDET_WATCH_NONE);
}

void first_input_pass(uint16_t now)
{
	if (in_at == 0u)
		return;
	if (first_rxirq_due() || (uint16_t)(now - in_look) >= IN_LOOK_MS) {
		in_look = now;
		first_rxirq_hold();
		in_look_all(now);
	}
	first_rxdrop_pass(now, in_seen());
}
