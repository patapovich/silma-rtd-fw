// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * RL6492 chip glue: the receiver power groups (seq/rx_power.tsv). Two groups feed the
 * HDMI input: the PHY group (lane receivers, CDR) and the receiver group (MAC). Each comes up
 * resets on -> weak switch -> flag -> strong switch -> flag; then a supply settle time, the
 * isolation released, the resets released and an end check. Then the clock dividers of the sync
 * processor and of the measure block, which the receiver blocks need, and the USB3 retimer and HDCP
 * 2.2 groups, which nothing uses, go off (the last steps of that table). Registers written here are
 * only written here (never-write rules M1A.OTHERGROUPS, M1A.LABOPT). The display group
 * (CHIP_PWR_DISPLAY) is still brought up by ip/pwr/pwr_group.c in the M1a path. Also the scaler
 * interrupt routing of the receiver (seq/rx_irq_route.tsv): which scaler sources reach INT0
 * (spec/video/owners.tsv: the receiver interrupt routing belongs to this glue).
 */
#include "chip/chip.h"
#include "chip/rl6492/fields.h"
#include "hal/delay.h"
#include "chip/rl6492/seq_tables.h"
#include "hal/reg.h"
#include "lib/seq.h"

/*
 * each switch flag is polled 50 times, 5 us and the loop apart: 0.5 ms. It was up at
 * the first read, at most 28 us behind its switch, each time
 */
#define PWR_FLAG_POLL_US 5u
#define PWR_FLAG_MAX_US  250u
#define PWR_FLAG_POLLS   (PWR_FLAG_MAX_US / PWR_FLAG_POLL_US)
/* supply settle before the isolation is released (timing) */
#define T_PWR_SETTLE_MS 10u

/* field values */
#define PWR_OFF 0u
#define PWR_ON  1u

/* phases of chip_pwr_up_step() */
#define PH_SWITCHES 0u
#define PH_RELEASE  1u

static struct {
	uint8_t phase;
	uint8_t err;
} chip_pwr;

/* step player context of the interrupt routing tables (chip_hdmi_irq_route) */
static struct seq_ctx XDATA chip_seq;

/* wait for one switch flag of a group register; true = it rose */
static bool group_flag_wait(uint16_t reg, uint8_t flag)
{
	uint8_t n;

	for (n = 0u; n < PWR_FLAG_POLLS; n++) {
		if ((reg_rd(reg) & flag) != 0u)
			return true;
		hal_delay_us(PWR_FLAG_POLL_US);
	}
	return (reg_rd(reg) & flag) != 0u;
}

/* resets on, then weak and strong switch of both groups */
static bool rx_switches_on(void)
{
	reg_upd(PWR_RXPHY_GROUP_REG, PWR_RXPHY_GROUP_SOFT_RESET_MASK,
		reg_fval(PWR_RXPHY_GROUP_SOFT_RESET, PWR_ON));
	reg_fwr(PWR_RXPHY_GROUP_BUS_RESET, PWR_ON);
	reg_fwr(PWR_HDMIRX_GROUP_RESET, PWR_ON);
	reg_fwr(PWR_RXPHY_GROUP_WEAK_EN, PWR_ON);
	if (!group_flag_wait(PWR_RXPHY_GROUP_REG, PWR_RXPHY_GROUP_WEAK_FLAG_MASK))
		return false;
	reg_fwr(PWR_RXPHY_GROUP_STRONG_EN, PWR_ON);
	if (!group_flag_wait(PWR_RXPHY_GROUP_REG, PWR_RXPHY_GROUP_STRONG_FLAG_MASK))
		return false;
	reg_upd(PWR_RXPHY_ANALOG_REG,
		PWR_RXPHY_ANALOG_DP_ANALOG_POWER_MASK | PWR_RXPHY_ANALOG_DP_SIG_DETECT_MASK,
		reg_fval(PWR_RXPHY_ANALOG_DP_ANALOG_POWER, PWR_ON) |
			reg_fval(PWR_RXPHY_ANALOG_DP_SIG_DETECT, PWR_ON)); /* analog PHY power on */
	reg_fwr(RXPHY_BIAS_CTRL_LV_SWITCH, PWR_ON); /* low-voltage switch of the PHY */
	reg_fwr(PWR_HDMIRX_GROUP_WEAK_EN, PWR_ON);
	if (!group_flag_wait(PWR_HDMIRX_GROUP_REG, PWR_HDMIRX_GROUP_WEAK_FLAG_MASK))
		return false;
	reg_fwr(PWR_HDMIRX_GROUP_STRONG_EN, PWR_ON);
	return group_flag_wait(PWR_HDMIRX_GROUP_REG, PWR_HDMIRX_GROUP_STRONG_FLAG_MASK);
}

