// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware update: the boot record log (spec/update/boot.md "Boot record"). Two sectors of
 * 16-byte records; a record counts when its commit byte (programmed last, alone) is 0x00 and its
 * CRC-32 matches. The newest record of each kind (serial arithmetic on the sequence number) is the
 * state. When the active sector is full, the other one is erased and the newest record of each kind
 * is copied there in sequence order, the newest last, so until that last copy is in, the full
 * sector still holds the newest record and stays the active one.
 *
 * Internal RAM: none. The state and every value that lives across a call sit in XDATA objects of
 * fixed address (the image has no IRAM to spare; SDCC spills a value held across a call to IRAM).
 */
#include "lib/upd.h"
#include "lib/upd_int.h"
#include "lib/crc32.h"
#include "lib/xcopy.h"

#ifdef SILMA_UPD
STATIC_ASSERT(UPD_EQ(UPDL_SECTOR % (UPD_LOG_STEP * UPD_BL_REC_SIZE), 0u),
	      "a sector holds whole steps");
#endif

/* slots of the log one record may take: a spoiled one and the next */
#define APPEND_TRIES 2u

/* Kinds the state keeps: STAGED A, STAGED B, INSTALL, INSTALLED, CONFIRMED, BAD */
STATIC_ASSERT(UPD_EQ(UPD_LG_KEPT, UPD_LG_BAD + 1u), "six kept records");

struct upd_log XDATA upd_lg;

static uint8_t XDATA bl_buf[UPD_BL_REC_SIZE];
/* the record in bl_buf, decoded, and the entry it belongs to */
static struct upd_rec XDATA bl_new;
static uint8_t XDATA bl_k;
/* scan of one sector: address, end, first unused address, newest sequence number, any valid */
static uint32_t XDATA bl_a;
static uint32_t XDATA bl_end;
static uint32_t XDATA bl_used;
static uint16_t XDATA bl_top;
static bool8_t XDATA bl_has;
/* the first sector's results while the second is scanned */
static uint32_t XDATA bl_used0;
static uint16_t XDATA bl_top0;
static bool8_t XDATA bl_has0;
/* writer of the append in progress */
static uint8_t XDATA bl_who;

/* the state entry number of record kind @kind, slot @slot; UPD_LG_KEPT for an unknown pair */
static uint8_t bl_index(uint8_t kind, uint8_t slot)
{
	if (kind == UPD_BL_KIND_STAGED && slot <= UPD_SLOT_B)
		return slot;
	if (kind == UPD_BL_KIND_INSTALL && slot <= UPD_SLOT_B)
		return UPD_LG_INSTALL;
	if (kind == UPD_BL_KIND_INSTALLED && slot <= UPD_SLOT_B)
		return UPD_LG_INSTALLED;
	if (kind == UPD_BL_KIND_CONFIRMED && slot == UPD_SLOT_NONE)
		return UPD_LG_CONFIRMED;
	if (kind == UPD_BL_KIND_BAD && slot == UPD_SLOT_NONE)
		return UPD_LG_BAD;
	return UPD_LG_KEPT;
}

/* decode bl_buf (a valid record read from @bl_a) into bl_new and bl_k */
static void bl_decode(void)
{
	bl_new.kind = bl_buf[UPD_BL_OFF_KIND];
	bl_new.slot = bl_buf[UPD_BL_OFF_SLOT];
	bl_new.seq = U16(bl_buf[UPD_BL_OFF_SEQ], bl_buf[UPD_BL_OFF_SEQ + 1u]);
	bl_new.tries = bl_buf[UPD_BL_OFF_TRIES];
	upd_get32(&bl_new.id, bl_buf + UPD_BL_OFF_ID);
	bl_new.at = bl_a;
	bl_k = bl_index(bl_new.kind, bl_new.slot);
}

/* take entry @r from bl_new: a copy of the same record merges, a newer one replaces it */
static void bl_take(struct upd_rec XDATA *r)
{
	if (r->kind && r->seq == bl_new.seq) {
		/* a copy of the same record: the boots counted on either copy count */
		r->tries &= bl_new.tries;
		r->at = bl_new.at;
		return;
	}
	if (r->kind && !upd_newer(bl_new.seq, r->seq))
		return;
	XDATA_COPY(*r, bl_new);
}

/* take bl_new into the state */
static void bl_note(void)
{
	if (bl_k >= UPD_LG_KEPT)
		return;
	bl_take(&upd_lg.rec[bl_k]);
	if (!upd_lg.any || upd_newer(bl_new.seq, upd_lg.seq))
		upd_lg.seq = bl_new.seq;
	upd_lg.any = 1;
}

/* does bl_buf hold a committed record with a matching check */
static bool8_t bl_valid(void)
{
	static uint32_t XDATA have;

	if (bl_buf[UPD_BL_OFF_COMMIT] != UPD_BL_COMMIT)
		return 0;
	upd_get32(&have, bl_buf + UPD_BL_OFF_CHECK);
	if (CRC32_FINAL(crc32_buf(CRC32_INIT, bl_buf, UPD_BL_CHECKED)) != have)
		return 0;
	return 1;
}

