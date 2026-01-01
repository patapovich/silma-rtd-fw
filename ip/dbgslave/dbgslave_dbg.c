// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Debug slave park and connect (spec/debug_slave_park.md, C5 05 of spec/debug_slave.md). DEBUG
 * builds only (the release build does not link this file). The SCL hold (FF2E bit 0) is never set
 * while main runs (the INT1 handler releases it before it returns, INT2 never returns), so the park
 * needs no release of its own. With the slave interrupts off no INT1 entry touches the slave
 * registers, so main context may write its flags and buffer.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/dbgslave/dbgslave.h"

/**
 * dbgslave_park() - stop the debug slave from answering (spec/debug_slave_park.md)
 *
 * Interrupts off, the address moved to the park address, slave events off DDC1.
 * Context: main context, DEBUG builds.
 */
void dbgslave_park(void)
{
	reg_wr(DDC_DBG_IRQ_EN_REG, REG_FIELDS_OFF);             /* no slave interrupts */
	reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_PARK);   /* 0x35 gets no acknowledge */
	reg_wr(DDC_DBG_CH_SEL_REG, DDC_DBG_CH_SEL_CH_SEL_PARK); /* slave events off DDC1 */
}

/**
 * dbgslave_connect() - connect the parked debug slave again (spec/debug_slave_park.md)
 *
 * Flags and buffer cleared, interrupts on, channel, the address last (rule R4,
 * spec/debug_slave_park.md; the park and connect order holds on the board).
 * Context: main context with EA on, DEBUG builds.
 */
void dbgslave_connect(void)
{
	/* flags and buffer bytes a host may have sent */
	reg_wr(DDC_DBG_STATUS_REG, REG_FIELDS_OFF);
	reg_wr(DDC_DBG_BUF_CTRL_REG,
	       DDC_DBG_BUF_CTRL_AUTO_RST_BUF_ON | DDC_DBG_BUF_CTRL_RST_DATA_BUF_ON);
	/* STOP_I, SUB_I (EA is on in main context) */
	reg_wr(DDC_DBG_IRQ_EN_REG, DDC_DBG_IRQ_EN_STOPI_EN_ON | DDC_DBG_IRQ_EN_SUBI_EN_ON);
	/* slave events from DDC1 */
	reg_wr(DDC_DBG_CH_SEL_REG, DDC_DBG_CH_SEL_CH_SEL_DDC1);
	/* 0x35 answers from here */
	reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_DEBUG);
}
