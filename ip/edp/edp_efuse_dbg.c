// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DEBUG eFuse dump (C5 4C t a, spec/edp/efuse_dump.md, BL-159): the efuse read of
 * spec/seq/dptx_init.tsv steps 25-32 with a chosen address type and start address, all 16 data
 * bytes copied out for the bench. Read only: the program enable is written 0 by the same
 * read-modify-writes as the boot read (rule M1A.EFUSE.PROG), the lock code P24_A0 and
 * P24_A4..P24_B5 are never written (M1A.EFUSE.LOCK, M1A.EFUSE.ADDR). DEBUG builds link it in
 * code bank 5 (spec/build/modules.tsv); release, LAB and DP builds do not. Main context only; calls
 * only the common area (hal/reg.c, hal/delay.c).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/delay.h"
#include "ip/edp/aux.h"
#include "ip/edp/edp.h"
#include "ip/edp/edp_int.h"
#include "kernel/k.h"

uint8_t XDATA edptx_efuse_win[EDPTX_EFUSE_WIN_LEN];

/**
 * efuse_win_fill() - copy the data window and the read status into edptx_efuse_win
 * @err: E_OK (the read finished: the 16 data bytes) or AUX_REPLY_TIMEOUT (16 zero bytes)
 *
 * The indexed window writes stay out of edptx_efuse_dump(), which writes the never-write
 * efuse registers (gate_neverwrite follows no computed address there). The sequence byte
 * steps last.
 *
 * Context: main only, from edptx_efuse_dump() (the same code bank).
 */
static void efuse_win_fill(uint8_t err)
{
	uint8_t i;

	for (i = 0u; i < EDPTX_EFUSE_DATA_LEN; i++)
		edptx_efuse_win[i] = (err == E_OK) ? reg_rd(SYS_EFUSE_DATA_REG + i) : 0u;
	edptx_efuse_win[EDPTX_EFUSE_WIN_ST] = err;
	edptx_efuse_win[EDPTX_EFUSE_WIN_SEQ]++;
}

/**
 * edptx_efuse_dump() - read 16 efuse bytes from a chosen address into edptx_efuse_win
 * @type1: 1 = address type 1 (the boot read's), 0 = address type 0
 * @addr: efuse start address (P24_A1), any value
 *
 * See spec/seq/dptx_init.tsv steps 25-32 (the boot read with the drive byte address) and
 * spec/edp/efuse_dump.md. The window gets the 16 data bytes (0 when the read did not finish), the
 * status (E_OK, or AUX_REPLY_TIMEOUT when no done came in 1 ms) and a new sequence byte last, so
 * a host that sees the sequence step reads a whole result.
 *
 * Context: main only (the debug service), DEBUG builds (not LAB, not DP); BANKED (code bank 5).
 */
void edptx_efuse_dump(uint8_t type1, uint8_t addr) BANKED
{
	uint8_t i;
	uint8_t err = AUX_REPLY_TIMEOUT;

	/* efuse clock on */
	reg_upd(SYS_EFUSE_CTRL_REG, SYS_EFUSE_CTRL_CLKOFF_MASK, SYS_EFUSE_CTRL_CLKOFF_RUN);
	/* the address type: each branch writes a constant (the gate proves the value) */
	if (type1 != 0u)
		reg_upd(SYS_EFUSE_TYPE_REG, SYS_EFUSE_TYPE_TYPE_MASK, SYS_EFUSE_TYPE_TYPE_TYPE1);
	else
		reg_upd(SYS_EFUSE_TYPE_REG, SYS_EFUSE_TYPE_TYPE_MASK, SYS_EFUSE_TYPE_TYPE_TYPE0);
	/* the start address (M1A.EFUSE.ADDR: any value only in this function) */
	reg_wr(SYS_EFUSE_ADDR_REG, addr);
	/* read, 16 bytes; program never */
	reg_upd(SYS_EFUSE_CTRL_REG,
		SYS_EFUSE_CTRL_PGM_MASK | SYS_EFUSE_CTRL_RD_MASK | SYS_EFUSE_CTRL_RDSEL_MASK,
		SYS_EFUSE_CTRL_PGM_OFF | SYS_EFUSE_CTRL_RD_START | SYS_EFUSE_CTRL_RDSEL_BYTES16);
	hal_delay_us(EFUSE_WAIT_US); /* then the done poll */
	for (i = 0u; i < EFUSE_POLLS; i++) {
		if ((reg_rd(SYS_EFUSE_CTRL_REG) & SYS_EFUSE_CTRL_RD_MASK) == 0u) {
			err = E_OK;
			break;
		}
		hal_delay_us(HAL_DELAY_STEP_US);
	}
	efuse_win_fill(err); /* the data while the clock still runs, as the boot read */
	/* address type 0 */
	reg_upd(SYS_EFUSE_TYPE_REG, SYS_EFUSE_TYPE_TYPE_MASK, SYS_EFUSE_TYPE_TYPE_TYPE0);
	/* efuse clock off */
	reg_upd(SYS_EFUSE_CTRL_REG, SYS_EFUSE_CTRL_CLKOFF_MASK, SYS_EFUSE_CTRL_CLKOFF_STOP);
}
