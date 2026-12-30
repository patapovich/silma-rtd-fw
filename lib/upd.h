/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware update core (spec/update/): the allow lists, the package check, the installer with its
 * LZSS decoder, the boot record log and the loader's boot decision. Pure C over three flash
 * primitives the platform gives (the loader's flash driver, the host test's fake part); every write
 * goes through the allow list of its writer first (UP.L.ALLOW). Host-testable; the loader in bank 0
 * links it (layout L1 of spec/update/layout.md).
 */
#ifndef SILMA_LIB_UPD_H
#define SILMA_LIB_UPD_H

#include "port/compiler.h"
#include "lib/records.h" /* E_OK, E_FLASH, E_UPD_* */
#include "lib/upd_fmt.h"
#include "upd_layout.h"

/* Writers of the allow lists (UP.L.ALLOW) */
#define UPD_W_INSTALLER 1u /* the loader: live slot and boot record log */
#define UPD_W_UPDATER   2u /* the image's updater: staging slots A and B and boot record log */

/*
 * Layout checks of the static asserts as macros: checkpatch reads a constant on the left of a
 * comparison as a style fault, and these lines compare constants only.
 */
#define UPD_LE(a, b) ((a) <= (b))
#define UPD_EQ(a, b) ((a) == (b))
/* the ranges of @n1 bytes at @s1 and @n2 bytes at @s2 share no byte */
#define UPD_APART(s1, n1, s2, n2) ((s1) + (n1) <= (s2) || (s2) + (n2) <= (s1))

/* Longest program of one call: 16 bytes, aligned, so a program never crosses a page */
#define UPD_PROG_MAX 16u

/* Bytes of the largest image header (UPD_MAX_BANKS rows) */
#define UPD_HDR_MAX (UPD_IH_OFF_ROWS + UPD_ROW_SIZE * UPD_MAX_BANKS + UPD_CRC_SIZE)

/* Actions of the loader's boot decision */
#define UPD_ACT_START   1u /* hand over to the live slot's home bank */
#define UPD_ACT_RECOVER 2u /* nothing startable: wait in recovery (the ISP slave answers) */

/**
 * struct upd_pkg - a checked package in a staging slot
 * @base: flash address of the slot
 * @total: package bytes with the trailing CRC
 * @id: image id = the CRC of its image header
 * @hdr_n: bytes of the image header
 * @flags: package flags (UPD_PK_FLAG_*)
 * @hdr: the image header the package installs
 */
struct upd_pkg {
	uint32_t base;
	uint32_t total;
	uint32_t id;
	uint8_t hdr_n;
	uint8_t flags;
	uint8_t hdr[UPD_HDR_MAX];
};

/**
 * struct upd_rec - the newest valid boot log record of one kind
 * @kind: UPD_BL_KIND_*, 0 = no such record
 * @slot: staging slot, UPD_SLOT_NONE for CONFIRMED and BAD
 * @seq: sequence number (serial arithmetic)
 * @tries: INSTALLED: the tries byte (AND of every copy of the record)
 * @id: image id
 * @at: flash address of the record (of its copy in the active sector)
 */
struct upd_rec {
	uint8_t kind;
	uint8_t slot;
	uint16_t seq;
	uint8_t tries;
	uint32_t id;
	uint32_t at;
};

/* Entries of struct upd_log rec[]: STAGED A and B (slot number), INSTALL, INSTALLED, CONFIRMED, BAD
 */
#define UPD_LG_INSTALL   2u
#define UPD_LG_INSTALLED 3u
#define UPD_LG_CONFIRMED 4u
#define UPD_LG_BAD       5u
#define UPD_LG_KEPT      6u

/**
 * struct upd_log - what a scan of the boot record log found
 * @rec: newest record per kind (and per slot for STAGED), indexed UPD_SLOT_A / B, UPD_LG_*
 * @seq: newest sequence number of any valid record
 * @any: a valid record exists
 * @active: sector of the newest record (the first log sector when there is none)
 * @free: address of the next free record slot of the active sector, 0 when it is full
 */
struct upd_log {
	struct upd_rec rec[UPD_LG_KEPT];
	uint16_t seq;
	uint8_t any;
	uint32_t active;
	uint32_t free;
};

/*
 * The state of the log and the package being checked or installed: one copy each, at a fixed XDATA
 * address (the loader and the image each link their own; the image's package is a view of the work
 * arena, lib/upd_int.h). No function of lib/upd takes a pointer
 * to them: SDCC keeps a pointer parameter in internal RAM across calls, and the image has none.
 */