/* end check of both groups; true = up */
static bool rx_groups_up(void)
{
	return reg_rd(PWR_RXPHY_GROUP_REG) == PWR_RXPHY_GROUP_STATE_UP &&
	       reg_rd(PWR_HDMIRX_GROUP_REG) == PWR_HDMIRX_GROUP_STATE_UP &&
	       (reg_rd(PWR_RXPHY_ANALOG_REG) &
		(PWR_RXPHY_ANALOG_DP_ANALOG_POWER_MASK | PWR_RXPHY_ANALOG_DP_SIG_DETECT_MASK)) ==
		       (reg_fval(PWR_RXPHY_ANALOG_DP_ANALOG_POWER, PWR_ON) |
			reg_fval(PWR_RXPHY_ANALOG_DP_SIG_DETECT, PWR_ON)) &&
	       (reg_rd(PWR_ISO_CTRL0_REG) & PWR_ISO_CTRL0_RXPHY_ISO_MASK) !=
		       reg_fval(PWR_ISO_CTRL0_RXPHY_ISO, PWR_ISO_CTRL0_RXPHY_ISO_ISOLATED) &&
	       reg_frd(PWR_ISO_CTRL1_HDMIRX_ISO) == PWR_ON;
}

/*
 * switch the USB3 retimer group off: the chip starts with it on and the board
 * has no USB3 data path (design:unused-blocks). Isolation first, then the strong and the weak
 * switch.
 */
static void u3_group_off(void)
{
	reg_upd(PWR_U3_GROUP_REG, PWR_U3_GROUP_ANALOG_ISO_MASK | PWR_U3_GROUP_DIG_ISO_MASK,
		reg_fval(PWR_U3_GROUP_ANALOG_ISO, PWR_ON) | reg_fval(PWR_U3_GROUP_DIG_ISO, PWR_ON));
	reg_fwr(PWR_U3_GROUP_STRONG_EN, PWR_OFF);
	reg_fwr(PWR_U3_GROUP_WEAK_EN, PWR_OFF);
}

/*
 * switch the HDCP 2.2 group off: it is on when nothing writes it and the
 * receiver offers HDCP 1.4 only, whose block is part of the receiver group (design:unused-blocks).
 * Same order as above.
 */
static void hdcp22_group_off(void)
{
	reg_fwr(PWR_HDCP22_GROUP_ISO, PWR_ON);
	reg_fwr(PWR_HDCP22_GROUP_STRONG_EN, PWR_OFF);
	reg_fwr(PWR_HDCP22_GROUP_WEAK_EN, PWR_OFF);
}

/* isolation off, resets off, end check, clock dividers, unused groups off; true = up */
static bool rx_release(void)
{
	reg_fwr(PWR_RXPHY_GROUP_ANALOG_ISO, PWR_OFF);
	reg_upd(PWR_RXPHY_GROUP_REG, PWR_RXPHY_GROUP_DIG_ISO_MASK,
		reg_fval(PWR_RXPHY_GROUP_DIG_ISO, PWR_OFF));
	reg_upd(PWR_ISO_CTRL0_REG, PWR_ISO_CTRL0_RXPHY_ISO_MASK,
		reg_fval(PWR_ISO_CTRL0_RXPHY_ISO, PWR_ISO_CTRL0_RXPHY_ISO_NORMAL));
	reg_fwr(PWR_HDMIRX_GROUP_ISO, PWR_OFF);
	reg_fwr(PWR_ISO_CTRL1_HDMIRX_ISO, PWR_ON); /* 1 = normal */
	reg_fwr(PWR_RXPHY_GROUP_BUS_RESET, PWR_OFF);
	reg_upd(PWR_RXPHY_GROUP_REG, PWR_RXPHY_GROUP_SOFT_RESET_MASK,
		reg_fval(PWR_RXPHY_GROUP_SOFT_RESET, PWR_OFF));
	reg_fwr(PWR_HDMIRX_GROUP_RESET, PWR_OFF);
	if (!rx_groups_up()) /* end check of both groups */
		return false;
	/*
	 * Clock dividers: field bit 4 = 1 selects M2PLL through the divider, bits 3:0 the divider.
	 * Sync processor clock 351 MHz / 13 = 27 MHz; measure clock 351
	 * MHz / 4 = 87.7 MHz (H period x line rate = 87.68-87.69 MHz at four
	 * line rates).
	 */
	reg_upd(CLK_SYNCPROC_DIV_REG, CLK_SYNCPROC_DIV_DIV_MASK,
		reg_fval(CLK_SYNCPROC_DIV_DIV, CLK_SYNCPROC_DIV_DIV_M2PLL_DIV13));
	reg_upd(CLK_MEAS_DIV_REG, CLK_MEAS_DIV_DIV_MASK,
		reg_fval(CLK_MEAS_DIV_DIV, CLK_MEAS_DIV_DIV_M2PLL_DIV4));
	u3_group_off();
	hdcp22_group_off();
	return true;
}

