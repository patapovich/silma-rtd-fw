// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Glue of the RL6432 (chip/chip.h): the power groups, the clocks the receiver needs before its
 * registers can be used, and the scaler interrupts that reach INT0. The groups come up on, neither
 * isolated nor in reset; a sleeping receiver switches them off, in the order of
 * the factory firmware (spec/chip/rl6432/power.md "Order"). The analog part of
 * the PHY hangs on power group A, which the board supplies (ip/pwr/pwr_group_rl6432.c): after a
 * start the receiver service begins behind it, after a sleep chip_pwr_up_step() brings it up too.
 * Clock order: loader/first_input.c, spec/first.md "The input look"; interrupts:
 * seq/rx_irq_route.tsv.
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "chip_seq.h"
#include "hal/delay.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/port3.h" /* RX_PORT3 */
#include "ip/pwr/pwr_group.h"
#include "lib/seq.h"

/* the detector's clock on, before the rest is set */
#define T_REF_MS 8u

#define T_GROUP_A_MS 10u /* from the supply of group A to its first use */

/* phases of chip_pwr_up_step (software codes) */
#define PH_CHECK   0u
#define PH_CLOCK   1u
#define PH_CONNECT 2u

/* a group that is on: both switches closed, neither isolated nor in reset */
#define GROUP_MASK                                                             \
	(PWR_HDMIRX_GROUP_STRONG_FLAG_MASK | PWR_HDMIRX_GROUP_WEAK_FLAG_MASK | \
	 PWR_HDMIRX_GROUP_ISO_MASK | PWR_HDMIRX_GROUP_RESET_MASK)
#define GROUP_ON (PWR_HDMIRX_GROUP_STRONG_FLAG_MASK | PWR_HDMIRX_GROUP_WEAK_FLAG_MASK)

/* the switches of a group, one bit each */
#define GROUP_SWITCHES (PWR_HDMIRX_GROUP_WEAK_EN_MASK | PWR_HDMIRX_GROUP_STRONG_EN_MASK)

static struct {
	uint8_t phase;
	uint8_t err;
} chip_pwr;

/* step player context of the tables of the groups and of the interrupt routing */
static struct seq_ctx XDATA chip_seq;

/**
 * chip_pwr_up_step() - the receiver's reference clocks on, one step per call (INTERFACES L6)
 * @group: CHIP_PWR_HDMI_RX (group A stays with ip/pwr/pwr_group_rl6432.c: STEP_FAIL, E_PWR)
 *
 * After chip_pwr_down() two steps come before: the supply of group A and the switches of the other
 * groups on, all of them isolated, and T_GROUP_A_MS later the isolation off, in the order of the
 * factory firmware (seq/pwr_groups_rl6432.tsv). A switch that does not report on
 * in 250 us holds nothing up; only the receiver's own group has to be on at the end.
 * Then, and after a start at once: check of the group, bias of the PHY that lets the clock lane
 * through before anything is locked, clock of the TMDS clock detector, then T_REF_MS. Last call:
 * the dividers of the sync processor and of the measure. Context: main, M2PLL running; after a
 * start power group A is up. Return: STEP_DONE, a number of ms (call again after them) or STEP_FAIL
 * with chip_pwr_error() = E_PWR (the group is not on).
 */
