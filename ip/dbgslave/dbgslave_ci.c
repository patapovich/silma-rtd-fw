// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DDC/CI 0x37 on slave 0 by turns with the debug protocol (ip/dbgslave/dbgslave_ci.h,
 * spec/ddcci/README.md "Which slave"). The switch verbs run from main context and never inside a
 * transfer; in mode CI the slave interrupts stay off (FF28 = 0), so the INT1 handler, which serves
 * the debug protocol only, never runs for a DDC/CI byte and this file owns the flags and the
 * buffer. code bank 6.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/kshared.h"
#include "lib/records.h"
#include "ip/dbgslave/dbgslave_ci.h"

/*
 * w0c clear of one status flag: 0 into it, 1 into the other clearable flags (no effect), the
 * register's FIXED value into its reserved / read-only bits (kernel/isr_exint1.c)
 */
#define STATUS_W0C(flag)                                                                   \
	reg_wr(DDC_DBG_STATUS_REG,                                                         \
	       (uint8_t)(DDC_DBG_STATUS_FIXED |                                            \
			 ((DDC_DBG_STATUS_DDC_128VS0_I_MASK | DDC_DBG_STATUS_STOP_I_MASK | \
			   DDC_DBG_STATUS_SUB_I_MASK | DDC_DBG_STATUS_SLV_I_MASK) &        \
			  (uint8_t)~(flag))))
/* AND mask clearing the over/underflow flags (w0c), keeping the rest */
#define ST2_KEEP ((uint8_t)~(DDC_DBG_STATUS2_IIC_BUF_OV_MASK | DDC_DBG_STATUS2_IIC_BUF_UN_MASK))

static bool XDATA have; /* a first byte came: the write's rest waits for STOP */
static bool XDATA rd;   /* a write was taken; the STOP of the host read after it is not seen yet */
static bool XDATA late; /* the last poll cleared a STOP that may be this write's own */
static bool XDATA used; /* a DDC/CI host wrote or read in this CI turn: the buffer holds its bytes
			 */
uint8_t XDATA dbgslave_ci_sub;
uint8_t XDATA dbgslave_ci_buf[DBGSLAVE_CI_DEPTH];

/*
 * flags and the poll state cleared. The buffer is not touched: a 0x35 reply loaded before a CI
 * turn with no DDC/CI traffic is still there for the host's read after it
 */
static void flags_clear(void)
{
	reg_wr(DDC_DBG_STATUS_REG, REG_FIELDS_OFF); /* w0c: 0 clears every flag */
	reg_wr_byte(DDC_DBG_STATUS2, REG_FIELDS_OFF);
	have = false;
	rd = false;
	late = false;
}

uint8_t dbgslave_to_ci(void) BANKED
{
	/*
	 * a C5 05 pause parks the address (DEBUG): the pause owns the slave until its connect
	 * writes 0x35 again (spec/ddcci/README.md "C5 05 pause")
	 */
	if (reg_rd(DDC_DBG_ADDR_REG) != DDC_DBG_ADDR_IIC_ADDR_DEBUG)
		return E_BUSY;
	/*
	 * no INT1 entry for the slave from here: the 8051 takes an entry that was already asserted
	 * right after this write, before the checks below
	 */
	reg_wr_byte(DDC_DBG_IRQ_EN, REG_FIELDS_OFF);
	/*
	 * a 0x35 command between its command byte and its STOP, a command the handler queued for
	 * main (a C5 05 would park the slave while CI is in force), or a command byte or STOP that
	 * came after the write above (its entry waits for FF28): DBG stays, the pending flags enter
	 * INT1 as soon as FF28 is back
	 */
	if (k_dbg_open || k_dbg_req != 0u ||
	    (reg_rd(DDC_DBG_STATUS_REG) &
	     (DDC_DBG_STATUS_SUB_I_MASK | DDC_DBG_STATUS_STOP_I_MASK)) != 0u) {
		reg_wr(DDC_DBG_IRQ_EN_REG, DDC_DBG_IRQ_EN_STOPI_EN_ON | DDC_DBG_IRQ_EN_SUBI_EN_ON);
		return E_BUSY;
	}
	flags_clear();
	used = false;
	/*
	 * 0x37, the last write: the slave answers DDC/CI from here (FF22 stays DDC1); the auto
	 * reset of phase 05 (FF2A) empties the buffer at the first DDC/CI host write
	 */
	reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_DDCCI);
	return E_OK;
}

void dbgslave_to_dbg(void) BANKED
{
	flags_clear();
	/* DDC/CI bytes in the buffer: reset it, auto reset on a new host write, the host writes */
	if (used)
		reg_wr(DDC_DBG_BUF_CTRL_REG,
		       DDC_DBG_BUF_CTRL_AUTO_RST_BUF_ON | DDC_DBG_BUF_CTRL_RST_DATA_BUF_ON);
	/* the debug protocol's interrupt sources STOP_I, SUB_I (spec/seq/debug_slave.tsv) */
	reg_wr(DDC_DBG_IRQ_EN_REG, DDC_DBG_IRQ_EN_STOPI_EN_ON | DDC_DBG_IRQ_EN_SUBI_EN_ON);
	/* 0x35, the last write (rule R4): the debug protocol answers from here */
	reg_wr(DDC_DBG_ADDR_REG, DDC_DBG_ADDR_IIC_ADDR_DEBUG);
}

