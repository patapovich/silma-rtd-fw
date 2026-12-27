// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The loader's flash primitives under lib/upd (spec/update/boot.md) on the bank 0 primitives of
 * loader/ldr_flport.c (the write window, the erase, the port program: ip/flash/flash.c's register
 * order). The allow check is lib/upd's (upd_allowed(), UP.L.ALLOW) and runs before every call
 * here; this file adds the key sector guard of layout L1b (UP.HDCP, UP.L1B.KEYS: the plain read,
 * the erase and the program never touch UPDL_KEYS_START; the key guard's one-byte read
 * upd_fl_key_byte() is the only read of either key place) and the watchdog kicks of a long install
 * (UP.B.DARK). A board without a key in its flash (UP.L.NOKEY) has no such guard.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/wdt.h"
#include "lib/upd.h"
#include "flash_layout.h"
#include "loader/ldr_fl.h"

/*
 * UP.L1B.KEYS: the loader is linked for layout L1b only (Makefile LDR_CFLAGS): the key block the
 * image reads lies in the update table's key sector, the old key place is the L0 map's key sector
 */
#ifndef SILMA_LAYOUT_L1B
#error "the loader is built for layout L1b (SILMA_LAYOUT_L1B)"
#endif
#ifdef UPDL_KEYS_START
#include "hdcp_cfg.h"
STATIC_ASSERT(FLASH_HDCP_KEYS_SIZE == UPDL_SECTOR, "the key sector is one erase sector");
STATIC_ASSERT(UPDL_OLD_KEYS_START == FLASH_HDCP_KEYS_START,
	      "the old key place is the L0 key sector");
STATIC_ASSERT(UPDL_KEYS_START % UPDL_SECTOR == 0u, "the key place is sector aligned");
STATIC_ASSERT(HDCP_KEY_BLOCK_START - UPDL_KEYS_START + HDCP_KEYS_LEN <= UPDL_SECTOR,
	      "the image's key block lies in the L1b key sector");
#endif

/*
 * UP.L.BP: the open window protects bank 0 whole and nothing the loader writes (live slot, boot
 * record log)
 */
STATIC_ASSERT(UPDL_LOADER_START + UPDL_LOADER_SIZE == FLASH_LOADER_GUARD_BYTES,
	      "the loader's write window protects bank 0 alone");
STATIC_ASSERT(UPDL_LOADER_START + UPDL_LOADER_SIZE <= UPDL_LIVE_START,
	      "the live slot lies above the protected range");
STATIC_ASSERT(UPDL_LOADER_START + UPDL_LOADER_SIZE <= UPDL_LOG_START,
	      "the boot record log lies above the protected range");

/* the sector of an address */
#define SECTOR_OF(a) ((a) & ~(uint32_t)(UPDL_SECTOR - 1u))

/* is @a in the key sector of layout L1b */
#ifdef UPDL_KEYS_START
#define IN_KEYS(a) (SECTOR_OF(a) == UPDL_KEYS_START)
#else
#define IN_KEYS(a) ((void)(a), false)
#endif

void upd_fl_read(uint32_t a, uint8_t XDATA *buf, uint16_t n)
{
	/*
	 * UP.HDCP: a read that would touch the key sector gives erased bytes and reads nothing
	 * (lib/upd reads at most one sector per call, so the start and end sectors cover it); the
	 * old key place is a live slot sector in L1b and reads plainly
	 */
	if (IN_KEYS(a) || IN_KEYS(a + n - 1u)) {
		while (n-- != 0u)
			*buf++ = FL_ERASED;
		return;
	}
	wdt_kick();
	LDR_FL_PORT_AT(a);
	while (n-- != 0u)
		*buf++ = LDR_FL_PORT_RD();
	LDR_FL_PORT_END();
}

#ifdef UPDL_KEYS_START
uint8_t upd_fl_key_byte(uint32_t a)
{
	uint8_t v;

	/* UP.L1B.GUARD1: one byte of either key place, nothing else */
	if (SECTOR_OF(a) != UPDL_KEYS_START && SECTOR_OF(a) != UPDL_OLD_KEYS_START)
		return FL_ERASED;
	LDR_FL_PORT_AT(a);
	v = LDR_FL_PORT_RD();
	LDR_FL_PORT_END();
	return v;
}
#endif

uint8_t upd_fl_erase(uint32_t a)
{
	/* the old key place is the installer's (live slot, behind upd_keys_guard()) */
	if (IN_KEYS(a))
		return E_FLASH;
	return ldr_fl_erase(a);
}

uint8_t upd_fl_prog(uint32_t a, const uint8_t XDATA *buf, uint8_t n)
{
	if (IN_KEYS(a) || ldr_fl_ready() != E_OK)
		return E_FLASH;
	LDR_FL_PROG_BEGIN();
	LDR_FL_PORT_AT(a);
	while (n-- != 0u)
		LDR_FL_PORT_WR(*buf++);
	LDR_FL_PORT_END();
	LDR_FL_PROG_END();
	return ldr_fl_idle();
}