extern struct upd_log XDATA upd_lg;
#ifndef SILMA_UPD
/* the image's upd_pk is a view of the work arena (lib/upd_int.h struct upd_work) */
extern struct upd_pkg XDATA upd_pk;
#endif

/* ---- platform primitives (the loader's flash driver; tests/host/fake_nor.c on the host) */

/**
 * upd_fl_read() - read flash bytes (read port)
 * @a: flash address
 * @buf: destination
 * @n: bytes
 *
 * Context: loader or updater; never fails.
 */
void upd_fl_read(uint32_t a, uint8_t XDATA *buf, uint16_t n);

/**
 * upd_fl_erase() - erase one sector
 * @a: sector start
 *
 * Context: called only by upd_erase() after the allow check.
 * Return: E_OK, or E_FLASH when the part did not take it.
 */
uint8_t upd_fl_erase(uint32_t a);

/**
 * upd_fl_prog() - program bytes inside one page
 * @a: flash address
 * @buf: the bytes
 * @n: 1..UPD_PROG_MAX, never across a page
 *
 * Context: called only by upd_prog() after the allow check.
 * Return: E_OK, or E_FLASH when the part did not take it.
 */
uint8_t upd_fl_prog(uint32_t a, const uint8_t XDATA *buf, uint8_t n);

#ifdef UPDL_KEYS_START /* a board whose flash holds a key to keep (UP.L.NOKEY: others) */
/**
 * upd_fl_key_byte() - read one byte of a key place (UPDL_KEYS_START or UPDL_OLD_KEYS_START sector)
 * @a: flash address inside one of the two key sectors
 *
 * Only upd_keys_guard() calls it, one byte at a time; a platform whose upd_fl_read() refuses the
 * key sector serves this one (spec/update/layout.md UP.L1B.GUARD: nothing of either sector leaves
 * the chip; the caller clears the byte after use).
 *
 * Context: loader or updater; never fails.
 * Return: the byte.
 */
uint8_t upd_fl_key_byte(uint32_t a);
#endif

/* ---- lib/upd_flash.c: allow lists and checked writes; lib/upd_keys.c: the installer's key guard
 */

/**
 * upd_allowed() - is [a, a + n) inside one range of the writer's allow list
 * @who: UPD_W_INSTALLER or UPD_W_UPDATER
 * @a: first address
 * @n: bytes, 1..UPDL_SECTOR (a 32-bit length here would cost internal RAM in every caller)
 *
 * Bank 0, the HDCP key sector (UPDL_KEYS_START) and the settings sectors are in no list; the old
 * key place UPDL_OLD_KEYS_START is live slot (its erase is guarded, upd_erase()).
 *
 * Context: any (pure).
 * Return: nonzero when allowed.
 */
bool8_t upd_allowed(uint8_t who, uint32_t a, uint16_t n);

/**
 * upd_erase() - erase one sector of the writer's list and check it reads erased
 * @who: writer
 * @a: sector start
 *
 * The installer's erase of the layout L0 key sector (UPDL_OLD_KEYS_START, in live bank 5) runs
 * upd_keys_guard() first; a board without a key in its flash has neither (UP.L.NOKEY).
 *
 * Context: loader or updater.
 * Return: E_OK, E_UPD_ALLOW or E_UPD_KEYS (nothing done) or E_FLASH.
 */
uint8_t upd_erase(uint8_t who, uint32_t a);

#ifdef UPDL_KEYS_START
/**
 * upd_keys_guard() - may the installer erase the layout L0 key sector (spec/update/layout.md
 * UP.L1B.GUARD)
 *
 * Yes when that sector reads erased, or when the layout L1b key sector holds a key sector (its KSV
 * has UPDL_KSV_ONES one bits, keys.md KM.VALID) and the two sectors differ. Reads both places one
 * byte at a time through upd_fl_key_byte(); keeps no byte of them.
 *
 * Context: loader or updater.
 * Return: E_OK or E_UPD_KEYS.
 */
uint8_t upd_keys_guard(void);
#endif

/**
 * upd_prog() - program bytes of the writer's list and compare the read-back
 * @who: writer
 * @a: flash address
 * @p: the bytes
 * @n: 1..UPD_PROG_MAX, never across a page
 *
 * Context: loader or updater.
 * Return: E_OK, E_UPD_ALLOW (nothing done) or E_FLASH.
 */
uint8_t upd_prog(uint8_t who, uint32_t a, const uint8_t XDATA *p, uint8_t n);