/* does bl_buf read erased */
static bool8_t bl_blank(void)
{
	uint8_t k;

	for (k = 0; k < UPD_BL_REC_SIZE; k++) {
		if (bl_buf[k] != U8_MAX)
			return 0;
	}
	return 1;
}

#ifndef SILMA_UPD
/* scan the sector at bl_a into the state, bl_used, bl_top and bl_has */
static void bl_scan(void)
{
	bl_end = bl_a + UPDL_SECTOR;
	bl_used = bl_a;
	bl_has = 0;
	bl_top = 0;
	for (; bl_a < bl_end; bl_a += UPD_BL_REC_SIZE) {
		upd_fl_read(bl_a, bl_buf, UPD_BL_REC_SIZE);
		if (bl_blank())
			continue;
		bl_used = bl_a + UPD_BL_REC_SIZE;
		if (!bl_valid())
			continue;
		bl_decode();
		if (!bl_has || upd_newer(bl_new.seq, bl_top))
			bl_top = bl_new.seq;
		bl_has = 1;
		bl_note();
	}
}
#endif

/* is the second sector the active one (bl_* of the second sector, bl_*0 of the first) */
static bool8_t bl_second(void)
{
	if (!bl_has)
		return 0;
	if (!bl_has0 || upd_newer(bl_top, bl_top0))
		return 1;
	/* a tie: a finished copy; the one with room */
	if (bl_top == bl_top0 && bl_used < UPDL_LOG_START + (UPDL_SECTOR << 1))
		return 1;
	return 0;
}

/*
 * Two forms of one scan: the loader's reads the log in one go (its code is the one proven on the
 * boards, so it stays as it is), the image's goes slot by slot, because its main loop may not stand
 * still meanwhile. tests/host/test_svc_upd.c compares what the two make of the same logs.
 */
#ifndef SILMA_UPD
void upd_log_scan(void)
{
	upd_fill((uint8_t XDATA *)&upd_lg, 0, (uint8_t)sizeof(upd_lg));
	bl_a = UPDL_LOG_START;
	bl_scan();
	bl_used0 = bl_used;
	bl_top0 = bl_top;
	bl_has0 = bl_has;
	bl_a = UPDL_LOG_START + UPDL_SECTOR;
	bl_scan();
	/* active: the sector with the newest record; on a tie (a finished copy) the one with room
	 */
	upd_lg.active = UPDL_LOG_START;
	upd_lg.free = bl_used0;
	if (bl_second()) {
		upd_lg.active = UPDL_LOG_START + UPDL_SECTOR;
		upd_lg.free = bl_used;
	}
	if (upd_lg.free >= upd_lg.active + UPDL_SECTOR)
		upd_lg.free = 0;
}
#else
/* the scan of the sector at bl_a starts */
static void bl_begin(void)
{
	bl_end = bl_a + UPDL_SECTOR;
	bl_used = bl_a;
	bl_has = 0;
	bl_top = 0;
}

/* the slot at bl_a into the state, bl_used, bl_top and bl_has; bl_a goes on to the next one */
static void bl_slot(void)
{
	upd_fl_read(bl_a, bl_buf, UPD_BL_REC_SIZE);
	if (!bl_blank()) {
		bl_used = bl_a + UPD_BL_REC_SIZE;
		if (bl_valid()) {
			bl_decode();
			if (!bl_has || upd_newer(bl_new.seq, bl_top))
				bl_top = bl_new.seq;
			bl_has = 1;
			bl_note();
		}
	}
	bl_a += UPD_BL_REC_SIZE;
}

void upd_log_begin(void)
{
	upd_fill((uint8_t XDATA *)&upd_lg, 0, (uint8_t)sizeof(upd_lg));
	upd_lg.active = UPDL_LOG_START;
	bl_a = UPDL_LOG_START;
	bl_begin();
}

bool8_t upd_log_step(void)
{
	uint8_t k;

	/* a sector holds whole steps: the end of one is met between two steps */
	if (bl_a < bl_end) {
		for (k = 0; k < UPD_LOG_STEP; k++)
			bl_slot();
		return 1;
	}
	if (bl_end == UPDL_LOG_START + UPDL_SECTOR) {
		bl_used0 = bl_used;
		bl_top0 = bl_top;
		bl_has0 = bl_has;
		bl_begin();
		return 1;
	}
	upd_lg.free = bl_used0;
	if (bl_second()) {
		upd_lg.active = UPDL_LOG_START + UPDL_SECTOR;
		upd_lg.free = bl_used;
	}
	if (upd_lg.free >= upd_lg.active + UPDL_SECTOR)
		upd_lg.free = 0;
	return 0;
}

void upd_log_scan(void)
{
	upd_log_begin();
	while (upd_log_step())
		;
}
#endif

