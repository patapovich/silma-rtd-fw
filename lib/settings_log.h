/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Settings log (spec/settings/README.md): the A/B append-only log of the user's settings in two
 * flash sectors. Pure: the caller reads each 32-byte slot and passes it in, and does every program
 * and erase the plan asks for through the flash engine; this module only decides. Host test:
 * tests/host/test_settings_log.c (power cut at every byte of every program and erase).
 */
#ifndef SILMA_LIB_SETTINGS_LOG_H
#define SILMA_LIB_SETTINGS_LOG_H

#include "port/compiler.h"
#include "lib/input_image.h" /* SILMA_VGA_IN */
#include "lib/records.h"     /* bool, E_* */

/* spec/settings/README.md "Layout" */
#define SLOG_SECTORS    2u
#define SLOG_SLOT_BYTES 32u
/* the 4 KB erase sector; the host test checks it against the board table */
#define SLOG_SECTOR_BYTES 4096u
#define SLOG_SLOTS        (SLOG_SECTOR_BYTES / SLOG_SLOT_BYTES) /* slots per sector */
#define SLOG_PAYLOAD      24u                                   /* value bytes of one slot */
/* values of a save: the record slot 0-23, the extension slot before it 24-47 */
#define SLOG_VALUES      48u /* read by tools/gen_settings.py */
#define SLOG_NO_SLOT     U8_MAX
#define SLOG_SECTOR_NONE U8_MAX

/* record and extension bytes (spec/settings/README.md "Layout") */
#define SLOG_R_KIND     0u
#define SLOG_R_VERSION  1u
#define SLOG_R_SEQ      2u    /* 2 bytes, big-endian */
#define SLOG_R_PAYLOAD  4u    /* SLOG_PAYLOAD bytes */
#define SLOG_R_CRC      28u   /* 2 bytes, big-endian, CRC-16 of bytes 0-27 */
#define SLOG_R_RESERVED 30u   /* stays 0xFF */
#define SLOG_R_COMMIT   31u   /* programmed last: 0x00 = committed */
#define SLOG_KIND_V     0x52u /* 'R': the record, values 0-23 */
#define SLOG_KIND_EXT_V 0x58u /* 'X': the extension, values 24-47 */
/*
 * what the analog input keeps (rule SL.VGA), in the slots before the extension: only the
 * images with that input write and read them, for another one they are used slots without a meaning
 */
#define SLOG_KIND_VGA_V 0x41u /* 'A', the next slots 'B' and 'C' */
#define SLOG_VGA_SLOTS  (3u * SILMA_VGA_IN)
/* slots of a save: the record and its extension before the ones of the analog input */
#define SLOG_SAVE_SLOTS (2u + SLOG_VGA_SLOTS)
/*
 * payload version: 1 = a record alone, 2 = its extension is in the slot before it (SL.EXT)
 */
#define SLOG_VERSION_V 2u
#define SLOG_COMMIT_V  0x00u
#define SLOG_ERASED    0xFFu /* read by tools/gen_settings.py; NOR flash after an erase */

/* header bytes (slot 0) */
#define SLOG_H_MAGIC0 0u
#define SLOG_H_MAGIC1 1u
#define SLOG_H_FORMAT 2u
#define SLOG_H_ERASES 3u    /* 2 bytes, big-endian */
#define SLOG_H_CRC    30u   /* 2 bytes, big-endian, CRC-16 of bytes 0-29 */
#define SLOG_MAGIC0_V 0x53u /* 'S' */
#define SLOG_MAGIC1_V 0x48u /* 'H' */
#define SLOG_FORMAT_V 1u

/* what a slot holds (slog_slot_kind) */
#define SLOG_SLOT_FREE   0u /* all 0xFF */
#define SLOG_SLOT_RECORD 1u /* a committed record (SL.COMMIT) */
#define SLOG_SLOT_HEADER 2u /* a valid sector header (slot 0 only) */
#define SLOG_SLOT_USED   3u /* anything else: torn, old or foreign data; never programmed again */
#define SLOG_SLOT_EXT    4u /* a complete extension: counts only through its record (SL.EXT) */

