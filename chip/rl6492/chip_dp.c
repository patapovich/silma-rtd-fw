// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * RL6492 chip glue of the DP receiver build (make DP=1 only, spec/dp/README.md): the power group of
 * the USB-C block (spec/seq/dprx_power.tsv). The group comes up as the factory firmware brings it
 * up at about 570-600 ms of its boot: block reset on with both switches off, weak switch and its
 * flag, strong switch and its flag, the analog isolation of the Type-C group released, the block
 * reset released. P6F_27 and the Type-C isolation bit are written only here (never-write rule
 * M1A.OTHERGROUPS, amendment M4.DPGRP); the DP / USB3 PHY group is the HDMI receiver's
 * (chip_pwr_up_step(CHIP_PWR_HDMI_RX)), the DP input shares it.
 */
#include "chip/chip.h"
#include "chip/rl6492/fields.h"
#include "chip/rl6492/seq_tables_dp.h" /* the USB-C port's step tables */
#include "hal/delay.h"
#include "hal/reg.h"
#include "kernel/k.h"
#include "lib/seq.h"

/*
 * each switch flag is polled every 5 us for 10 ms: the wait of the power table (the trace
 * logs no reads, so the HDMI groups' order is mirrored with a longer bound; both flags rise,
 *). The bound is
 * the millisecond tick, not a count of polls: a count runs long wherever a poll costs more than
 * its 5 us wait (ucsim: 1.4 s for 2000 polls, the main loop's check-in withheld; m4-30)
 */
#define DP_FLAG_POLL_US 5u
#define DP_FLAG_MAX_MS  10u

/* field value */
#define PWR_ON 1u

/* the group register's parts of the power-up bytes */
#define GRP_RESET  reg_fval(P6F_27_UFP_TPC_PWRCUT_SOFT_RST, PWR_ON)
#define GRP_WEAK   reg_fval(P6F_27_UFP_TPC_PWRCUT_W_EN, PWR_ON)
#define GRP_STRONG reg_fval(P6F_27_UFP_TPC_PWRCUT_S_EN, PWR_ON)

/*
 * wait for one switch flag of the USB-C group register; true = it rose. Polls until more than
 * DP_FLAG_MAX_MS ticks have passed (at least 10 ms, at most 11 ms and one poll). Context: main
 * loop (k_now16()).
 */
static bool dp_flag_wait(uint8_t flag)
{
	uint16_t t0 = k_now16();

	while ((uint16_t)(k_now16() - t0) <= DP_FLAG_MAX_MS) {
		if ((reg_rd(P6F_27_REG) & flag) != 0u)
			return true;
		hal_delay_us(DP_FLAG_POLL_US);
	}
	return (reg_rd(P6F_27_REG) & flag) != 0u;
}

/**
 * chip_dp_pwr_up() - bring the USB-C block's power group up (DP build)
 *
 * Every write of the group register is a whole byte, the values of the factory boot in its order
 *: the isolation control bit stays 0 throughout. Context: main.
 *
 * Return: E_OK, or E_PWR_FLAG when a switch flag did not rise (the group is left in reset with its
 * switches as written: a switch-off write is not part of the amendment).
 */
uint8_t chip_dp_pwr_up(void) BANKED
{
	/* block reset on, both switches off */
	reg_wr_byte(P6F_27, GRP_RESET);
	/* weak switch on, then its power-good flag */
	reg_wr_byte(P6F_27, GRP_RESET | GRP_WEAK);
	if (!dp_flag_wait(P6F_27_UFP_TPC_PWRCUT_W_FLAG_MASK))
		return E_PWR_FLAG;
	/* strong switch on, then its power-good flag */
	reg_wr_byte(P6F_27, GRP_RESET | GRP_WEAK | GRP_STRONG);
	if (!dp_flag_wait(P6F_27_UFP_TPC_PWRCUT_S_FLAG_MASK))
		return E_PWR_FLAG;
	/*
	 * analog isolation of the Type-C group released; the USB3 retimer group stays isolated (the
	 * board has no USB3 data path); the meaning of the bit rests on the register
	 * database only
	 */
	reg_fwr_name(PWR_ISO_CTRL0_OTHERS, PWR_ISO_CTRL0_OTHERS_TYPEC);
	/* block reset released, both switches stay on */
	reg_wr_byte(P6F_27, GRP_WEAK | GRP_STRONG);
	return E_OK;
}

/**
 * chip_dp_rx_ready() - the receive PHY's power group is up
 *
 * The DP input shares the HDMI receiver's PHY group: its lanes lock only once that group is up.
 * Context: main.
 *
 * Return: chip_pwr_is_up(CHIP_PWR_HDMI_RX).
 */
bool chip_dp_rx_ready(void) BANKED
{
	return chip_pwr_is_up(CHIP_PWR_HDMI_RX);
}

/* the USB-C port's step table run and the attach table's parameters (the connected CC pin) */
static struct seq_ctx XDATA typec_seq;
static uint8_t XDATA typec_par[SEQ_TYPEC_ATTACH_NPARAMS];

