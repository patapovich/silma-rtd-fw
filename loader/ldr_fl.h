/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The flash primitives of the bank 0 programs (loader/ldr_flport.c): the /WP pin, the write
 * window, the busy wait and the sector erase, in the register order of the image's flash engine
 * (ip/flash/flash.c: FL.WINDOW, FL.PORT, FL.WEL; instruction bytes from ip/flash/flash_cmd.h).
 * No allow check here: the loader's lib/upd interface (loader/ldr_flash.c) and the key move tool
 * (loader/km_main.c) each check the address before every call. The read port and the port
 * program are macros, so a caller can move one byte from the port into the port program with no
 * call in between (keys.md KM.CHIP: the byte stays in a CPU register).
 */
#ifndef SILMA_LOADER_LDR_FL_H
#define SILMA_LOADER_LDR_FL_H

#include "port/compiler.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/flash/flash_cmd.h"
#include "flash_layout.h"

/*
 * SR1 of the open write window. The loader keeps bank 0 protected (UP.L.BP); the key move tool
 * (make keymove sets SILMA_KEYMOVE) programs its progress sector in bank 0 (keys.md KM.ALLOW)
 */
#ifdef SILMA_KEYMOVE
#define LDR_FL_UNLOCK_SR1 FLASH_KEYMOVE_UNLOCK_SR1
#else
#define LDR_FL_UNLOCK_SR1 FLASH_LOADER_UNLOCK_SR1
#endif

/*
 * the read port at the address @hi @mid @lo (port on, then the address: the factory order); each
 * data read moves on by one
 */
#define LDR_FL_PORT_AT3(hi, mid, lo)                                                           \
	do {                                                                                   \
		reg_wr_byte(MCU_FLASH_PORT_CTRL,                                               \
			    MCU_FLASH_PORT_CTRL_FLASH_PORT_EN_ON | MCU_FLASH_PORT_CTRL_B1_ON); \
		reg_wr(MCU_FLASH_PORT_ADDR_HI_REG, (hi));                                      \
		reg_wr(MCU_FLASH_PORT_ADDR_MID_REG, (mid));                                    \
		reg_wr(MCU_FLASH_PORT_ADDR_LO_REG, (lo));                                      \
	} while (0)
#define LDR_FL_PORT_AT(a) LDR_FL_PORT_AT3(HI8_24(a), HI8((uint16_t)(a)), LO8(a))

/* the port off again */
#define LDR_FL_PORT_END() reg_wr_byte(MCU_FLASH_PORT_CTRL, MCU_FLASH_PORT_CTRL_B1_ON)

/* the next byte of the read port */
#define LDR_FL_PORT_RD() reg_rd(MCU_FLASH_PORT_DATA_REG)

/*
 * FL.PORT: the port program of the stock firmware, never the ISP engine (FF6F bit 5 stops the
 * running MCU, bench m3-3q): program opcode, write enable as the port's pre-opcode with the type
 * at 4 (no go bit); then the port on at the address and one data write per byte, each byte its
 * own program (the MCU stands still until it ends, FL.STALL); LDR_FL_PROG_END() puts the
 * pre-opcode back. Inside the open write window, the part idle (ldr_fl_ready())
 */
#define LDR_FL_PROG_BEGIN()                                                        \
	do {                                                                       \
		reg_wr_byte(MCU_FLASH_PROG_OP, MCU_FLASH_PROG_OP_OP_PAGE_PROGRAM); \
		reg_wr_byte(MCU_FLASH_EWSR_OP, MCU_FLASH_EWSR_OP_OP_WREN);         \
		reg_fwr_name(MCU_FLASH_CMD_TYPE, MCU_FLASH_CMD_TYPE_EWSR_WRITE);   \
	} while (0)
#define LDR_FL_PORT_WR(v) reg_wr(MCU_FLASH_PORT_DATA_REG, (v))
#define LDR_FL_PROG_END() reg_wr_byte(MCU_FLASH_EWSR_OP, MCU_FLASH_EWSR_OP_OP_EWSR)

/**
 * ldr_fl_init() - the flash /WP pin driven low (push-pull), as the image's pin init leaves it
 *
 * Context: bank 0 program, before the first flash write (the write window drives it high).
 */
void ldr_fl_init(void);

/**
 * ldr_fl_close() - close the write window if it is open (lock status, WRDI, /WP low)
 *
 * Context: bank 0 program, flash idle; before the hand-over, RECOVER or the tool's report.
 */
void ldr_fl_close(void);

/**
 * ldr_fl_ready() - open the write window once (/WP high, unlock status, read back) and wait idle
 *
 * Return: E_OK, or E_FLASH (the window stays closed, or the part stays busy).
 * Context: bank 0 program; the watchdog is kicked while it waits.
 */
uint8_t ldr_fl_ready(void);

/**
 * ldr_fl_idle() - wait until the part is idle (go bit clear, WIP clear)
 *
 * Return: E_OK, or E_FLASH after the poll bound.
 * Context: bank 0 program; the watchdog is kicked while it waits.
 */
uint8_t ldr_fl_idle(void);

/**
 * ldr_fl_erase() - erase the sector at @a (write enable, sector erase, wait idle); no allow check
 * @a: sector start
 *
 * Return: E_OK, or E_FLASH.
 * Context: bank 0 program, after the caller's allow check.
 */
uint8_t ldr_fl_erase(uint32_t a);

#endif /* SILMA_LOADER_LDR_FL_H */
