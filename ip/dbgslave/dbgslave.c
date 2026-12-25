// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Debug slave 0x35 set-up, phase 05 (spec/seq/debug_slave.tsv, spec/debug_slave_park.md). The
 * slave shares the HDMI DDC pins with the EDID slave of ip/ddc but is its own block: the debug
 * protocol (spec/debug_slave.md) and its interrupt line (INT1). Main context, at boot only.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/dbgslave/dbgslave.h"
#include "board.h"

/* the external interrupt lines; the DDC interrupts reach the core with them off
 */
#define INT1_LINE (BOARD_EXT_INT_LINES != 0u ? MCU_EXT_INT1_CTRL_EN_ON : REG_FIELDS_OFF)
#define INT0_LINE (BOARD_EXT_INT_LINES != 0u ? MCU_EXT_INT0_CTRL_EN_ON : REG_FIELDS_OFF)

/*
 * Park first with the park order of every path (FF28, FF23 = 0x7F, FF22), configure with the
 * address parked, connect with the address last (rule R4): FF22 alone does not take the slave off
 * DDC1 (spec/debug_slave_park.md, OF-PARK). The sequence is spec/seq/debug_slave.tsv.
 */
void dbgslave_init(void)
{
	/* slave interrupts off (a warm restart may find them on) */
	reg_wr_byte(DDC_DBG_IRQ_EN, REG_FIELDS_OFF);
	/* address parked at 0x7F while the slave is configured */
	reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_PARK);
	/* slave events off DDC1, after the address is parked */
	reg_wr(DDC_DBG_CH_SEL_REG, DDC_DBG_CH_SEL_CH_SEL_ADC);
	/* second slave parked at 0x1E, reserved bit 0 = 1 */
	reg_wr_byte(DDC_DBG2_ADDR, DDC_DBG2_ADDR_IIC_1_SET_SLAVE_PARKED);
	/* on no channel */
	reg_wr_byte(DDC_DBG2_CHANNEL, DDC_DBG2_CHANNEL_IIC_1_CH_SEL_NONE);
	reg_wr_byte(DDC_DBG2_IRQ_EN, REG_FIELDS_OFF); /* second slave interrupts off */
	/* auto reset on host write, host writes */
	reg_wr_byte(DDC_DBG_BUF_CTRL, DDC_DBG_BUF_CTRL_AUTO_RST_BUF_ON);
	/* clear flags (w0c: 0 clears every flag; the RO bits ignore the write) */
	reg_wr(DDC_DBG_STATUS_REG, REG_FIELDS_OFF);
	reg_wr_byte(DDC_DBG_DATA_OUT, REG_FIELDS_OFF); /* output data 0 */
	reg_wr_byte(DDC_DBG_STATUS2, REG_FIELDS_OFF);  /* status 2 cleared */
	/* reset the buffer */
	reg_wr(DDC_DBG_BUF_CTRL_REG,
	       DDC_DBG_BUF_CTRL_AUTO_RST_BUF_ON | DDC_DBG_BUF_CTRL_RST_DATA_BUF_ON);
	reg_wr_byte(DDC_DBG_CH_CTRL, REG_FIELDS_OFF); /* channel control off */
	/* STOP_I, SUB_I */
	reg_wr(DDC_DBG_IRQ_EN_REG, DDC_DBG_IRQ_EN_STOPI_EN_ON | DDC_DBG_IRQ_EN_SUBI_EN_ON);
	/* INT1 / INT0 lines low active, level; on, unless the board holds them low */
	reg_wr_byte(MCU_EXT_INT1_CTRL, INT1_LINE);
	reg_wr_byte(MCU_EXT_INT0_CTRL, INT0_LINE);
	/* DDC class -> INT1, watchdog -> INT2 */
	reg_wr_byte(MCU_IRQ_ROUTE, MCU_IRQ_ROUTE_DDC_IRQ_PRI_INT1 | MCU_IRQ_ROUTE_WDT_IRQ_PRI_INT2);
	IE = SFR_IE_EA_MASK | SFR_IE_ET2_MASK | SFR_IE_EX1_MASK; /* EA + Timer2 + INT1 */
	/* slave events from the HDMI DDC; the address is still parked */
	reg_wr(DDC_DBG_CH_SEL_REG, DDC_DBG_CH_SEL_CH_SEL_DDC1);
	/* 0x35, the last step (rule R4): the slave answers from here */
	reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_DEBUG);
}