/* encode bl_new into bl_buf with its check, commit byte still erased */
static void bl_encode(void)
{
	static uint32_t XDATA c;

	upd_fill(bl_buf, U8_MAX, UPD_BL_REC_SIZE);
	bl_buf[UPD_BL_OFF_KIND] = bl_new.kind;
	bl_buf[UPD_BL_OFF_SEQ] = HI8(bl_new.seq);
	bl_buf[UPD_BL_OFF_SEQ + 1u] = LO8(bl_new.seq);
	bl_buf[UPD_BL_OFF_SLOT] = bl_new.slot;
	upd_put32(bl_buf + UPD_BL_OFF_ID, &bl_new.id);
	bl_buf[UPD_BL_OFF_TRIES] = bl_new.tries;
	c = CRC32_FINAL(crc32_buf(CRC32_INIT, bl_buf, UPD_BL_CHECKED));
	upd_put32(bl_buf + UPD_BL_OFF_CHECK, &c);
}

/* write bl_new at upd_lg.free and take it into the state; the slot is used up either way */
static uint8_t bl_put(uint8_t who)
{
	uint8_t r;

	bl_a = upd_lg.free;
	bl_new.at = bl_a;
	bl_encode();
	upd_lg.free = bl_a + UPD_BL_REC_SIZE;
	if (upd_lg.free == upd_lg.active + UPDL_SECTOR)
		upd_lg.free = 0;
	/* the record without its commit byte, then the commit byte alone */
	r = upd_prog(who, bl_a, bl_buf, UPD_BL_OFF_COMMIT);
	if (r != E_OK)
		return r;
	bl_buf[UPD_BL_OFF_COMMIT] = UPD_BL_COMMIT;
	r = upd_prog(who, bl_a + UPD_BL_OFF_COMMIT, bl_buf + UPD_BL_OFF_COMMIT, 1);
	if (r != E_OK)
		return r;
	bl_k = bl_index(bl_new.kind, bl_new.slot);
	bl_note();
	return E_OK;
}

/* the oldest kept entry not copied yet (bit k of @done: entry k copied); UPD_LG_KEPT for none */
static uint8_t bl_oldest(uint8_t done)
{
	uint8_t pick = UPD_LG_KEPT;
	uint8_t k;

	for (k = 0; k < UPD_LG_KEPT; k++) {
		if (!upd_lg.rec[k].kind || (done & upd_bit8(k)))
			continue;
		if (pick == UPD_LG_KEPT || upd_newer(upd_lg.rec[pick].seq, upd_lg.rec[k].seq))
			pick = k;
	}
	return pick;
}

/* the active sector is full: erase the other, copy the kept records into it, oldest first */
static uint8_t bl_switch(uint8_t who)
{
	static uint32_t XDATA other;
	uint8_t done = 0;
	uint8_t k;
	uint8_t res;

	other = UPDL_LOG_START;
	if (upd_lg.active == UPDL_LOG_START)
		other = UPDL_LOG_START + UPDL_SECTOR;
	if (!upd_blank(other, UPDL_SECTOR)) {
		res = upd_erase(who, other);
		if (res != E_OK)
			return res;
	}
	upd_lg.active = other;
	upd_lg.free = other;
	for (;;) {
		k = bl_oldest(done);
		if (k == UPD_LG_KEPT)
			return E_OK;
		done |= upd_bit8(k);
		XDATA_COPY(bl_new, upd_lg.rec[k]);
		res = bl_put(who);
		if (res != E_OK)
			return res;
	}
}

uint8_t upd_log_append(uint8_t who, uint8_t kind, uint8_t slot, uint32_t id)
{
	static struct upd_rec XDATA rec;
	uint8_t res = E_FLASH;
	uint8_t tries;

	/* the arguments into XDATA before the first call (none is used after one) */
	bl_who = who;
	rec.kind = kind;
	rec.slot = slot;
	rec.id = id;
	rec.tries = U8_MAX;
	if (bl_index(rec.kind, rec.slot) == UPD_LG_KEPT)
		return E_UPD_ALLOW;
	/* a spoiled slot (no commit) is skipped: one more slot before giving up */
	for (tries = 0; tries < APPEND_TRIES && res == E_FLASH; tries++) {
		if (!upd_lg.free) {
			res = bl_switch(bl_who);
			if (res != E_OK)
				return res;
		}
		rec.seq = 1u;
		if (upd_lg.any)
			rec.seq = (uint16_t)(upd_lg.seq + 1u);
		XDATA_COPY(bl_new, rec);
		res = bl_put(bl_who);
	}
	return res;
}

uint8_t upd_log_try(void)
{
	uint8_t t = upd_lg.rec[UPD_LG_INSTALLED].tries;
	uint8_t res;

	if (!upd_lg.rec[UPD_LG_INSTALLED].kind || !t)
		return E_OK;
	/* clear the lowest bit still set: one more boot counted, whatever a torn byte left */
	bl_buf[0] = (uint8_t)(t & (uint8_t)(t - 1u));
	res = upd_prog(UPD_W_INSTALLER, upd_lg.rec[UPD_LG_INSTALLED].at + UPD_BL_OFF_TRIES, bl_buf,
		       1);
	if (res == E_OK)
		upd_lg.rec[UPD_LG_INSTALLED].tries = bl_buf[0];
	return res;
}

uint8_t upd_tries_used(uint8_t tries)
{
	uint8_t n = 0;

	while (tries != U8_MAX) {
		tries |= (uint8_t)(tries + 1u);
		n++;
	}
	return n;
}