/**
 * chip_pwr_up_step() - bring a power group up, one step per call (INTERFACES L6)
 * @group: CHIP_PWR_HDMI_RX (CHIP_PWR_DISPLAY stays with the M1a path: STEP_FAIL, E_PWR)
 *
 * First call: resets and switches with their flags (polls of some 0.5 ms each at most), then a wait
 * of T_PWR_SETTLE_MS. Second call: isolation and resets released, end check, clock dividers, then
 * the unused USB3 retimer and HDCP 2.2 groups off. Context: main. Return: STEP_DONE,
 * T_PWR_SETTLE_MS (call again after that many ms) or STEP_FAIL with chip_pwr_error() = E_PWR_FLAG
 * (a switch flag did not rise) or E_PWR (end check).
 */
uint8_t chip_pwr_up_step(uint8_t group)
{
	if (group != CHIP_PWR_HDMI_RX) {
		chip_pwr.err = E_PWR;
		return STEP_FAIL;
	}
	if (chip_pwr.phase == PH_SWITCHES) {
		if (!rx_switches_on()) {
			chip_pwr.err = E_PWR_FLAG;
			return STEP_FAIL;
		}
		chip_pwr.phase = PH_RELEASE;
		return T_PWR_SETTLE_MS;
	}
	chip_pwr.phase = PH_SWITCHES;
	if (!rx_release()) {
		chip_pwr.err = E_PWR;
		return STEP_FAIL;
	}
	chip_pwr.err = E_OK;
	return STEP_DONE;
}

/**
 * chip_pwr_error() - reason of the last STEP_FAIL of chip_pwr_up_step()
 *
 * Context: main.
 * Return: E_PWR_FLAG, E_PWR or E_OK.
 */
uint8_t chip_pwr_error(void)
{
	return chip_pwr.err;
}

/**
 * chip_pwr_down() - power a group down: isolation on, then its switches off
 * @group: CHIP_PWR_HDMI_RX; other groups are left alone
 *
 * The isolation of both groups, then the receiver group, the low-voltage switch of the PHY, the
 * analog PHY and the PHY group: the order of the factory firmware and the
 * end state of the reference build's power saving (seq/rx_power.tsv steps 34-45,
 *). The resets stay as they are, the next
 * chip_pwr_up_step() sets them. The clock detector goes on without the groups; nothing else of
 * the receiver may be used until they are up again.
 * A DP build's own receiver uses the PHY group too: only while no source is attached to its USB-C
 * port. Context: main.
 */
