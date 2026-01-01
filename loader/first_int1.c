// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * INT1 of a first image (spec/first.md "The interrupt line"). On the first RTD2556T board INT1 was
 * asserted from the start, with no host and no enabled source. It was the line
 * itself; another board may have another cause. Which source holds it cannot be told from outside:
 * the enables are written once and the core's view of the line is no MCU register. So the image
 * looks itself, one source after another, writes down what it saw and takes the first way that
 * leaves the line quiet and still lets the slave's interrupts through.
 */
#include <stdbool.h>
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/delay.h"
#include "ip/dbgslave/dbgslave_ch.h"
#include "kernel/kirq.h"
#include "kernel/kshared.h"
#include "loader/first_int1.h"

uint8_t XDATA first_int1_look;
uint8_t XDATA first_int0_look;
uint8_t XDATA first_int1_way;

/* INT1 count of one pass that no host makes; a command is two interrupts and 0.3 ms long */
#define STORM_PASS 64u

static uint16_t XDATA int1_seen;

/* level mode (IT0 = IT1 = 0, the reset): the flag of the core follows the line */
static bool int_low(uint8_t flag)
{
	hal_delay_5us(1u); /* the line and the core's sample of it settle */
	return (TCON & flag) != 0u;
}

static void int1_see(uint8_t step)
{
	if (int_low(SFR_TCON_IE1_MASK))
		first_int1_look |= step;
}

static void int0_see(uint8_t step)
{
	if (int_low(SFR_TCON_IE0_MASK))
		first_int0_look |= step;
}

/* clear the clock activity and EDID read flags of every channel */
static void edid_flags_clear(void)
{
	reg_ack_rb(DDC_VGA_EDID_IRQ);
	reg_ack_rb(DDC_CH0_EDID_IRQ);
	reg_ack_rb(DDC_CH1_EDID_IRQ);
	reg_ack_rb(DDC_CH2_EDID_IRQ);
#if DBGSLAVE_ROUND
	reg_ack_rb(DDC_CH3_EDID_IRQ);
#endif
}

static void int1_look(void)
{
	uint8_t nack;

	reg_wr_byte(MCU_IRQ_ROUTE, MCU_IRQ_ROUTE_WDT_IRQ_PRI_INT2);
	int1_see(I1_NO_DDC);
	reg_wr_byte(MCU_IRQ_ROUTE, MCU_IRQ_ROUTE_DDC_IRQ_PRI_INT1 | MCU_IRQ_ROUTE_WDT_IRQ_PRI_INT2);

	reg_wr_byte(MCU_EXT_INT1_CTRL, MCU_EXT_INT1_CTRL_EN_ON | MCU_EXT_INT1_CTRL_STATUS_CLEAR);
	int1_see(I1_FLAG_CLR);
	reg_wr_byte(MCU_EXT_INT1_CTRL, REG_FIELDS_OFF);
	int1_see(I1_LINE_OFF);
	/* does a DDC interrupt reach the core with the line off? the buffer is empty: ask for that
	 */
	reg_set(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_DDC_BUF_EMPTY_EN_MASK);
	int1_see(I1_OFF_BUF);
	reg_clr(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_DDC_BUF_EMPTY_EN_MASK);
	/* a second source, its flag is up after a reset; the flags are not cleared by this write */
	nack = reg_rd(DDC_CH1_EDID_IRQ_REG) & DDC_CH1_EDID_IRQ_FORCE_NACK_MASK;
	reg_wr(DDC_CH1_EDID_IRQ_REG, nack | DDC_CH1_EDID_IRQ_SCL_IRQ_EN_MASK);
	int1_see(I1_OFF_SCL);
	reg_wr(DDC_CH1_EDID_IRQ_REG, nack);

	reg_wr_byte(MCU_EXT_INT1_CTRL, MCU_EXT_INT1_CTRL_EN_ON);
	edid_flags_clear();
	int1_see(I1_EDID_CLR);
}

static void int0_look(void)
{
	int0_see(I0_AS_SET);
	reg_wr_byte(MCU_EXT_INT0_CTRL, MCU_EXT_INT0_CTRL_EN_ON | MCU_EXT_INT0_CTRL_STATUS_CLEAR);
	int0_see(I0_FLAG_CLR);
	reg_wr_byte(MCU_EXT_INT0_CTRL, REG_FIELDS_OFF);
	int0_see(I0_LINE_OFF);
	reg_wr_byte(MCU_EXT_INT0_CTRL, MCU_EXT_INT0_CTRL_EN_ON);
}

static uint8_t int1_choose(uint8_t look)
{
	if ((look & I1_AS_SET) == 0u)
		return I1_WAY_NONE;
	if ((look & I1_FLAG_CLR) == 0u)
		return I1_WAY_FLAG;
	/* off only when a DDC interrupt was seen to come through: else the slave would be mute */
	if ((look & I1_LINE_OFF) == 0u && (look & (I1_OFF_BUF | I1_OFF_SCL)) != 0u)
		return I1_WAY_OFF;
	if ((look & I1_EDID_CLR) == 0u)
		return I1_WAY_EDID;
	return I1_WAY_POLL;
}

void first_int1_check(void)
{
	k_int1_off();
	/* the slave off the bus and silent, the park order of dbgslave_init() */
	reg_wr_byte(DDC_DBG_IRQ_EN, REG_FIELDS_OFF);
	reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_PARK);

	int1_see(I1_AS_SET);
	if (first_int1_look != 0u) { /* a quiet line: no source is touched */
		int1_look();
		int0_look();
	}
	first_int1_way = int1_choose(first_int1_look);
	if (first_int1_way == I1_WAY_OFF)
		reg_wr_byte(MCU_EXT_INT1_CTRL, REG_FIELDS_OFF);

	/* connect again, the address last (rule R4) */
	reg_wr(DDC_DBG_STATUS_REG, REG_FIELDS_OFF);
	reg_wr(DDC_DBG_BUF_CTRL_REG,
	       DDC_DBG_BUF_CTRL_AUTO_RST_BUF_ON | DDC_DBG_BUF_CTRL_RST_DATA_BUF_ON);
	reg_wr(DDC_DBG_IRQ_EN_REG, DDC_DBG_IRQ_EN_STOPI_EN_ON | DDC_DBG_IRQ_EN_SUBI_EN_ON);
	k_int1_on();
	reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_DEBUG);
	first_int1_rest();
}

void first_int1_on(void)
{
	if (first_int1_way != I1_WAY_POLL)
		k_int1_on();
}

void first_int1_rest(void)
{
	if (first_int1_way == I1_WAY_POLL)
		k_int1_off();
}

void first_int1_pass(void)
{
	uint16_t n;

	if (first_int1_way == I1_WAY_EDID)
		edid_flags_clear();

	k_int1_off();
	n = U16(st_blk[ST_INT1], st_blk[ST_INT1 + 1u]);
	first_int1_on();
	/* held only later, or again: no host gets this many commands into one pass */
	if ((uint16_t)(n - int1_seen) > STORM_PASS)
		first_int1_way = I1_WAY_POLL;
	int1_seen = n;
}

void first_int1_serve(void)
{
	if (first_int1_way != I1_WAY_POLL)
		return;
	k_int1_off();
	if ((reg_rd(DDC_DBG_STATUS_REG) &
	     (DDC_DBG_STATUS_SUB_I_MASK | DDC_DBG_STATUS_STOP_I_MASK)) == 0u)
		return;
	k_int1_on();
	/* the core takes the interrupt an instruction after the enable: in this read */
	(void)reg_rd(DDC_DBG_STATUS_REG);
	k_int1_off();
}