/**
 * upd_crc() - CRC-32 of a flash range
 * @a: first address
 * @n: bytes
 *
 * Context: loader or updater.
 * Return: the final CRC.
 */
uint32_t upd_crc(uint32_t a, uint32_t n);

/**
 * upd_blank() - does a flash range read erased (every byte 0xFF)
 * @a: first address
 * @n: bytes
 *
 * Context: loader or updater.
 * Return: nonzero when erased.
 */
bool8_t upd_blank(uint32_t a, uint32_t n);

/**
 * upd_newer() - serial arithmetic of the sequence numbers: is @a newer than @b
 * @a: sequence number
 * @b: sequence number
 *
 * Context: any (pure).
 * Return: nonzero when @a is ahead of @b by 1..0x7FFF.
 */
bool8_t upd_newer(uint16_t a, uint16_t b);

/**
 * upd_get32() - a big-endian 32-bit field of a buffer
 * @v: filled
 * @p: the field's first byte
 *
 * Context: any.
 */
void upd_get32(uint32_t XDATA *v, const uint8_t XDATA *p);

/**
 * upd_put32() - store a 32-bit value big-endian
 * @p: the field's first byte
 * @v: the value
 *
 * Context: any.
 */
void upd_put32(uint8_t XDATA *p, const uint32_t XDATA *v);

/**
 * upd_fill() - set bytes of an XDATA object
 * @p: first byte
 * @v: value
 * @n: bytes
 *
 * Context: any.
 */
void upd_fill(uint8_t XDATA *p, uint8_t v, uint8_t n);

/**
 * upd_bit8() - a bit mask
 * @k: bit number 0..7
 *
 * Context: any (pure).
 * Return: 1 << @k.
 */
uint8_t upd_bit8(uint8_t k);

/* ---- lib/upd_pkg.c: package check; lib/upd_inst.c: installer (loader only) */

/**
 * upd_slot_base() - flash address of a staging slot
 * @slot: UPD_SLOT_A or UPD_SLOT_B
 *
 * Context: any (pure).
 * Return: the slot's first address.
 */
uint32_t upd_slot_base(uint8_t slot);

/**
 * upd_pkg_head() - check the package head and the image header of a staging slot
 * @slot: UPD_SLOT_A or UPD_SLOT_B
 *
 * The first part of upd_pkg_check() without the package CRC and the record walk: magic, format,
 * length, loader version, image header. A few hundred bytes of reads. On E_OK upd_pk holds the
 * base, total, flags, header and id the head names; the rest of the package is not read.
 * Context: loader or updater; reads only.
 * Return: E_OK, E_UPD_PKG or E_UPD_ID.
 */
uint8_t upd_pkg_head(uint8_t slot);

/**
 * upd_pkg_check() - check the package of a staging slot (UP.P.CHECK)
 * @slot: UPD_SLOT_A or UPD_SLOT_B
 *
 * Magic, format, length, package CRC, image header (CRC, board, chip, home bank, every bank row
 * inside the live slot), loader version and every record header. On E_OK upd_pk holds the package
 * facts.
 * Context: loader or updater; reads only.
 * Return: E_OK, E_UPD_PKG or E_UPD_ID.
 */
uint8_t upd_pkg_check(uint8_t slot);

/**
 * upd_live_check() - check the live slot's image header, and with @full every bank's CRCs
 * @full: nonzero: also the common area and code area CRC of every bank (UP.B.CRC)
 * @id: filled with the image id on E_OK
 *
 * Reads the header into a buffer of its own: upd_pk is not touched.
 * Context: loader; reads only.
 * Return: E_OK, E_UPD_PKG (no valid header, or a CRC differs) or E_UPD_ID.
 */
uint8_t upd_live_check(bool8_t full, uint32_t XDATA *id);

/**
 * upd_install() - install the package upd_pkg_check() checked into the live slot (UP.B.INST)
 *
 * The key guard runs first (upd_keys_guard(), UP.L1B.GUARD: no install while the keys may
 * still be at the old place). The live header is erased first unless it already is the package's;
 * every bank whose CRCs already match is skipped, the others are erased, written and compared; the
 * header comes last. A power cut at any point leaves a live slot without a valid header or with the
 * whole image, and a new call goes on where the flash differs.
 *
 * Context: loader.
 * Return: E_OK, E_UPD_KEYS (the key guard refused, nothing written), E_UPD_PKG (a record does not
 * decode), E_UPD_ALLOW or E_FLASH.
 */
uint8_t upd_install(void);