/**
 * chip_typec_setup() - the USB-C port set-up as a sink, its step table (DP build)
 *
 * spec/seq/typec_setup.tsv, the table part: block clocks, the BMC timing, the comparator trims,
 * the VBUS converter and its thresholds, every interrupt enable off. The flag clears and the arm
 * of the attach state machine follow in ip/typec. Context: main.
 */
void chip_typec_setup(void) BANKED
{
	(void)seq_play(seq_typec_setup, &typec_seq);
}

/**
 * chip_typec_attach() - the attach writes of the connected CC pin, its step table (DP build)
 * @cc1: the connection is on CC1 (else CC2)
 *
 * spec/seq/typec_attach.tsv, the table part: that pin's detection and channel, then the pin
 * itself on (the other pin's bits 0), the BMC line, the packet kinds and the header fields the
 * receiver expects, both message id resets released, then every reset of the PD block released
 * (its two global resets as well: the set-up leaves them released, OF-M4-18).
 * Then the AUX pair's pin pulls and its P / N swap off, as the factory firmware has them at every
 * port check before DP Alt Mode (OF-DP-14): an attach that
 * follows a plug turned over without a detach in between (during a hard reset's wait) keeps
 * nothing of the old orientation; the next DP Configure sets both for the new one
 * (chip_dp_lanes()). Context: main.
 */
void chip_typec_attach(uint8_t cc1) BANKED
{
	if (cc1 != 0u) {
		typec_par[SEQ_TYPEC_ATTACH_P_CC_SEL] =
			reg_fval(TYPEC_CC_DET_TPC_CC1_DET_EN, PWR_ON) |
			reg_fval(TYPEC_CC_DET_TPC_CC1_CHANNEL_EN, PWR_ON);
		typec_par[SEQ_TYPEC_ATTACH_P_CC_ON] = typec_par[SEQ_TYPEC_ATTACH_P_CC_SEL] |
						      reg_fval(TYPEC_CC_DET_TPC_CC1_EN, PWR_ON);
	} else {
		typec_par[SEQ_TYPEC_ATTACH_P_CC_SEL] =
			reg_fval(TYPEC_CC_DET_TPC_CC2_DET_EN, PWR_ON) |
			reg_fval(TYPEC_CC_DET_TPC_CC2_CHANNEL_EN, PWR_ON);
		typec_par[SEQ_TYPEC_ATTACH_P_CC_ON] = typec_par[SEQ_TYPEC_ATTACH_P_CC_SEL] |
						      reg_fval(TYPEC_CC_DET_TPC_CC2_EN, PWR_ON);
	}
	seq_start(&typec_seq);
	(void)seq_run(seq_typec_attach, typec_par, &typec_seq);
	reg_wr_byte(SYS_PINPULL_1, SYS_PINPULL_1_AUX_A_OFF);
	reg_wr_byte(SYS_PINPULL_2, SYS_PINPULL_2_AUX_B_OFF);
	reg_fwr_name(DPRX_AUX_ANA_6_PN_SWAP, DPRX_AUX_ANA_6_PN_SWAP_NORMAL);
}

/*
 * lane map of the board (DPRX_LANE_MUX, two bits per logical lane, lane 0 lowest) and its P / N
 * swaps (one bit per physical lane) by pin assignment and connected CC pin
 */
#define MAP_C_CC1 0x4Bu
#define MAP_C_CC2 0xE1u
#define MAP_E_CC1 0xB4u
#define MAP_E_CC2 0x1Eu
#define SWAP_C    0x05u /* physical lanes 0 and 2 */
#define SWAP_E    0x0Au /* physical lanes 1 and 3 */

/* the combo PHY's lane byte: every pair receives, the DP lanes with their termination on */
#define LANES_RX                                                               \
	(DPRX_COMBO_LANES_LANE3_DP_SEL_DP | DPRX_COMBO_LANES_LANE2_DP_SEL_DP | \
	 DPRX_COMBO_LANES_LANE1_DP_SEL_DP | DPRX_COMBO_LANES_LANE0_DP_SEL_DP)
#define TERM_32 (DPRX_COMBO_LANES_LANE3_Z0_EN_MASK | DPRX_COMBO_LANES_LANE2_Z0_EN_MASK)
#define TERM_10 (DPRX_COMBO_LANES_LANE1_Z0_EN_MASK | DPRX_COMBO_LANES_LANE0_Z0_EN_MASK)