bool dbgslave_edid_read(void) BANKED
{
	uint8_t st = reg_rd(DDC_CH1_EDID_IRQ_REG);

	/* a NACK that phase 04 left on (a bad EDID copy) stays: the write below would end it */
	if ((st & DDC_CH1_EDID_IRQ_RD_ST_MASK) == 0u ||
	    (st & DDC_CH1_EDID_IRQ_FORCE_NACK_MASK) != 0u)
		return false;
	/* write 1 to clear; every other bit 0 as phase 04 leaves it: served, no interrupt */
	reg_wr_byte(DDC_CH1_EDID_IRQ, DDC_CH1_EDID_IRQ_RD_ST_MASK);
	/* still set (a new read, or a flag that does not clear): no news until it clears once */
	return (reg_rd(DDC_CH1_EDID_IRQ_REG) & DDC_CH1_EDID_IRQ_RD_ST_MASK) == 0u;
}

bool dbgslave_bus_seen(void) BANKED
{
	uint8_t st = reg_rd(DDC_CH1_EDID_IRQ_REG);

	/* as in dbgslave_edid_read(): the write below would end a NACK that phase 04 left on */
	if ((st & DDC_CH1_EDID_IRQ_SCL_IRQ_ST_MASK) == 0u ||
	    (st & DDC_CH1_EDID_IRQ_FORCE_NACK_MASK) != 0u)
		return false;
	/* write 1 to clear; a 0 leaves the EDID read flag as it is */
	reg_wr_byte(DDC_CH1_EDID_IRQ, DDC_CH1_EDID_IRQ_SCL_IRQ_ST_MASK);
	return true;
}

uint8_t dbgslave_ci_poll(void) BANKED
{
	uint8_t st;
	uint8_t n;

	/*
	 * overflow and underflow are cleared each pass and not used: a host that reads more than
	 * the reply (common for DDC/CI hosts) raises the underflow; a write longer than the
	 * buffer is caught by its length byte (mccs_parse) or by the read loop below
	 */
	reg_wr(DDC_DBG_STATUS2_REG, reg_rd(DDC_DBG_STATUS2_REG) & ST2_KEEP);
	st = reg_rd(DDC_DBG_STATUS_REG);
	if ((st & DDC_DBG_STATUS_SUB_I_MASK) != 0u) {
		dbgslave_ci_sub = reg_rd(DDC_DBG_SUB_IN_REG);
		have = true;
		used = true;
		STATUS_W0C(DDC_DBG_STATUS_SUB_I_MASK);
		reg_clr(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_DATA_BUF_WEN_MASK);
		if (late) {
			/* a new write after the cleared STOP: a STOP set from now on is its own */
			late = false;
		} else if ((st & DDC_DBG_STATUS_STOP_I_MASK) != 0u) {
			/*
			 * one STOP flag for every transfer: this STOP may be that of a read or a
			 * write before this one, with the write still coming (spec/ddcci/README.md
			 * "stale STOP"; E3.3 2026-12-15 and 2026-12-20); the next poll
			 * takes the write
			 */
			STATUS_W0C(DDC_DBG_STATUS_STOP_I_MASK);
			rd = false;
			late = true;
			return DBGSLAVE_CI_AGAIN;
		}
	}
	if ((st & DDC_DBG_STATUS_STOP_I_MASK) != 0u) {
		STATUS_W0C(DDC_DBG_STATUS_STOP_I_MASK);
		used = true;
	} else if (!late) {
		return have ? DBGSLAVE_CI_AGAIN : 0u; /* a write began: its STOP is still to come */
	}
	late = false; /* a new STOP, or none: the cleared one was the write's own */
	if (!have) {
		/*
		 * the end of a host read. One with no write before it in this turn is not DDC/CI
		 * traffic: a 0x35 reply read already on the bus at the switch ends here (its STOP
		 * comes after the address changed)
		 */
		if (!rd)
			return 0u;
		rd = false;
		return DBGSLAVE_CI_READ;
	}
	have = false;
	rd = true;
	for (n = 0u; n < DBGSLAVE_CI_DEPTH; n++) {
		if ((reg_rd(DDC_DBG_STATUS2_REG) & DDC_DBG_STATUS2_IIC_BUF_EMPTY_MASK) != 0u)
			return n;
		dbgslave_ci_buf[n] = reg_rd(DDC_DBG_DATA_IN_REG);
	}
	if ((reg_rd(DDC_DBG_STATUS2_REG) & DDC_DBG_STATUS2_IIC_BUF_EMPTY_MASK) == 0u) {
		reg_set(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_RST_DATA_BUF_ON);
		return DBGSLAVE_CI_DEPTH + 1u;
	}
	return n;
}

void dbgslave_ci_reply(const uint8_t XDATA *buf, uint8_t n) BANKED
{
	uint8_t i;

	/* reset the buffer, the MCU writes it, then the host may read it (kernel/isr_exint1.c) */
	reg_set(DDC_DBG_BUF_CTRL_REG,
		DDC_DBG_BUF_CTRL_RST_DATA_BUF_ON | DDC_DBG_BUF_CTRL_DATA_BUF_WEN_MCU);
	for (i = 0u; i < n; i++) {
		if ((reg_rd(DDC_DBG_STATUS2_REG) & DDC_DBG_STATUS2_IIC_BUF_FULL_MASK) != 0u)
			break;
		reg_wr(DDC_DBG_DATA_OUT_REG, buf[i]);
	}
	reg_clr(DDC_DBG_BUF_CTRL_REG, DDC_DBG_BUF_CTRL_DATA_BUF_WEN_MASK);
}