uint8_t chip_pwr_up_step(uint8_t group)
{
	uint8_t r;

	if (group == CHIP_PWR_HDMI_RX && chip_pwr.phase == PH_CHECK &&
	    (reg_rd(PWR_HDMIRX_GROUP_REG) & GROUP_SWITCHES) == 0u) {
		(void)seq_play(seq_pwr_hold, &chip_seq);
		pwr_group_supply();
		/* a switch that stays silent ends its own wait only: the run goes on behind it */
		seq_start(&chip_seq);
		do
			r = seq_run(seq_pwr_on, (const uint8_t XDATA *)0, &chip_seq);
		while (r == SEQ_ERR);
		chip_pwr.phase = PH_CONNECT;
		return T_GROUP_A_MS;
	}
	if (group == CHIP_PWR_HDMI_RX && chip_pwr.phase == PH_CONNECT) {
		(void)pwr_group_up(); /* group A; its two steps cannot fail */
		(void)seq_play(seq_pwr_connect, &chip_seq);
		chip_pwr.phase = PH_CHECK;
	}
	if (group != CHIP_PWR_HDMI_RX || !chip_pwr_is_up(group)) {
		chip_pwr.phase = PH_CHECK;
		chip_pwr.err = E_PWR;
		return STEP_FAIL;
	}
	if (chip_pwr.phase == PH_CHECK) {
		if (RX_PORT3) { /* the same on the second connector */
			reg_fwr(RXPHY_PORT3_BIAS_CTRL_CK_BIAS_BOOST, true);
			reg_fwr(RXPHY_PORT3_BIAS_CTRL_POWER_SAVE, true);
			reg_fwr(HDMIRX_PORT3_DET_CLK_CTRL_REF_SEL, true);
			reg_fwr(HDMIRX_PORT3_DET_CLK_CTRL_CLK_EN, true);
		} else {
			reg_fwr(RXPHY_BIAS_CTRL_CK_BIAS_BOOST, true);
			reg_fwr(RXPHY_BIAS_CTRL_POWER_SAVE, true);  /* 1 = clock lane through */
			reg_fwr(HDMIRX_DET_CLK_CTRL_REF_SEL, true); /* M2PLL / 13 */
			reg_fwr(HDMIRX_DET_CLK_CTRL_CLK_EN, true);
		}
		chip_pwr.phase = PH_CLOCK;
		return T_REF_MS;
	}
	chip_pwr.phase = PH_CHECK;
	/* M2PLL / 13 and M2PLL / 4: 2338 clocks a line of 37.5 kHz */
	reg_upd(CLK_SYNCPROC_DIV_REG, CLK_SYNCPROC_DIV_DIV_MASK,
		reg_fval(CLK_SYNCPROC_DIV_DIV, CLK_SYNCPROC_DIV_DIV_M2PLL_DIV13));
	reg_upd(CLK_MEAS_DIV_REG, CLK_MEAS_DIV_DIV_MASK,
		reg_fval(CLK_MEAS_DIV_DIV, CLK_MEAS_DIV_DIV_M2PLL_DIV4));
	chip_pwr.err = E_OK;
	return STEP_DONE;
}

/**
 * chip_pwr_error() - reason of the last STEP_FAIL of chip_pwr_up_step()
 *
 * Context: main. Return: E_PWR or E_OK.
 */
uint8_t chip_pwr_error(void)
{
	return chip_pwr.err;
}

/**
 * chip_pwr_down() - power groups off: isolation on, then the switches off
 * @group: CHIP_PWR_HDMI_RX: every group with switches of its own (spec/chip/rl6432/power.md), the
 *	dividers of the receiver back to the crystal; CHIP_PWR_DISPLAY: group A, last of all
 *
 * The order of the factory firmware, but for group A, whose isolation goes on
 * only when it is the one to go. The clock detector goes on without the groups; nothing
 * else of the receiver, and with group A gone nothing of the display, may be used until
 * chip_pwr_up_step() and, for the display, the panel service have brought them up again. Hot plug,
 * EDID, DDC/CI, keys and ISP hang on none of them. Context: main.
 */
void chip_pwr_down(uint8_t group)
{
	if (group == CHIP_PWR_DISPLAY) {
		pwr_group_down();
		return;
	}
	(void)seq_play(seq_pwr_off, &chip_seq);
	/* the values of the reset: the M2PLL may stop */
	reg_upd(CLK_SYNCPROC_DIV_REG, CLK_SYNCPROC_DIV_DIV_MASK,
		reg_fval(CLK_SYNCPROC_DIV_DIV, CLK_SYNCPROC_DIV_DIV_XTAL));
	reg_upd(CLK_MEAS_DIV_REG, CLK_MEAS_DIV_DIV_MASK,
		reg_fval(CLK_MEAS_DIV_DIV, CLK_MEAS_DIV_DIV_XTAL));
	chip_pwr.phase = PH_CHECK;
}

#if HDMI2_IMAGE
/**
 * chip_pwr_again() - the next chip_pwr_up_step() begins at its first step, the groups stay on
 *
 * For a look at the other connector. Context: main.
 */
void chip_pwr_again(void)
{
	chip_pwr.phase = PH_CHECK;
}
#endif

/**
 * chip_pwr_is_up() - whether a power group is on now
 * @group: CHIP_PWR_HDMI_RX (other groups: false)
 *
 * Context: main. Reads only.
 */
