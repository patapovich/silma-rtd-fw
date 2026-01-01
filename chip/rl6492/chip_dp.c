// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * RL6492 chip glue of the DP receiver build (make DP=1 only, spec/dp/README.md): the USB-C port's
 * step tables, which only code in HICODE can name. The power group of the block is in
 * ip/dp_rx/dp_pwr_rl6492.c, the lanes of DP Alt Mode in ip/typec/dp_lanes_rl6492.c.
 */
#include "chip/chip.h"
#include "chip/rl6492/fields.h"
#include "chip/rl6492/seq_tables_dp.h" /* the USB-C port's step tables */
#include "hal/reg.h"
#include "lib/seq.h"

/* field value */
#define PWR_ON 1u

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
 * seq/typec_setup.tsv, the table part: block clocks, the BMC timing, the comparator trims,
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
 * seq/typec_attach.tsv, the table part: that pin's detection and channel, then the pin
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

/**
 * chip_dp_lane_init() - the lane receivers' set-up of a DP Configure, its step table (DP build)
 *
 * seq/dprx_lanes.tsv, its first table. Context: main (chip_dp_lanes()).
 */
void chip_dp_lane_init(void) BANKED
{
	(void)seq_play(seq_dp_lane_init, &typec_seq);
}

/**
 * chip_typec_detach() - the detach writes, its step table (DP build)
 *
 * seq/typec_detach.tsv: the BMC line and the PD block off, both CC pins detected again, the
 * AUX pair's pin pulls and P / N swap of DP Alt Mode off (the factory's values before DP Alt
 * Mode). Context: main.
 */
void chip_typec_detach(void) BANKED
{
	(void)seq_play(seq_typec_detach, &typec_seq);
}
