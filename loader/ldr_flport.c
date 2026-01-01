// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The flash primitives of the bank 0 programs (loader/ldr_fl.h): the write window, the status
 * polls and the sector erase, in the register order of the flash engine (ip/flash/flash.c:
 * FL.WINDOW, FL.WEL; bench-proven m3-3q / m3-3s). Linked by the loader (under its lib/upd
 * interface, loader/ldr_flash.c) and by the key move tool (loader/km_main.c); each checks the
 * address before it calls here. The functions stay apart from ip/flash/flash.c: that one is
 * banked code of the image (code bank 6, its range read by the emulator's rule R1.FLASH), these
 * are unbanked code of their own links.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/wdt.h"
#include "lib/records.h"
#include "flash_layout.h"
#include "flash_pin.h"
#include "loader/ldr_fl.h"

/*
 * status polls of one erase or program, outer x inner: 64 x 60000 RDSR instructions, each
 * several SPI clocks, far above the longest erase (FLASH_ERASE_MAX_MS); the watchdog is kicked
 * once per outer round
 */
#define BUSY_OUTER 64u
#define BUSY_INNER 60000u

static bool XDATA win_open; /* the write window is open */

/* start a short instruction; with @wait, poll its go bit until it clears */
static uint8_t fl_cmd(uint8_t ctl, uint8_t op, bool wait)
{
	uint8_t i;

	reg_wr(MCU_FLASH_CMD_REG, ctl);
	reg_wr(MCU_FLASH_OPCODE_REG, op);
	reg_wr(MCU_FLASH_CMD_REG, (uint8_t)(ctl | MCU_FLASH_CMD_GO_START));
	if (!wait)
		return E_OK;
	for (i = 0u; i < FL_CMD_POLLS; i++)
		if (reg_ftest(MCU_FLASH_CMD_GO) == 0u)
			return E_OK;
	return E_FLASH;
}

/* one status register: the byte, or 0xFF when the instruction did not finish */
static uint8_t fl_rdsr(uint8_t op)
{
	if (fl_cmd(FL_C_RDSR, op, true) != E_OK)
		return REG_FIELDS_ON;
	return reg_rd(MCU_FLASH_RDATA_REG);
}

static void fl_addr(uint32_t a)
{
	reg_wr(MCU_FLASH_ADDR_HI_REG, HI8_24(a));
	reg_wr(MCU_FLASH_ADDR_MID_REG, HI8((uint16_t)a));
	reg_wr(MCU_FLASH_ADDR_LO_REG, LO8(a));
}

/*
 * Volatile status write (EWSR pre-opcode, never a WREN: FL.WINDOW), polled to idle and read back.
 * FL.SR2: status 2 goes back as the part has it, only CMP = 0; a part that did not take the two
 * bytes gets status 1 alone
 */
static uint8_t fl_wrsr(uint8_t sr1)
{
	uint8_t i;
	uint8_t ctl = FL_C_WRSR_V;
	uint8_t sr2 = fl_rdsr(MCU_FLASH_OPCODE_OP_RDSR2);

	if (sr2 == REG_FIELDS_ON) /* not read: what would go back into it is not known */
		return E_FLASH;
	sr2 &= (uint8_t)~FL_SR2_CMP;
	for (;;) {
		reg_wr_byte(MCU_FLASH_EWSR_OP, MCU_FLASH_EWSR_OP_OP_EWSR);
		reg_wr(MCU_FLASH_ADDR_HI_REG, sr1);
		reg_wr(MCU_FLASH_ADDR_MID_REG, sr2);
		if (fl_cmd(ctl, MCU_FLASH_OPCODE_OP_WRSR, true) != E_OK)
			return E_FLASH;
		for (i = 0u; i < FL_OPEN_POLLS; i++)
			if ((fl_rdsr(MCU_FLASH_OPCODE_OP_RDSR) & FL_SR1_WIP) == 0u)
				break;
		if (((fl_rdsr(MCU_FLASH_OPCODE_OP_RDSR) ^ sr1) & (FL_SR1_CHECK | FL_SR1_WIP)) == 0u)
			break;
		if (ctl == FL_C_WRSR_1)
			return E_FLASH;
		ctl = FL_C_WRSR_1;
	}
	if (((fl_rdsr(MCU_FLASH_OPCODE_OP_RDSR2) ^ sr2) & FL_SR2_CHECK) != 0u)
		return E_FLASH;
	return E_OK;
}

uint8_t ldr_fl_idle(void)
{
	uint8_t o;
	uint16_t i;

	for (o = 0u; o < BUSY_OUTER; o++) {
		wdt_kick();
		for (i = 0u; i < BUSY_INNER; i++)
			if (reg_ftest(MCU_FLASH_CMD_GO) == 0u &&
			    (fl_rdsr(MCU_FLASH_OPCODE_OP_RDSR) & FL_SR1_WIP) == 0u)
				return E_OK;
	}
	return E_FLASH;
}

/* open the write window once: /WP high, the unlock status, read back (FL.WINDOW) */
static uint8_t fl_open(void)
{
	if (win_open)
		return E_OK;
	flash_wp_open();
	win_open = true;
	if (fl_wrsr(LDR_FL_UNLOCK_SR1) != E_OK) {
		ldr_fl_close();
		return E_FLASH;
	}
	return E_OK;
}

uint8_t ldr_fl_ready(void)
{
	if (fl_open() != E_OK)
		return E_FLASH;
	return ldr_fl_idle();
}

void ldr_fl_init(void)
{
	flash_wp_init();
}

void ldr_fl_close(void)
{
	if (!win_open)
		return;
	(void)ldr_fl_idle();
	(void)fl_wrsr(FLASH_LOCK_SR1);
	(void)fl_cmd(FL_C_WRITE, MCU_FLASH_OPCODE_OP_WRDI, true);
	(void)fl_rdsr(MCU_FLASH_OPCODE_OP_RDSR); /* the type back to a read */
	flash_wp_close();
	win_open = false;
}

uint8_t ldr_fl_erase(uint32_t a)
{
	if (ldr_fl_ready() != E_OK)
		return E_FLASH;
	if (fl_cmd(FL_C_WRITE, MCU_FLASH_OPCODE_OP_WREN, true) != E_OK)
		return E_FLASH;
	fl_addr(a);
	/* the go bit stays set while the sector erases (FL.STALL): ldr_fl_idle() waits for it */
	(void)fl_cmd(FL_C_ERASE, MCU_FLASH_OPCODE_OP_SECTOR_ERASE, false);
	return ldr_fl_idle();
}