/* ---- lib/upd_log.c: boot record log */

/**
 * upd_log_scan() - read the boot record log into upd_lg
 *
 * Context: loader or image; reads only.
 */
void upd_log_scan(void);

#ifdef SILMA_UPD
/* record slots of one upd_log_step: 2 of 512, below the 5 ms of a service event
 * (docs/event_path.md section 8), so the whole log takes 260 steps
 */
#define UPD_LOG_STEP 2u

/**
 * upd_log_begin() - start reading the boot record log in steps: upd_lg is empty
 *
 * Context: image, main context.
 */
void upd_log_begin(void);

/**
 * upd_log_step() - read the next UPD_LOG_STEP record slots into upd_lg
 *
 * upd_lg is whole only after the last step; upd_log_scan() and upd_log_append() use the same
 * working values, so neither may come between two steps.
 * Context: image, main context, after upd_log_begin(); reads only.
 * Return: nonzero while there is more to do.
 */
bool8_t upd_log_step(void);
#else
/* a build with the loader's scan (the host tool's fake board): the log in one go */
#define upd_log_begin() upd_log_scan()
#define upd_log_step()  0
#endif

/**
 * upd_log_append() - append a record (switching to the other sector when the active one is full)
 * @who: writer
 * @kind: UPD_BL_KIND_*
 * @slot: staging slot or UPD_SLOT_NONE
 * @id: image id
 *
 * Context: loader or image, upd_lg from upd_log_scan(); updated.
 * Return: E_OK, E_UPD_ALLOW or E_FLASH.
 */
uint8_t upd_log_append(uint8_t who, uint8_t kind, uint8_t slot, uint32_t id);

/**
 * upd_log_try() - count one boot of the newest INSTALLED image (clear one bit of its tries byte)
 *
 * Context: loader, upd_lg from upd_log_scan(); updated.
 * Return: E_OK, E_UPD_ALLOW or E_FLASH.
 */
uint8_t upd_log_try(void);

/**
 * upd_tries_used() - boots counted on a tries byte
 * @tries: the byte
 *
 * Context: any (pure).
 * Return: the number of cleared bits.
 */
uint8_t upd_tries_used(uint8_t tries);

/* ---- lib/upd_boot.c: the loader's decision; lib/upd_rec.c: the image's records */

/**
 * upd_boot() - the loader's boot flow (spec/update/boot.md): install, count, fall back, choose
 *
 * Context: loader (upd_lg and upd_pk are its work areas), before the hand-over; may run an install
 * (tens of seconds, panel dark). Return: UPD_ACT_START or UPD_ACT_RECOVER.
 */
uint8_t upd_boot(void);

/**
 * upd_confirm() - the image came up (UP.B.CONF): append CONFIRMED unless it is already the newest
 * @id: the running image's id
 *
 * Context: image, after UPD_CONF_S seconds of main loop without the crash path; upd_lg from
 * upd_log_scan(), updated.
 * Return: E_OK, E_UPD_ALLOW or E_FLASH.
 */
uint8_t upd_confirm(uint32_t id);

/**
 * upd_slot_holds() - does a staging slot hold the package its STAGED record names (UP.T.HOLD)
 * @slot: UPD_SLOT_A or UPD_SLOT_B
 *
 * The record, then upd_pkg_head() of the slot with the record's id: a slot written over since its
 * record (a restore of the whole flash keeps the log) holds nothing.
 * Context: image, upd_lg from upd_log_scan(); reads only (upd_pk changes).
 * Return: nonzero when it holds that package.
 */
bool8_t upd_slot_holds(uint8_t slot);

/**
 * upd_free_slot() - the staging slot an update may overwrite (UP.T.ALLOW)
 *
 * Context: image, upd_lg from upd_log_scan(); reads only (upd_pk changes).
 * Return: the slot that does not hold the package of the newest CONFIRMED image (UP.T.HOLD); when
 * both hold it, the one whose STAGED record is older.
 */
uint8_t upd_free_slot(void);

/**
 * upd_commit() - the updater checked a package: append STAGED, and INSTALL with @install
 * @slot: the slot
 * @id: the package's image id
 * @install: nonzero: also ask the loader to install it at the next boot
 *
 * Context: image (updater), after upd_pkg_check() of the slot passed; upd_lg from upd_log_scan(),
 * updated.
 * Return: E_OK, E_UPD_ALLOW or E_FLASH.
 */
uint8_t upd_commit(uint8_t slot, uint32_t id, bool8_t install);

#endif /* SILMA_LIB_UPD_H */
