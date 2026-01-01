// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * INT0 of the input look (spec/first.md "INT0"): the clock detector of the receiver tells that the
 * source's clock went away or came, so the main loop looks at once and not up to 64 ms later. The
 * external line that shares INT0 is held low on the first board, so it is
 * switched off here. The decoder raises INT0 too when a source stops, with none of its interrupts
 * enabled (on the RL6492, here): the main loop clears that flag, the
 * handler cannot, it is behind an index. The looks go on without INT0 too: nothing depends on it.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/clkdet_irq.h"
#include "kernel/kshared.h"
#include "loader/first_core.h"
#include "loader/first_input.h"

#define RI_T_INT0 0x4Bu /* record number after those of loader/first_rxmac.c */

/* bytes of the record 4B; counters of one byte stop at 255 */
#define RI_STATE    0u /* RI_* bits */
#define RI_UNSTABLE 1u /* interrupts: the clock left the window or stopped */
#define RI_STABLE   2u /* interrupts: a clock came */
#define RI_OTHER    3u /* interrupts of neither the detector nor the decoder */
#define RI_MISSED   4u /* looks that found a pending source INT0 had not told of */
#define RI_EXT      5u /* MCU_EXT_INT0_CTRL as left */
#define RI_MAC      6u /* times the decoder's own flag was cleared */
#define RI_N        7u

/* bits of RI_STATE */
#define RI_ARMED 0x01u /* at the end of this look INT0 was open */
#define RI_EVER  0x02u /* it told of the detector at least once */
#define RI_OFF   0x04u /* given up: too many without a source */

/* a line that somebody else holds is no use; it would eat the main loop */
#define RI_OTHER_MAX 8u

/* values of ri_due */
#define RI_DUE_DETECTOR 1u
#define RI_DUE_UNKNOWN  2u /* no source of the detector */

static volatile uint8_t XDATA ri_buf[RI_N];
static volatile uint8_t XDATA ri_due; /* RI_DUE_*: look now */
static uint16_t XDATA ri_at;          /* place of the record 4B's bytes in the log */

/**
 * isr_exint0() - INT0 handler of the input look: mask and acknowledge the detector's source, count
 *
 * Context: interrupt (INT0, level). Leaves EX0 = 0; first_rxirq_arm() opens it again.
 */
void isr_exint0(void) __interrupt(VEC_INT0)
{
	uint8_t pending = hdmirx_clkdet_irq_pending();

	ri_due = RI_DUE_UNKNOWN;
	if (pending != 0u) {
		hdmirx_clkdet_irq_mask_ack(pending);
		ri_due = RI_DUE_DETECTOR;
		ri_buf[RI_STATE] |= RI_EVER;
		if ((pending & CLKDET_IRQ_UNSTABLE) != 0u && ri_buf[RI_UNSTABLE] != U8_MAX)
			ri_buf[RI_UNSTABLE]++;
		if ((pending & CLKDET_IRQ_STABLE) != 0u && ri_buf[RI_STABLE] != U8_MAX)
			ri_buf[RI_STABLE]++;
	}
	EX0 = 0;
}

void first_rxirq_start(void)
{
	uint8_t i;

	EX0 = 0;
	reg_wr_byte(MCU_EXT_INT0_CTRL, REG_FIELDS_OFF);
	reg_fwr(SYS_IRQ_CTRL0_GLOBAL_EN, 1u);
	for (i = 0u; i < RI_N; i++)
		ri_buf[i] = 0u;
	ri_buf[RI_EXT] = reg_rd(MCU_EXT_INT0_CTRL_REG);
	ri_due = 0u;
	ri_at = first_input_rec(RI_T_INT0, (const uint8_t XDATA *)ri_buf, RI_N);
}

/* the decoder's own flag: true when it was up; its interrupts stay off */
static bool ri_mac_ack(void)
{
	reg_wr(HDMIRX_PORT_ADDR_REG, HDMIRX_P_IRQ_CTRL_INDEX);
	if ((reg_rd(HDMIRX_P_IRQ_CTRL_PORT_ADDR) & HDMIRX_P_IRQ_CTRL_PENDING_MASK) == 0u)
		return false;
	reg_wr(HDMIRX_P_IRQ_CTRL_PORT_ADDR, HDMIRX_P_IRQ_CTRL_PENDING_MASK);
	return true;
}

static void ri_count(uint8_t at)
{
	if (ri_buf[at] != U8_MAX)
		ri_buf[at]++;
}

bool first_rxirq_due(void)
{
	return ri_due != 0u;
}

void first_rxirq_hold(void)
{
	EX0 = 0;
	if ((ri_buf[RI_STATE] & RI_ARMED) != 0u && ri_due == 0u &&
	    hdmirx_clkdet_irq_pending() != 0u)
		ri_count(RI_MISSED);
	if (ri_mac_ack())
		ri_count(RI_MAC);
	else if (ri_due == RI_DUE_UNKNOWN)
		ri_count(RI_OTHER);
	reg_fwr(HDMIRX_DET_STABLE_IRQ_STABLE_IRQ_EN, 0u);
	reg_fwr(HDMIRX_DET_CTRL_UNSTABLE_IRQ_EN, 0u);
	ri_buf[RI_STATE] &= RI_EVER | RI_OFF;
	ri_due = 0u;
}

void first_rxirq_arm(uint8_t what)
{
	uint8_t i;

	if (ri_buf[RI_OTHER] >= RI_OTHER_MAX)
		ri_buf[RI_STATE] |= RI_OFF;
	if ((ri_buf[RI_STATE] & RI_OFF) == 0u && what != CLKDET_WATCH_NONE) {
		ri_buf[RI_STATE] |= RI_ARMED;
		if (what == CLKDET_WATCH_STABLE) {
			reg_clear(HDMIRX_DET_STABLE_IRQ_STABLE_FLAG);
			reg_fwr(HDMIRX_DET_STABLE_IRQ_STABLE_IRQ_EN, 1u);
		} else {
			/* its flag is left: a clock that went since the look interrupts now */
			reg_fwr(HDMIRX_DET_CTRL_UNSTABLE_IRQ_EN, 1u);
		}
	}
	for (i = 0u; i < RI_N; i++)
		first_core_log[ri_at + i] = ri_buf[i];
	if ((ri_buf[RI_STATE] & RI_ARMED) != 0u)
		EX0 = 1;
}