/* the plan of one save or tidy step (slog_plan) */
#define SLOG_OP_NONE  0u /* nothing to do */
#define SLOG_OP_WRITE 1u /* write the save from (sector, slot) on, its record last */
#define SLOG_OP_ERASE 2u /* erase the sector, check it all 0xFF, then write its header */
#define SLOG_OP_WAIT  3u /* a save needs an erase first, and this is not a dark window */

/* @want of slog_plan */
#define SLOG_WANT_SAVE 0x01u /* a record waits to be saved */
#define SLOG_WANT_DARK 0x02u /* a dark window: an erase may run (SL.ERASE) */

/* pieces of a slot write in program order (SL.ORDER, FL.PIECE): bytes 0-30 in pieces, then 31 */
/* FL.PIECE: at most this many bytes per program piece (the board's FLASH_PIECE_BYTES) */
#define SLOG_PIECE_BYTES 8u
/* the data pieces of bytes 0.. SLOG_R_COMMIT - 1, then the commit byte alone */
#define SLOG_PIECES ((SLOG_R_COMMIT + SLOG_PIECE_BYTES - 1u) / SLOG_PIECE_BYTES + 1u)

/**
 * struct slog_scan - what a scan of both sectors found
 * @have: a committed record was found
 * @seq: sequence number of the newest record
 * @sector: its sector, SLOG_SECTOR_NONE without one
 * @slot: its slot
 * @version: its payload version
 * @hdr_ok: the sector has a valid header
 * @erases: erase count of the sector's header (0 without a header)
 * @next: first slot after the last slot that is not free (SLOG_SLOTS: full)
 * @records: committed records in the sector (the newest included)
 */
struct slog_scan {
	bool have;
	uint16_t seq;
	uint8_t sector;
	uint8_t slot;
	uint8_t version;
	bool hdr_ok[SLOG_SECTORS];
	uint16_t erases[SLOG_SECTORS];
	uint8_t next[SLOG_SECTORS];
	uint8_t records[SLOG_SECTORS];
};

/**
 * struct slog_plan - one step the caller does next
 * @op: SLOG_OP_*
 * @sector: sector of the write or erase
 * @slot: first slot of the save, the others follow
 * @seq: sequence number of the record to write
 * @erases: erase count for the header after an erase
 */
struct slog_plan {
	uint8_t op;
	uint8_t sector;
	uint8_t slot;
	uint16_t seq;
	uint16_t erases;
};

uint16_t slog_crc16(const uint8_t XDATA *p, uint8_t n);
bool slog_newer(uint16_t a, uint16_t b);
uint8_t slog_slot_kind(const uint8_t XDATA *b, uint8_t slot);
void slog_scan_begin(struct slog_scan XDATA *s);
void slog_scan_slot(struct slog_scan XDATA *s, uint8_t sector, uint8_t slot,
		    const uint8_t XDATA *b);
uint8_t slog_plan(const struct slog_scan XDATA *s, uint8_t want, struct slog_plan XDATA *p);
bool slog_ext_ok(const uint8_t XDATA *b, uint16_t seq);
void slog_record(uint8_t XDATA *b, uint8_t kind, uint16_t seq, const uint8_t XDATA *values,
		 uint8_t count);
#if SILMA_VGA_IN
void slog_vga(uint8_t XDATA *b, uint8_t part, uint16_t seq, const uint8_t XDATA *p);
bool slog_vga_ok(const uint8_t XDATA *b, uint8_t part, uint16_t seq);
#endif
void slog_header(uint8_t XDATA *b, uint16_t erases);
bool slog_piece(uint8_t i, uint8_t XDATA *off, uint8_t XDATA *len);

#endif /* SILMA_LIB_SETTINGS_LOG_H */