void chip_pwr_down(uint8_t group)
{
	if (group != CHIP_PWR_HDMI_RX)
		return;
	reg_fwr(PWR_ISO_CTRL1_HDMIRX_ISO, PWR_OFF); /* 0 = isolated */
	reg_fwr(PWR_HDMIRX_GROUP_ISO, PWR_ON);
	reg_upd(PWR_ISO_CTRL0_REG, PWR_ISO_CTRL0_RXPHY_ISO_MASK,
		reg_fval(PWR_ISO_CTRL0_RXPHY_ISO, PWR_ISO_CTRL0_RXPHY_ISO_ISOLATED));
	reg_upd(PWR_RXPHY_GROUP_REG, PWR_RXPHY_GROUP_ANALOG_ISO_MASK | PWR_RXPHY_GROUP_DIG_ISO_MASK,
		reg_fval(PWR_RXPHY_GROUP_ANALOG_ISO, PWR_ON) |
			reg_fval(PWR_RXPHY_GROUP_DIG_ISO, PWR_ON));
	reg_fwr(PWR_HDMIRX_GROUP_STRONG_EN, PWR_OFF);
	reg_fwr(PWR_HDMIRX_GROUP_WEAK_EN, PWR_OFF);
	reg_fwr(RXPHY_BIAS_CTRL_LV_SWITCH, PWR_OFF);
	reg_upd(PWR_RXPHY_ANALOG_REG,
		PWR_RXPHY_ANALOG_DP_ANALOG_POWER_MASK | PWR_RXPHY_ANALOG_DP_SIG_DETECT_MASK,
		reg_fval(PWR_RXPHY_ANALOG_DP_ANALOG_POWER, PWR_OFF) |
			reg_fval(PWR_RXPHY_ANALOG_DP_SIG_DETECT, PWR_OFF));
	reg_fwr(PWR_RXPHY_GROUP_STRONG_EN, PWR_OFF);
	reg_fwr(PWR_RXPHY_GROUP_WEAK_EN, PWR_OFF);
	/* the receiver's clocks from the crystal: the M2PLL may stop */
	reg_upd(CLK_SYNCPROC_DIV_REG, CLK_SYNCPROC_DIV_DIV_MASK,
		reg_fval(CLK_SYNCPROC_DIV_DIV, CLK_SYNCPROC_DIV_DIV_XTAL));
	reg_upd(CLK_MEAS_DIV_REG, CLK_MEAS_DIV_DIV_MASK,
		reg_fval(CLK_MEAS_DIV_DIV, CLK_MEAS_DIV_DIV_XTAL));
	chip_pwr.phase = PH_SWITCHES;
}

#if HDMI2_IMAGE
/**
 * chip_pwr_again() - the next chip_pwr_up_step() begins at its first step
 *
 * Context: main.
 */
void chip_pwr_again(void)
{
	chip_pwr_down(CHIP_PWR_HDMI_RX); /* no board with this chip has a second connector */
}
#endif

/**
 * chip_pwr_is_up() - whether a power group passes its end check now
 * @group: CHIP_PWR_HDMI_RX (other groups: false)
 *
 * Context: main. Reads only.
 * Return: true when the group is up.
 */
bool chip_pwr_is_up(uint8_t group)
{
	if (group != CHIP_PWR_HDMI_RX)
		return false;
	return rx_groups_up();
}

/**
 * chip_hdmi_irq_route() - route only the receiver's interrupt sources to INT0
 *
 * The scaler master enable towards INT0 on and every other scaler / measure interrupt enable of the
 * INT0 class off (P00.04.global_en). The
 * master enable and the INT0-class enables come from the generated tables rx_irq_route /
 * meas_irq. The display start/stop and the over-range registers hold write-1-to-clear flags
 * beside their enables, so they stay here: field writes of the enables (the flags are written 0 by
 * the field write), then the stale over-range flags cleared. Called once in the receiver's init,
 * before the service sets EX0; the measure page needs the receiver power group
 * (chip_pwr_up_step(CHIP_PWR_HDMI_RX) passed). Context: main, INT0 masked.
 */
void chip_hdmi_irq_route(void)
{
	(void)seq_play(seq_rx_irq_route, &chip_seq); /* master enable on, INT0-class enables off */
	reg_fwr(SYS_IRQ_CTRL1_FRAME_STOP_IRQ_EN, false);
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
 * design:events step E1 (irq.tsv rows "scaler input H / V error", "on-line measure
 * over-range"): the three over-range pairs of the on-line measure (MEAS_ONLINE_IRQ_RANGE enables
 * 2:0 beside their write-1-to-clear flags 6:4: field writes, which write the flags 0, so none is
 * cleared here), the input H / V sync errors (SYS_IRQ_CTRL0.irq_ihv_en, flags
 * SCALER_FAULT_STATUS 6:5) and the line buffer over / underflow (SYS_IRQ_CTRL0.irq_buffer_en, flags
 * 1:0; the underflow is what a source that goes off sets). A flag already
 * latched is not armed: the glitch look has seen it (its baseline), and an enable beside it would
 * raise INT0 again at once; the display arm block clears the flags. So each source comes at most
 * once per clear. The INT0 handler masks the on-line measure's enables (chip_irq.h), so the
 * read-modify-writes here run with the interrupts masked (rule L9); the page-00 enables are masked
 * here only (no handler writes page 00): the receiver service calls this with false before INT0 is
 * on again after an on-line watch entry. Context: main.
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