bool chip_pwr_is_up(uint8_t group)
{
	if (group != CHIP_PWR_HDMI_RX)
		return false;
	return (reg_rd(PWR_HDMIRX_GROUP_REG) & GROUP_MASK) == GROUP_ON;
}

/**
 * chip_hdmi_irq_route() - route only the receiver's interrupt sources to INT0
 *
 * The scaler's master enable on and every other scaler / measure enable of the INT0 class off, as
 * chip/rl6492/chip.c does it; the enables that stand beside write-1-to-clear flags are field
 * writes. The external line of INT0 is off (BOARD_EXT_INT_LINES of
 * board_wiring.h) where the board holds it low. Context: main, INT0 masked, once in the receiver's
 * init.
 */
void chip_hdmi_irq_route(void)
{
	(void)seq_play(seq_rx_irq_route, &chip_seq); /* master enable on, INT0-class enables off */
	reg_fwr(SYS_IRQ_CTRL1_TOTAL_STOP_IRQ_EN, false);
	reg_fwr(SYS_IRQ_CTRL1_TOTAL_START_IRQ_EN, false);
	reg_fwr(MEAS_ONLINE_IRQ_RANGE_HS_OVR_IRQ_EN, false);
	reg_fwr(MEAS_ONLINE_IRQ_RANGE_VS_OVR_IRQ_EN, false);
	reg_fwr(MEAS_ONLINE_IRQ_RANGE_HS_PULSE_OVR_IRQ_EN, false);
	reg_clear(MEAS_ONLINE_IRQ_RANGE_HS_OVER_RANGE);
	reg_clear(MEAS_ONLINE_IRQ_RANGE_VS_OVER_RANGE);
	reg_clear(MEAS_ONLINE_IRQ_RANGE_HS_PULSE_OVR);
	(void)seq_play(seq_meas_irq, &chip_seq); /* measure interrupt enables off */
}

/**
 * chip_hdmi_irq_watch() - arm or mask the on-line timing watch sources of INT0
 * @on: true = arm each source whose flag is clear now, false = every watch enable 0
 *
 * The sources and the rules of chip/rl6492/chip.c: a latched flag is not armed, and the
 * read-modify-writes run with the interrupts masked, because the INT0 handler masks the on-line
 * measure's enables (chip_irq.h). Context: main.
 */
void chip_hdmi_irq_watch(bool on)
{
	__critical {
		if (on && !reg_ftest(MEAS_ONLINE_IRQ_RANGE_HS_OVER_RANGE))
			reg_fwr(MEAS_ONLINE_IRQ_RANGE_HS_OVR_IRQ_EN, true);
		else
			reg_fwr(MEAS_ONLINE_IRQ_RANGE_HS_OVR_IRQ_EN, false);
		if (on && !reg_ftest(MEAS_ONLINE_IRQ_RANGE_VS_OVER_RANGE))
			reg_fwr(MEAS_ONLINE_IRQ_RANGE_VS_OVR_IRQ_EN, true);
		else
			reg_fwr(MEAS_ONLINE_IRQ_RANGE_VS_OVR_IRQ_EN, false);
		if (on && !reg_ftest(MEAS_ONLINE_IRQ_RANGE_HS_PULSE_OVR))
			reg_fwr(MEAS_ONLINE_IRQ_RANGE_HS_PULSE_OVR_IRQ_EN, true);
		else
			reg_fwr(MEAS_ONLINE_IRQ_RANGE_HS_PULSE_OVR_IRQ_EN, false);
		if (on && !reg_ftest(SCALER_FAULT_STATUS_INPUT_VS_ERR) &&
		    !reg_ftest(SCALER_FAULT_STATUS_INPUT_HS_ERR))
			reg_fwr(SYS_IRQ_CTRL0_IRQ_IHV_EN, true);
		else
			reg_fwr(SYS_IRQ_CTRL0_IRQ_IHV_EN, false);
		if (on && !reg_ftest(SCALER_FAULT_STATUS_FIFO_OVERFLOW) &&
		    !reg_ftest(SCALER_FAULT_STATUS_FIFO_UNDERFLOW))
			reg_fwr(SYS_IRQ_CTRL0_IRQ_BUFFER_EN, true);
		else
			reg_fwr(SYS_IRQ_CTRL0_IRQ_BUFFER_EN, false);
	}
}