/**
 * chip_dp_lanes() - the USB-C combo PHY's lanes for DP Alt Mode (DP build)
 * @cc1: the connection is on CC1 (else CC2: the plug is flipped)
 * @pin: the pin assignment, CHIP_DP_PIN_*
 *
 * The lane receivers' set-up of every DP Configure (spec/seq/dprx_lanes.tsv, its first table; a
 * training builds on it), then the lane map for this orientation and pin assignment: which
 * physical lane carries each logical one, the lanes whose P and N the board swaps, and the lane
 * that gives the link clock.
 *
 * With C and E all four lanes DP receive with their termination on, as in the factory firmware
 *, four DP lanes (no USB3 beside them) and the orientation bit of the
 * connected pin: the last two are what the reference build writes when the source configures
 * DP Alt Mode, pin assignment C (emu2 run of the reference build with a DP Alt
 * partner; the boot default is). The mode byte is changed bit by bit, as the
 * factory firmware does: its receive sample setting, bits 3:0, keeps the chip's reset
 * value 0F. Pin assignment E takes the same bytes
 * (the two differ in lane map and polarity only). The lanes lock with
 * them in both orientations, pin assignment C (E was not run).
 *
 * Pin assignment D is C with logical lanes 0 and 1 only, on the same pins (physical lanes
 * 3 and 2 on CC1, 1 and 0 on CC2); the source's USB 3 is on the other two pairs. The board has
 * no USB 3 behind the port, so the PHY stays in its four lane mode and those two pairs
 * receive without a termination: the source finds no USB 3 device there and nothing drives them.
 *
 * At the same moment the AUX pair on the SBU contacts follows the plug: AUX+ and AUX- change
 * contacts when it is turned over, and pin assignment E has them the other way round than C. The
 * factory firmware then swaps P and N in the AUX receiver and the pulls of the two pins with them
 * (C on CC1 and E on CC2 straight with pulls 02 / 40, C on CC2 and E on CC1
 * swapped with pulls 01 / 80; the pulls' meaning is OF-DP-14, belief: the DP sink bias of AUX+ up
 * and AUX- down). With the swap off no request of a laptop on CC2 was decoded, while
 * the same laptop trains on CC1; with it on a laptop trains on CC2 too
 *. The pins' function stays the chip's reset value, the AUX pair
 *. The detach table and every attach turn the swap and the pulls off
 * again. Context: main.
 */
void chip_dp_lanes(uint8_t cc1, uint8_t pin) BANKED
{
	uint8_t map;

	(void)seq_play(seq_dp_lane_init, &typec_seq);
	if (pin == CHIP_DP_PIN_E) {
		map = (cc1 != 0u) ? MAP_E_CC1 : MAP_E_CC2;
		reg_fwr(DPRX_LANE_POL_PN_SWAP, SWAP_E);
	} else {
		map = (cc1 != 0u) ? MAP_C_CC1 : MAP_C_CC2;
		reg_fwr(DPRX_LANE_POL_PN_SWAP, SWAP_C);
	}
	reg_wr(DPRX_LANE_MUX_REG, map);
	/* the link clock comes from the physical lane of logical lane 0 */
	reg_fwr_rt(DPRX_LINK_CLK_SEL_LANE, map);
	/* the DP lanes, each with its termination */
	if (pin != CHIP_DP_PIN_D)
		reg_wr_byte(DPRX_COMBO_LANES, LANES_RX | TERM_32 | TERM_10);
	else if (cc1 != 0u)
		reg_wr_byte(DPRX_COMBO_LANES, LANES_RX | TERM_32);
	else
		reg_wr_byte(DPRX_COMBO_LANES, LANES_RX | TERM_10);
	reg_fwr_name(DPRX_COMBO_MODE_USB3_SEL, DPRX_COMBO_MODE_USB3_SEL_FOUR_LANE_DP);
	if (cc1 != 0u)
		reg_fwr_name(DPRX_COMBO_MODE_USB3_LANE_SEL, DPRX_COMBO_MODE_USB3_LANE_SEL_NORMAL);
	else
		reg_fwr_name(DPRX_COMBO_MODE_USB3_LANE_SEL, DPRX_COMBO_MODE_USB3_LANE_SEL_FLIPPED);
	/*
	 * AUX+ and AUX- on their own contacts: C and D on CC1, E on CC2. The argument is turned
	 * over for E in place: a variable of its own takes the DP image's last byte of XDATA.
	 */
	if (pin == CHIP_DP_PIN_E)
		cc1 = (cc1 != 0u) ? 0u : 1u;
	if (cc1 != 0u) {
		reg_wr_byte(SYS_PINPULL_1, SYS_PINPULL_1_AUX_A_PULL2);
		reg_wr_byte(SYS_PINPULL_2, SYS_PINPULL_2_AUX_B_PULL1);
		reg_fwr_name(DPRX_AUX_ANA_6_PN_SWAP, DPRX_AUX_ANA_6_PN_SWAP_NORMAL);
	} else {
		reg_wr_byte(SYS_PINPULL_1, SYS_PINPULL_1_AUX_A_PULL1);
		reg_wr_byte(SYS_PINPULL_2, SYS_PINPULL_2_AUX_B_PULL2);
		reg_fwr_name(DPRX_AUX_ANA_6_PN_SWAP, DPRX_AUX_ANA_6_PN_SWAP_SWAPPED);
	}
}

/**
 * chip_typec_detach() - the detach writes, its step table (DP build)
 *
 * spec/seq/typec_detach.tsv: the BMC line and the PD block off, both CC pins detected again, the
 * AUX pair's pin pulls and P / N swap of DP Alt Mode off (the factory's values before DP Alt
 * Mode). Context: main.
 */
void chip_typec_detach(void) BANKED
{
	(void)seq_play(seq_typec_detach, &typec_seq);
}
