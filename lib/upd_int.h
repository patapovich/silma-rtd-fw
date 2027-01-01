/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware update: what the package check (lib/upd_pkg.c) shares with the installer
 * (lib/upd_inst.c), which only the loader links. Internal to lib/upd_*.c.
 */
#ifndef SILMA_LIB_UPD_INT_H
#define SILMA_LIB_UPD_INT_H

#include "lib/upd.h"

/* Sector and bank shifts of the 1 MB part (4 KB sectors, 64 KB banks) */
#define UPD_SEC_SHIFT  12u
#define UPD_BANK_SHIFT 16u

/*
 * The image of a board without room for it in the linker's XDATA window takes upd_lg and upd_ci
 * from kernel/upd_state_abs.s; the loader has its own at any address
 */
#if defined(SILMA_UPD) && SILMA_UPD && defined(UPDL_STATE_AT)
#define UPD_STATE_ABS 1
#else
#define UPD_STATE_ABS 0
#endif

/* The live image header's flash address */
#define UPD_LIVE_HDR (UPDL_HOME_BANK * UPDL_BANK + UPD_HDR_AT)

/**
 * struct upd_recinfo - one record of a package
 * @data: flash address of its data
 * @raw: bytes it writes
 * @stored: bytes of data
 * @addr: destination bank address
 * @bank: destination bank
 * @method: UPD_METHOD_*
 */
struct upd_recinfo {
	uint32_t data;
	uint16_t raw;
	uint16_t stored;
	uint16_t addr;
	uint8_t bank;
	uint8_t method;
};

/*
 * The key guard (UP.L1B.GUARD): is @a in the old key place, does the guard refuse. A board without
 * a key in its flash (UP.L.NOKEY) has no such place: both false, no guard is linked
 */
#ifdef UPDL_KEYS_START
#define UPD_OLD_KEYS(a) \
	((uint8_t)((a) >> UPD_SEC_SHIFT) == (uint8_t)(UPDL_OLD_KEYS_START >> UPD_SEC_SHIFT))
#define UPD_KEYS_STOP() (upd_keys_guard() != E_OK)
#else
#define UPD_OLD_KEYS(a) ((void)(a), false)
#define UPD_KEYS_STOP() false
#endif

/* Bytes read per call when the updater or loader walks a flash range */
#define UPD_CHUNK 32u

#ifdef SILMA_UPD
#include "lib/work_arena.h"

/**
 * struct upd_work - the image updater's per-call values in the shared work arena
 * @pk: the package being checked (upd_pk)
 * @hb: the image header being checked (upd_hb)
 * @chunk: the chunk of a range walk (upd_chunk)
 * @back: the read-back of a program (upd_back)
 * @reck: the record upd_rec_find() read (upd_reck)
 * @base: the first address of the bank row being worked on (upd_base)
 * @ro: the offset of that bank row in the header (upd_ro)
 * @pkg: lib/upd_pkg.c's own walk values (its file-scope names map to them there)
 * @fl: lib/upd_flash.c's range walk: address, bytes left, CRC register (upd_wa, upd_wn, upd_wc)
 *
 * Image builds only (SILMA_UPD; the loader links its own objects of fixed address): every value
 * lives inside one call of the updater glue's verbs (svc/svc_upd.c), which run in main context
 * like the arena's other users and never inside one of their verbs (lib/work_arena.h rule; host
 * proof make host-test-arena with tests/host/test_svc_upd.c). What a session keeps from one message
 * to the next is upd_ci and the log state (lib/upd_log.c), outside the arena.
 */
struct upd_work {
	struct upd_pkg pk;
	uint8_t hb[UPD_HDR_MAX];
	uint8_t chunk[UPD_CHUNK];
	uint8_t back[UPD_PROG_MAX];
	struct upd_recinfo reck;
	uint32_t base;
	uint8_t ro;
	struct {
		uint8_t hb_len;
		uint8_t head[UPD_REC_HDR_SIZE];
		uint8_t b4[UPD_CRC_SIZE];
		uint32_t v32;
		uint32_t c32;
		uint32_t ra;
		uint8_t slot;
		uint32_t end;
		uint32_t lim;
	} pkg;
	struct {
		uint32_t wa;
		uint32_t wn;
		uint32_t wc;
	} fl;
};

