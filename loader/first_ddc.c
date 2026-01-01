// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DDC side of a first image (spec/first.md). Which DDC channel the HDMI connector of a new board
 * uses is not known before the first image runs, and an image on the wrong channel is mute. On a
 * chip with DDC0 to DDC3 the EDID is therefore served on all four, and the one debug slave goes
 * round them until a host talks to it. The code 0 of the channel select is no stop of the round:
 * with it the slave stays on the channel before, and the clock line of the wrong
 * one would be held.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/dbgslave/dbgslave_ch.h"
#include "kernel/kirq.h"
#include "kernel/kshared.h"
#include "board.h"
#include "loader/first_ddc.h"
#include "loader/first_int1.h"

#if DBGSLAVE_ROUND

/* w0c of the flag "address matched", as IIC_STATUS_W0C of kernel/isr_exint1.c */
#define SLV_I_W0C                                                            \
	((uint8_t)(DDC_DBG_STATUS_FIXED | DDC_DBG_STATUS_DDC_128VS0_I_MASK | \
		   DDC_DBG_STATUS_STOP_I_MASK | DDC_DBG_STATUS_SUB_I_MASK))
/* passes in a row that this flag may hold the slave, should it never clear */
#define CALLED_MAX 3u

volatile uint8_t XDATA dbgslave_ch;
static uint8_t XDATA called;

/* write the board's EDID table to a DDC RAM and read it back; true: equal */
static bool edid_load(volatile uint8_t XDATA *ram)
{
	uint8_t i = 0u;
	bool ok = true;

	do {
		ram[i] = board_edid[i];
		i++;
	} while (i != 0u);
	do {
		if (ram[i] != board_edid[i])
			ok = false;
		i++;
	} while (i != 0u);
	return ok;
}

static bool edid_load_retry(uint16_t ram)
{
	return edid_load((volatile uint8_t XDATA *)ram) || edid_load((volatile uint8_t XDATA *)ram);
}

uint8_t first_ddc_init(void)
{
	uint8_t bad = 0u;

	/* dbgslave_init() connects the slave on this channel */
	dbgslave_ch = DDC_DBG_CH_SEL_CH_SEL_DDC1;
	/* DDC3 as ddc_isp_edid_init() sets up the others: programming slave on, EDID not served */
	reg_wr(DDC_CH3_CTRL2_REG, DDC_CH3_CTRL2_ISP_EN_ON | DDC_CH3_CTRL2_DDCCI_EN_ON);
	reg_wr_byte(DDC_CH3_EDID_EN, DDC_CH3_EDID_EN_DBN_EN_ON);
	reg_wr_byte(DDC_CH3_BUS_CFG, DDC_CH3_BUS_CFG_DBN_CLK_SEL_XTAL_DIV2 |
					     DDC_CH3_BUS_CFG_STOP_DBN_SEL_STAGES_3 |
					     DDC_CH3_BUS_CFG_DDC2_ON);
	reg_wr_byte(DDC_CH3_EDID_IRQ, DDC_CH3_EDID_IRQ_FORCE_NACK_ON);

	/* served, then the NACK released: the order of ddc_isp_edid_init() */
	if (edid_load_retry(DDC_RAM0_REG)) {
		reg_wr_byte(DDC_CH0_EDID_EN,
			    DDC_CH0_EDID_EN_DBN_EN_ON | DDC_CH0_EDID_EN_DDC_EN_SERVED);
		reg_wr_byte(DDC_CH0_EDID_IRQ, REG_FIELDS_OFF);
	} else {
		bad |= (uint8_t)(1u << DDC_DBG_CH_SEL_CH_SEL_DDC0);
	}
	if (edid_load_retry(DDC_RAM2_REG)) {
		reg_wr_byte(DDC_CH2_EDID_EN,
			    DDC_CH2_EDID_EN_DBN_EN_ON | DDC_CH2_EDID_EN_DDC_EN_SERVED);
		reg_wr_byte(DDC_CH2_EDID_IRQ, REG_FIELDS_OFF);
	} else {
		bad |= (uint8_t)(1u << DDC_DBG_CH_SEL_CH_SEL_DDC2);
	}
	if (edid_load_retry(DDC_RAM3_REG)) {
		reg_wr_byte(DDC_CH3_EDID_EN,
			    DDC_CH3_EDID_EN_DBN_EN_ON | DDC_CH3_EDID_EN_DDC_EN_SERVED);
		reg_wr_byte(DDC_CH3_EDID_IRQ, REG_FIELDS_OFF);
	} else {
		bad |= (uint8_t)(1u << DDC_DBG_CH_SEL_CH_SEL_DDC3);
	}
	return bad;
}

bool first_ddc_next(void)
{
	bool moved = false;
	uint8_t st;

	k_int1_off();
	st = reg_rd(DDC_DBG_STATUS_REG);
	if (k_dbg_open || (st & (DDC_DBG_STATUS_SUB_I_MASK | DDC_DBG_STATUS_STOP_I_MASK)) != 0u) {
		/* a command is under way */
	} else if ((st & DDC_DBG_STATUS_SLV_I_MASK) != 0u && called < CALLED_MAX) {
		/*
		 * a host called the address since the last look: its command may follow, and would
		 * be served with the slave on the next channel, which then stays the wrong one
		 */
		called++;
		reg_wr(DDC_DBG_STATUS_REG, SLV_I_W0C);
	} else {
		called = 0u;
		/* rule R4: the address parked while the channel changes, the address last */
		reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_PARK);
		if (dbgslave_ch == DDC_DBG_CH_SEL_CH_SEL_DDC3)
			dbgslave_ch = DDC_DBG_CH_SEL_CH_SEL_DDC0;
		else
			dbgslave_ch++;
		reg_wr(DDC_DBG_CH_SEL_REG, dbgslave_ch);
		/* bytes of a cut command are no arguments of the next one */
		reg_wr(DDC_DBG_BUF_CTRL_REG,
		       DDC_DBG_BUF_CTRL_AUTO_RST_BUF_ON | DDC_DBG_BUF_CTRL_RST_DATA_BUF_ON);
		moved = true;
	}
	k_int1_on(); /* before the address: a slave that answers has its interrupt (rule R4) */
	if (moved)
		reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_DEBUG);
	first_int1_rest();
	return moved;
}

uint8_t first_ddc_ch(void)
{
	return dbgslave_ch;
}

#else

uint8_t first_ddc_init(void)
{
	return 0u;
}

bool first_ddc_next(void)
{
	return false;
}

uint8_t first_ddc_ch(void)
{
	return DDC_DBG_CH_SEL_CH_SEL_DDC1;
}

#endif
