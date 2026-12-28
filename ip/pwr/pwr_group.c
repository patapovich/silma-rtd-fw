// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display power group A (spec/seq/display_power.tsv). P0_09 is always on: it switches the group,
 * so its reads and read-modify-writes are safe in any group state. No P0_09 mask includes bit 3
 * (crystal clock select, rule M1A.XTALSEL); P0_F0 bits 2:0 and P0_F1 are never written (rule
 * M1A.OTHERGROUPS). The waits here are busy polls of at most 250 us; the ready-check spacing (1 ms)
 * and the 10 ms settle are kernel timers of the panel service.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/delay.h"
#include "ip/pwr/pwr_group.h"
#include "lib/records.h"
#include "board_gen.h"

/* power-on flag wait 250 us (spec/seq/display_power.tsv steps 8, 10) */
#define FLAG_WAIT_US 250u
/* one flag read per delay step */
#define FLAG_POLL_US HAL_DELAY_STEP_US
/* flag_budget: flag reads in the wait */
#define FLAG_POLLS (FLAG_WAIT_US / FLAG_POLL_US)

/* poll P0_09 for a power-on flag: true when it came */
static bool flag_wait(uint8_t flag)
{
	uint8_t i;

	for (i = 0u; i < FLAG_POLLS; i++) {
		if ((reg_rd(PWR_GA_CTRL_REG) & flag) != 0u)
			return true;
		hal_delay_us(FLAG_POLL_US);
	}
	return (reg_rd(PWR_GA_CTRL_REG) & flag) != 0u;
}

uint8_t pwr_group_up(void)
{
	/* group A soft reset on */
	reg_upd(PWR_GA_CTRL_REG, PWR_GA_CTRL_RST_MASK, PWR_GA_CTRL_RST_RESET);
	/* weak power switch on */
	reg_upd(PWR_GA_CTRL_REG, PWR_GA_CTRL_WEN_MASK, PWR_GA_CTRL_WEN_ON);
	if (!flag_wait(PWR_GA_CTRL_WFLAG_MASK)) /* weak power-on flag, 250 us */
		return E_GA_FLAG;
	/* strong power switch on */
	reg_upd(PWR_GA_CTRL_REG, PWR_GA_CTRL_SEN_MASK, PWR_GA_CTRL_SEN_ON);
	if (!flag_wait(PWR_GA_CTRL_SFLAG_MASK)) /* strong power-on flag, 250 us */
		return E_GA_FLAG;
	/* the pins the board only holds: on PCB800869 one, maybe the enable of the core regulator
	 */
	BOARD_PINS_HELD();
	/* digital isolation off */
	reg_upd(PWR_GA_CTRL_REG, PWR_GA_CTRL_ISO_MASK, PWR_GA_CTRL_ISO_NORMAL);
	/* analog isolation off (P00.F0.gaiso: 11 is normal) */
	reg_upd(PWR_ISO_CTRL0_REG, PWR_ISO_CTRL0_GAISO_MASK, PWR_ISO_CTRL0_GAISO_NORMAL);
	return E_OK;
}

uint8_t pwr_group_ready_probe(void)
{
	uint8_t v;

	/* LVDS, the reset value */
	reg_wr_byte(EDPTX_OUT_TYPE, EDPTX_OUT_TYPE_TYPE_LVDS);
	v = reg_rd(EDPTX_OUT_TYPE_REG);
	return (v == EDPTX_OUT_TYPE_TYPE_LVDS) ? 1u : 0u;
}

void pwr_group_release(void)
{
	/* group A soft reset released */
	reg_upd(PWR_GA_CTRL_REG, PWR_GA_CTRL_RST_MASK, PWR_GA_CTRL_RST_RUN);
	/* eDP pad port A pull-downs off */
	reg_upd(EDPTX_PAD_PDA_REG, EDPTX_PAD_PDA_PD_WEAK_MASK | EDPTX_PAD_PDA_PD_STRONG_MASK,
		EDPTX_PAD_PDA_PD_WEAK_OFF | EDPTX_PAD_PDA_PD_STRONG_OFF);
	/* port B */
	reg_upd(EDPTX_PAD_PDB_REG, EDPTX_PAD_PDB_PD_MASK, EDPTX_PAD_PDB_PD_OFF);
	/* pad ports A and B power on (bits 7, 3 untouched) */
	reg_upd(EDPTX_PAD_PWR_REG, EDPTX_PAD_PWR_PORTA_PWR_MASK | EDPTX_PAD_PWR_PORTB_PWR_MASK,
		EDPTX_PAD_PWR_PORTA_PWR_ON | EDPTX_PAD_PWR_PORTB_PWR_ON);
}
