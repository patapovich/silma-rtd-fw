// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Glue of the RL6432 (chip/chip.h): what the receiver needs before its registers can be used, and
 * the scaler interrupts that reach INT0. The power groups of the receiver come up on, neither
 * isolated nor in reset, and nothing here switches them: only the reference
 * clocks are set. The analog part of the PHY hangs on power group A, which the board supplies
 * (ip/pwr/pwr_group_rl6432.c); the receiver service starts behind it. Clock order:
 * loader/first_input.c, spec/first.md "The input look"; interrupts: seq/rx_irq_route.tsv.
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "chip_seq.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/port3.h" /* RX_PORT3 */
#include "lib/seq.h"

/* the detector's clock on, before the rest is set */
#define T_REF_MS 8u

/* phases of chip_pwr_up_step() */
#define PH_CHECK 0u
#define PH_CLOCK 1u

/* a group that is on: both switches closed, neither isolated nor in reset */
#define GROUP_MASK                                                             \
	(PWR_HDMIRX_GROUP_STRONG_FLAG_MASK | PWR_HDMIRX_GROUP_WEAK_FLAG_MASK | \
	 PWR_HDMIRX_GROUP_ISO_MASK | PWR_HDMIRX_GROUP_RESET_MASK)
#define GROUP_ON (PWR_HDMIRX_GROUP_STRONG_FLAG_MASK | PWR_HDMIRX_GROUP_WEAK_FLAG_MASK)

static struct {
	uint8_t phase;
	uint8_t err;
} chip_pwr;

/* step player context of the interrupt routing tables (chip_hdmi_irq_route) */
static struct seq_ctx XDATA chip_seq;

/**
 * chip_pwr_up_step() - the receiver's reference clocks on, one step per call (INTERFACES L6)
 * @group: CHIP_PWR_HDMI_RX (group A stays with ip/pwr/pwr_group_rl6432.c: STEP_FAIL, E_PWR)
 *
 * First call: check of the group, bias of the PHY that lets the clock lane through before anything
 * is locked, clock of the TMDS clock detector, then T_REF_MS. Second call: the dividers of the sync
 * processor and of the measure. Context: main, power group A up, M2PLL running.
 * Return: STEP_DONE, T_REF_MS (call again after that many ms) or STEP_FAIL with chip_pwr_error() =
 * E_PWR (the group is not on).
 */
uint8_t chip_pwr_up_step(uint8_t group)
{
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
 * chip_pwr_down() - the receiver's dividers back to the crystal: the M2PLL may stop
 * @group: CHIP_PWR_HDMI_RX; other groups are left alone
 *
 * The values of the reset. The power groups stay on (nobody has switched them on this die
 * yet, so what they save is not known); chip_pwr_up_step() sets the dividers again. Context: main.
 */
void chip_pwr_down(uint8_t group)
{
	if (group != CHIP_PWR_HDMI_RX)
		return;
	reg_upd(CLK_SYNCPROC_DIV_REG, CLK_SYNCPROC_DIV_DIV_MASK,
		reg_fval(CLK_SYNCPROC_DIV_DIV, CLK_SYNCPROC_DIV_DIV_XTAL));
	reg_upd(CLK_MEAS_DIV_REG, CLK_MEAS_DIV_DIV_MASK,
		reg_fval(CLK_MEAS_DIV_DIV, CLK_MEAS_DIV_DIV_XTAL));
	chip_pwr.phase = PH_CHECK;
}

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
