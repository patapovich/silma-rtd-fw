// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * RL6492 chip glue of the DP receiver build (make DP=1 only, spec/dp/README.md): the USB-C combo
 * PHY's lanes and the AUX pair by the plug orientation and the pin assignment.
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "hal/reg.h"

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
 * The lane receivers' set-up of every DP Configure (seq/dprx_lanes.tsv, its first table; a
 * training builds on it), then the lane map for this orientation and pin assignment: which
 * physical lane carries each logical one, the lanes whose P and N the board swaps, and the lane
 * that gives the link clock.
 *
 * With C and E all four lanes DP receive with their termination on, as in the factory firmware
 *, four DP lanes (no USB3 beside them) and the orientation bit of the
 * connected pin: the last two are what the reference build writes when the source configures
 * DP Alt Mode, pin assignment C (emu2 run of the reference build with a DP Alt
 * partner; the boot default is). The mode byte is changed bit by bit, as the
 * factory firmware does: its receive sample setting, bits 3:0, keeps the
 * chip's reset value 0F. Pin assignment E takes the same bytes
 * (the two differ in lane map and polarity only). The lanes lock with
 * them in both orientations, pin assignment C (E was not run).
 *
 * Pin assignment D is C with logical lanes 0 and 1 only, on the same pins (physical lanes 3 and 2
 * on CC1; 1 and 0 on CC2); the source's USB 3 is on the other two pairs.
 * The board has no USB 3 behind the port, so the PHY stays in its four lane mode and those
 * two pairs receive without a termination: the source finds no USB 3 device there and nothing
 * drives them.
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

	chip_dp_lane_init();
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