#define UPD_WORK  WORK_ARENA(struct upd_work)
#define upd_pk    (UPD_WORK->pk)
#define upd_hb    (UPD_WORK->hb)
#define upd_chunk (UPD_WORK->chunk)
#define upd_back  (UPD_WORK->back)
#define upd_reck  (UPD_WORK->reck)
#define upd_base  (UPD_WORK->base)
#define upd_ro    (UPD_WORK->ro)
#else
/* the image header being checked (a package's or the live slot's) */
extern uint8_t XDATA upd_hb[UPD_HDR_MAX];
/* bank row being worked on: its offset in the header, its bank's first address */
extern uint8_t XDATA upd_ro;
extern uint32_t XDATA upd_base;
/* the record upd_rec_find() read */
extern struct upd_recinfo XDATA upd_reck;
/* the record being unpacked: a fault in its stream or a failed write; bytes written so far */
extern bool8_t XDATA upd_bad;
extern uint16_t XDATA upd_out_n;

/**
 * upd_in_get() - next byte of the record's data; upd_bad when there is none
 *
 * Context: loader, a decoder inside the installer.
 * Return: the byte, 0 past the end.
 */
uint8_t upd_in_get(void);

/**
 * upd_in_more() - does upd_in_get() have another byte
 *
 * Context: loader, a decoder inside the installer.
 * Return: nonzero when it has.
 */
bool8_t upd_in_more(void);

/**
 * upd_out_put() - write the record's next byte; the decoder has checked that the record has room
 * @b: the byte
 *
 * Context: loader, a decoder inside the installer.
 */
void upd_out_put(uint8_t b);

/**
 * upd_out_copy() - repeat bytes the record has written before
 * @dist: how many bytes back they begin, at least 1
 * @len: bytes, which may run into the ones this call writes
 *
 * upd_bad when they begin before the record or end past its raw length: nothing is written then.
 *
 * Context: loader, a decoder inside the installer.
 */
void upd_out_copy(uint16_t dist, uint16_t len);

/**
 * upd_inflate() - unpack the deflate stream of the record upd_reck (package.md UP.P.DEFLATE)
 *
 * upd_bad after a stream that is not RFC 1951, ends early or writes past the raw length. The caller
 * checks that the stream and the record end together.
 *
 * Context: loader, inside the installer.
 */
void upd_inflate(void);
#endif

/**
 * upd_bank_base() - first flash address of a bank
 * @bank: bank number
 *
 * Context: any (pure).
 * Return: @bank * 64 KB.
 */
uint32_t upd_bank_base(uint8_t bank);

/**
 * upd_code_at() - first address of the code area of one bank row
 * @h: an image header
 * @ro: offset of the row in @h
 *
 * Context: any (pure).
 * Return: the bank address: UPD_CODE_START, or UPD_CODE_LOW (UP.P.LOW).
 */
uint16_t upd_code_at(const uint8_t XDATA *h, uint8_t ro);

/**
 * upd_code_len() - bytes of the code area of one bank row
 * @h: an image header
 * @ro: offset of the row in @h
 *
 * Context: any (pure).
 * Return: the code area bytes.
 */
uint16_t upd_code_len(const uint8_t XDATA *h, uint8_t ro);

/**
 * upd_rec_find() - read record @k of the checked package upd_pk into upd_reck
 * @k: 0 = the common area, k = bank row k - 1
 *
 * Context: loader or updater, after upd_pkg_check() passed.
 */
void upd_rec_find(uint8_t k);

/**
 * upd_bank_ok() - do the common area and the code area of bank row upd_ro match their CRCs
 * @h: the image header holding the row
 *
 * Context: loader or updater; sets upd_base.
 * Return: nonzero when both match.
 */
bool8_t upd_bank_ok(const uint8_t XDATA *h);

#endif /* SILMA_LIB_UPD_INT_H */
