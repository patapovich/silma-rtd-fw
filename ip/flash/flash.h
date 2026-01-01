/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef SILMA_IP_FLASH_H
#define SILMA_IP_FLASH_H

/*
 * The flash engine: the MCU's own reads, programs and erases of the SPI flash
 * (spec/flash/README.md). Every program and erase address is checked against the board's allow list
 * first (FL.ALLOW; with the image's updater its scope when it is on, FL.UPD); a write needs
 * the write window (FL.WINDOW). The verbs start an operation and return; the caller polls
 * flash_busy() in later passes (L6). Reads are not limited (the read port changes nothing). code
 * bank 6 (Makefile BANK6_SRCS).
 */

#include <stdbool.h>
#include <stdint.h>
#include "port/compiler.h"

/**
 * flash_read() - read flash bytes through the read port
 * @addr: flash address (24 bits)
 * @dst: XDATA buffer
 * @n: bytes, 1-255, inside one allowed sector
 *
 * A range outside the allow list (FL.ALLOW: so never the HDCP key sector) reads as erased bytes
 * without a port access. Context: main context; BANKED: code bank 6.
 */
void flash_read(uint32_t addr, uint8_t XDATA *dst, uint8_t n) BANKED;

#ifdef SILMA_UPD
/**
 * flash_scope() - switch the allow list between the settings sectors and the update scope (FL.UPD)
 * @upd: true = the update scope of the image's updater: the staging slots and the boot record log
 *       of the board's update layout, for reads also the live image header's sector; never the
 *       settings sectors, a key place, bank 0 or the live slot's code. false = the settings sectors
 *
 * The updater (svc/svc_upd.c) sets it around each of its calls and clears it before it returns, in
 * the same main context pass. Context: main context; BANKED: code bank 6. Builds with SILMA_UPD
 * only.
 */
void flash_scope(bool upd) BANKED;
#endif

/**
 * flash_open() - open the write window: /WP high, the volatile status write of the board's unlock
 * value, read back (FL.WINDOW)
 *
 * Return: E_OK, E_FLASH when the status did not read back as written (the window is closed again),
 * E_ORDER when it is open already. Context: main context; BANKED: code bank 6.
 */
uint8_t flash_open(void) BANKED;

/**
 * flash_close() - close the write window: the volatile status write of the lock value, WRDI,
 * /WP low (FL.WINDOW); also when it is not open
 *
 * Call it when the flash is idle: a flash still busy ignores the lock write, and the unlocked
 * volatile status then lasts until the next power-on reloads the locked non-volatile copy (a busy
 * timeout of the caller is that case; /WP still goes low).
 *
 * Context: main context; BANKED: code bank 6.
 */
void flash_close(void) BANKED;

/**
 * flash_program() - start one program piece (FL.PIECE)
 * @addr: flash address of the first byte
 * @src: the bytes
 * @n: 1 to FLASH_PIECE_BYTES, inside one page and one allowed sector
 *
 * Through the flash port, one program per byte; the controller sends the write enable before each
 * and the MCU stands still while each byte programs (FL.PORT, FL.STALL). The caller checks
 * flash_busy(), then reads back with flash_verify() (FL.VERIFY).
 * Return: E_OK (programmed), E_ARG for a range outside the allow list or a piece that is too long
 * or crosses a page (nothing sent), E_ORDER without the window or with the flash busy.
 * Context: main context; BANKED: code bank 6.
 */
uint8_t flash_program(uint32_t addr, const uint8_t XDATA *src, uint8_t n) BANKED;

/**
 * flash_erase() - start the erase of one allowed 4 KB sector (WREN first, FL.WEL)
 * @addr: the sector's first address
 *
 * The MCU may stand still for the whole erase (FL.STALL, at most FLASH_ERASE_MAX_MS; FL.DOG).
 * Return: E_OK (started), E_ARG (not an allowed sector start; nothing sent), E_ORDER without the
 * window, E_FLASH when a command did not finish. Context: main context; BANKED: code bank 6.
 */
uint8_t flash_erase(uint32_t addr) BANKED;

/**
 * flash_status() - read one status register once (FL.BP.READ, DEBUG builds only)
 * @sr2: false = SR1 (RDSR 05h), true = SR2 (RDSR 35h)
 *
 * Return: the register, 0xFF when the instruction did not finish. Context: main context;
 * BANKED: code bank 6.
 */
uint8_t flash_status(bool sr2) BANKED;

/**
 * flash_busy() - read the status register once: a program or erase is still running
 *
 * Return: true while WIP is set (or the status read did not finish). Context: main context;
 * BANKED: code bank 6.
 */
bool flash_busy(void) BANKED;

/**
 * flash_verify() - compare flash bytes with a buffer, or with the erased value
 * @addr: flash address
 * @src: the expected bytes; NULL = every byte 0xFF
 * @n: bytes, 1-255, inside one allowed sector
 *
 * Return: E_OK when equal, E_ARG for a range outside the allow list (no port access), else
 * E_FLASH. Context: main context; BANKED: code bank 6.
 */
uint8_t flash_verify(uint32_t addr, const uint8_t XDATA *src, uint8_t n) BANKED;

#endif /* SILMA_IP_FLASH_H */
