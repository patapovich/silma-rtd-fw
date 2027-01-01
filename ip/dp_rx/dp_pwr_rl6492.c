// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * RL6492 chip glue of the DP receiver build (make DP=1 only, spec/dp/README.md): the power group of
 * the USB-C block (seq/dprx_power.tsv). The group comes up as the factory firmware brings it
 * up at about 570-600 ms of its boot: block reset on with both switches off, weak switch and its
 * flag, strong switch and its flag, the analog isolation of the Type-C group released, the block
 * reset released. P6F_27 and the Type-C isolation bit are written only here (never-write rule
 * M1A.OTHERGROUPS, amendment M4.DPGRP); the DP / USB3 PHY group is the HDMI receiver's
 * (chip_pwr_up_step(CHIP_PWR_HDMI_RX)), the DP input shares it.
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "hal/delay.h"
#include "hal/reg.h"
#include "kernel/k.h"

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
#define GRP_RESET  reg_fval(PWR_TYPEC_GROUP_UFP_TPC_PWRCUT_SOFT_RST, PWR_ON)
#define GRP_WEAK   reg_fval(PWR_TYPEC_GROUP_UFP_TPC_PWRCUT_W_EN, PWR_ON)
#define GRP_STRONG reg_fval(PWR_TYPEC_GROUP_UFP_TPC_PWRCUT_S_EN, PWR_ON)

/*
 * wait for one switch flag of the USB-C group register; true = it rose. Polls until more than
 * DP_FLAG_MAX_MS ticks have passed (at least 10 ms, at most 11 ms and one poll). Context: main
 * loop (k_now16()).
 */
static bool dp_flag_wait(uint8_t flag)
{
	uint16_t t0 = k_now16();

	while ((uint16_t)(k_now16() - t0) <= DP_FLAG_MAX_MS) {
		if ((reg_rd(PWR_TYPEC_GROUP_REG) & flag) != 0u)
			return true;
		hal_delay_us(DP_FLAG_POLL_US);
	}
	return (reg_rd(PWR_TYPEC_GROUP_REG) & flag) != 0u;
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
	reg_wr_byte(PWR_TYPEC_GROUP, GRP_RESET);
	/* weak switch on, then its power-good flag */
	reg_wr_byte(PWR_TYPEC_GROUP, GRP_RESET | GRP_WEAK);
	if (!dp_flag_wait(PWR_TYPEC_GROUP_UFP_TPC_PWRCUT_W_FLAG_MASK))
		return E_PWR_FLAG;
	/* strong switch on, then its power-good flag */
	reg_wr_byte(PWR_TYPEC_GROUP, GRP_RESET | GRP_WEAK | GRP_STRONG);
	if (!dp_flag_wait(PWR_TYPEC_GROUP_UFP_TPC_PWRCUT_S_FLAG_MASK))
		return E_PWR_FLAG;
	/*
	 * analog isolation of the Type-C group released; the USB3 retimer group stays isolated (the
	 * board has no USB3 data path); the meaning of the bit rests on the register
	 * database only
	 */
	reg_fwr_name(PWR_ISO_CTRL0_OTHERS, PWR_ISO_CTRL0_OTHERS_TYPEC);
	/* block reset released, both switches stay on */
	reg_wr_byte(PWR_TYPEC_GROUP, GRP_WEAK | GRP_STRONG);
	return E_OK;
}
