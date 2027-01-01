// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Settings log decisions (spec/settings/README.md rules SL.*). Pure; host test
 * tests/host/test_settings_log.c cuts the power at every byte of every program and erase the plans
 * ask for.
 */
#include "lib/settings_log.h"

/* CRC-16/CCITT-FALSE (spec/settings/README.md "Layout"): polynomial 0x1021 */
#define SLOG_CRC_INIT 0xFFu /* both bytes */
#define SLOG_BITS     8u    /* bits per byte */

/*
 * serial-number arithmetic (SL.NEWEST): a is newer than b when a - b is in 1..SLOG_HALF - 1
 */
#define SLOG_HALF 0x8000u

/* the first record of a board gets this number */
#define SLOG_SEQ_FIRST 1u

/**
 * slog_crc16() - CRC-16/CCITT-FALSE of a byte run
 * @p: bytes
 * @n: count
 *
 * A byte at a time, without a table: the boot reads the whole log on the crystal clock, where the
 * bit loop took 3.4 ms a slot (spec/settings/README.md "Load time"). with x = the CRC's
 * high byte ^ the data byte and x ^= x >> 4, eight steps of the polynomial x^16 + x^12 + x^5 + 1
 * are CRC << 8 ^ x << 12 ^ x << 5 ^ x; host test against the bit loop from every state.
 *
 * Context: any.
 * Return: the CRC (check value of "123456789": 0x29B1).
 */
uint16_t slog_crc16(const uint8_t XDATA *p, uint8_t n)
{
	uint8_t hi = SLOG_CRC_INIT;
	uint8_t lo = SLOG_CRC_INIT;
	uint8_t x;

	while (n-- != 0u) {
		x = hi ^ *p++;
		x ^= (uint8_t)(x >> 4u);
		hi = (uint8_t)(lo ^ (uint8_t)(x << 4u) ^ (uint8_t)(x >> 3u));
		lo = (uint8_t)((uint8_t)(x << 5u) ^ x);
	}
	return (uint16_t)((uint16_t)hi << SLOG_BITS) | lo;
}

/**
 * slog_newer() - is sequence number a newer than b (rule SL.NEWEST)
 * @a: one number
 * @b: the other
 *
 * The rule's reference for the host tests; slog_scan_slot() writes it out (SDCC spill bytes), so
 * the firmware links it without a caller (AUTO m3-2b: kept, about 30 bytes of bank 6).
 *
 * Context: any.
 * Return: true when (a - b) mod 65536 is in 1..32767.
 */
bool slog_newer(uint16_t a, uint16_t b)
{
	uint16_t d = (uint16_t)(a - b);

	/* if-form: a returned compare would cost a bit of IRAM (SDCC spill bit) */
	if (d == 0u || d >= SLOG_HALF)
		return false;
	return true;
}

/* a big-endian 16-bit field of a slot */
#define GET16(b, at) ((uint16_t)((uint16_t)(b)[(at)] << SLOG_BITS) | (b)[(uint8_t)((at) + 1u)])

/* slog_scan_slot()'s scan (Context: main only; not reentrant) */
static struct slog_scan XDATA *volatile XDATA scan_cur; /* volatile: reloaded, never a spill */
static uint16_t XDATA scan_seq;                         /* its 16-bit scratch */
static uint16_t XDATA scan_d;

static uint16_t get16(const uint8_t XDATA *b, uint8_t at)
{
	return (uint16_t)((uint16_t)b[at] << SLOG_BITS) | b[at + 1u];
}

static void put16(uint8_t XDATA *b, uint8_t at, uint16_t v)
{
	b[at] = (uint8_t)(v >> SLOG_BITS);
	b[at + 1u] = (uint8_t)v;
}

static void slot_blank(uint8_t XDATA *b)
{
	uint8_t i;

	for (i = 0u; i < SLOG_SLOT_BYTES; i++)
		b[i] = SLOG_ERASED;
}

static bool slot_free(const uint8_t XDATA *b)
{
	uint8_t i;

	for (i = 0u; i < SLOG_SLOT_BYTES; i++) {
		if (b[i] != SLOG_ERASED)
			return false;
	}
	return true;
}

/**
 * slog_slot_kind() - what a slot holds
 * @b: the slot's SLOG_SLOT_BYTES bytes as read
 * @slot: its index in the sector (0 = header slot)
 *
 * Context: any.
 * Return: SLOG_SLOT_FREE, SLOG_SLOT_HEADER (slot 0 only), SLOG_SLOT_RECORD or SLOG_SLOT_EXT (slots
 * 1 on, rule SL.COMMIT) or SLOG_SLOT_USED.
 */
uint8_t slog_slot_kind(const uint8_t XDATA *b, uint8_t slot)
{
	if (slot_free(b))
		return SLOG_SLOT_FREE;
	if (!slot) {
		if (b[SLOG_H_MAGIC0] == SLOG_MAGIC0_V && b[SLOG_H_MAGIC1] == SLOG_MAGIC1_V &&
		    b[SLOG_H_FORMAT] == SLOG_FORMAT_V &&
		    get16(b, SLOG_H_CRC) == slog_crc16(b, SLOG_H_CRC))
			return SLOG_SLOT_HEADER;
		return SLOG_SLOT_USED;
	}
	if (b[SLOG_R_COMMIT] != SLOG_COMMIT_V || get16(b, SLOG_R_CRC) != slog_crc16(b, SLOG_R_CRC))
		return SLOG_SLOT_USED;
	if (b[SLOG_R_KIND] == SLOG_KIND_V)
		return SLOG_SLOT_RECORD;
	if (b[SLOG_R_KIND] == SLOG_KIND_EXT_V)
		return SLOG_SLOT_EXT;
	return SLOG_SLOT_USED;
}

/**
 * slog_ext_ok() - is a slot the extension of a record (rule SL.EXT)
 * @b: the bytes of the slot before the record
 * @seq: the record's sequence number; the record has payload version 2 or later
 *
 * Context: any.
 * Return: true when it is complete and has the record's number.
 */
bool slog_ext_ok(const uint8_t XDATA *b, uint16_t seq)
{
	/* any slot but 0: the slot before a record that has an extension is never the header */
	if (slog_slot_kind(b, 1u) != SLOG_SLOT_EXT)
		return false;
	if (get16(b, SLOG_R_SEQ) != seq)
		return false;
	return true;
}

/**
 * slog_scan_begin() - start a scan of both sectors
 * @s: scan state
 *
 * Context: any.
 */
void slog_scan_begin(struct slog_scan XDATA *s)
{
	uint8_t i;

	s->have = false;
	s->seq = 0u;
	s->sector = SLOG_SECTOR_NONE;
	s->slot = SLOG_NO_SLOT;
	s->version = 0u;
	for (i = 0u; i < SLOG_SECTORS; i++) {
		s->hdr_ok[i] = false;
		s->erases[i] = 0u;
		s->next[i] = 0u;
		s->records[i] = 0u;
	}
}

/**
 * slog_scan_slot() - take one slot of a scan
 * @s: scan state
 * @sector: 0 (A) or 1 (B)
 * @slot: 0..SLOG_SLOTS - 1, in increasing order within a sector
 * @b: the slot's bytes as read
 *
 * Context: main only; not reentrant (the scan pointer is static, scan_cur).
 */
void slog_scan_slot(struct slog_scan XDATA *s, uint8_t sector, uint8_t slot, const uint8_t XDATA *b)
{
	uint8_t k;

	scan_cur = s; /* kept in XDATA across the calls below: no SDCC spill bytes in IRAM */
	if (sector >= SLOG_SECTORS || slot >= SLOG_SLOTS)
		return;
	k = slog_slot_kind(b, slot);
	if (k == SLOG_SLOT_FREE)
		return;
	scan_cur->next[sector] = (uint8_t)(slot + 1u);
	if (k == SLOG_SLOT_HEADER) {
		scan_cur->hdr_ok[sector] = true;
		scan_seq = GET16(b, SLOG_H_ERASES); /* in two steps: no spill bytes */
		scan_cur->erases[sector] = scan_seq;
		return;
	}
	if (k != SLOG_SLOT_RECORD)
		return;
	scan_cur->records[sector]++;
	scan_seq = GET16(b, SLOG_R_SEQ);
	/* slog_newer() written out: no call with seq kept in registers (SDCC spill bytes) */
	if (scan_cur->have) {
		scan_d = (uint16_t)(scan_seq - scan_cur->seq);
		if (scan_d == 0u || scan_d >= SLOG_HALF)
			return;
	}
	scan_cur->have = true;
	scan_cur->seq = scan_seq;
	scan_cur->sector = sector;
	scan_cur->slot = slot;
	scan_cur->version = b[SLOG_R_VERSION];
}

/* the sector has its header and nothing after it */
#define SECTOR_CLEAN(s, x) ((s)->hdr_ok[(x)] && (s)->next[(x)] == 1u)

/**
 * slog_plan() - the next step: write a record, erase a sector, wait or nothing
 * @s: a complete scan of both sectors (after every write or erase the caller scans again)
 * @want: SLOG_WANT_SAVE (a record waits to be saved) | SLOG_WANT_DARK (the backlight has no PWM
 *        edges now, rule SL.ERASE)
 * @p: the step
 *
 * With SLOG_WANT_SAVE: a write into the active sector's next SLOG_SAVE_SLOTS free slots
 * (SL.APPEND), else into the first ones of a clean other sector (SL.SWITCH), else an erase of the
 * sector that does not hold the newest record in a dark window, else SLOG_OP_WAIT. Without it, in a
 * dark window: the erase that makes the spare sector clean again (SL.SPARE, SL.FIRST), else
 * nothing.
 *
 * Context: any.
 * Return: p->op.
 */
uint8_t slog_plan(const struct slog_scan XDATA *s, uint8_t want, struct slog_plan XDATA *p)
{
	/* no call and no pointer kept in registers across one: no SDCC spill bytes in IRAM */
	uint8_t act = SLOG_SECTOR_NONE;
	uint8_t other;
	uint8_t op = SLOG_OP_NONE;
	uint8_t sec = SLOG_SECTOR_NONE;
	uint8_t slot = SLOG_NO_SLOT;

	if (s->have)
		act = s->sector;
	else if (s->hdr_ok[0])
		act = 0u;
	else if (s->hdr_ok[1])
		act = 1u;
	other = (act == 1u) ? 0u : 1u;
	if (act == SLOG_SECTOR_NONE) {
		/* SL.FIRST: no sector can take a record: sector A first */
		if ((want & SLOG_WANT_DARK) != 0u) {
			op = SLOG_OP_ERASE;
			sec = 0u;
		} else if ((want & SLOG_WANT_SAVE) != 0u) {
			op = SLOG_OP_WAIT;
		}
	} else if ((want & SLOG_WANT_SAVE) != 0u) {
		if (s->hdr_ok[act] && s->next[act] < SLOG_SLOTS - SLOG_SAVE_SLOTS + 1u) {
			op = SLOG_OP_WRITE; /* SL.APPEND */
			sec = act;
			slot = s->next[act];
		} else if (SECTOR_CLEAN(s, other)) {
			op = SLOG_OP_WRITE; /* SL.SWITCH */
			sec = other;
			slot = 1u;
		} else if ((want & SLOG_WANT_DARK) != 0u) {
			op = SLOG_OP_ERASE;
			sec = other;
		} else {
			op = SLOG_OP_WAIT;
		}
	} else if ((want & SLOG_WANT_DARK) != 0u && !SECTOR_CLEAN(s, other)) {
		op = SLOG_OP_ERASE; /* SL.SPARE */
		sec = other;
	}
	p->op = op;
	p->sector = sec;
	p->slot = slot;
	p->seq = s->have ? (uint16_t)(s->seq + 1u) : SLOG_SEQ_FIRST;
	p->erases = (op == SLOG_OP_ERASE) ? (uint16_t)(s->erases[sec] + 1u) : 0u;
	return op;
}

/**
 * slog_record() - the bytes of a record or extension slot
 * @b: SLOG_SLOT_BYTES bytes out, commit byte 0x00 included (the caller programs it last)
 * @kind: SLOG_KIND_V: values 0-23, SLOG_KIND_EXT_V: values 24-47
 * @seq: sequence number, the same one in both
 * @values: all values of the save
 * @count: how many there are, SLOG_PAYLOAD to SLOG_VALUES; the bytes of the others stay 0xFF
 *
 * Context: any.
 */
void slog_record(uint8_t XDATA *b, uint8_t kind, uint16_t seq, const uint8_t XDATA *values,
		 uint8_t count)
{
	uint8_t i;

	slot_blank(b);
	b[SLOG_R_KIND] = kind;
	b[SLOG_R_VERSION] = SLOG_VERSION_V;
	put16(b, SLOG_R_SEQ, seq);
	if (kind == SLOG_KIND_EXT_V) {
		values += SLOG_PAYLOAD;
		count -= SLOG_PAYLOAD;
	} else {
		count = SLOG_PAYLOAD;
	}
	for (i = 0u; i < count; i++)
		b[SLOG_R_PAYLOAD + i] = values[i];
	put16(b, SLOG_R_CRC, slog_crc16(b, SLOG_R_CRC));
	b[SLOG_R_COMMIT] = SLOG_COMMIT_V;
}

#if SILMA_VGA_IN
/**
 * slog_vga() - the bytes of a slot of the analog input (rule SL.VGA)
 * @b: SLOG_SLOT_BYTES bytes out
 * @part: 0 ... SLOG_VGA_SLOTS - 1
 * @seq: the number of the save's record
 * @p: SLOG_PAYLOAD bytes to keep
 *
 * Context: any.
 */
void slog_vga(uint8_t XDATA *b, uint8_t part, uint16_t seq, const uint8_t XDATA *p)
{
	uint8_t i;

	slot_blank(b);
	b[SLOG_R_KIND] = SLOG_KIND_VGA_V + part;
	b[SLOG_R_VERSION] = SLOG_VERSION_V;
	put16(b, SLOG_R_SEQ, seq);
	for (i = 0u; i < SLOG_PAYLOAD; i++)
		b[SLOG_R_PAYLOAD + i] = p[i];
	put16(b, SLOG_R_CRC, slog_crc16(b, SLOG_R_CRC));
	b[SLOG_R_COMMIT] = SLOG_COMMIT_V;
}

/**
 * slog_vga_ok() - is a slot this part of a save
 * @b: the slot's bytes as read
 * @part: 0 ... SLOG_VGA_SLOTS - 1
 * @seq: the number of the save's record
 *
 * Context: any.
 * Return: true when it is complete and has the record's number.
 */
bool slog_vga_ok(const uint8_t XDATA *b, uint8_t part, uint16_t seq)
{
	if (b[SLOG_R_KIND] != SLOG_KIND_VGA_V + part || b[SLOG_R_COMMIT] != SLOG_COMMIT_V)
		return false;
	if (get16(b, SLOG_R_SEQ) != seq)
		return false;
	if (get16(b, SLOG_R_CRC) != slog_crc16(b, SLOG_R_CRC))
		return false;
	return true;
}
#endif

/**
 * slog_header() - the bytes of a sector header (slot 0)
 * @b: SLOG_SLOT_BYTES bytes out
 * @erases: erase count of the sector
 *
 * Context: any.
 */
void slog_header(uint8_t XDATA *b, uint16_t erases)
{
	slot_blank(b);
	b[SLOG_H_MAGIC0] = SLOG_MAGIC0_V;
	b[SLOG_H_MAGIC1] = SLOG_MAGIC1_V;
	b[SLOG_H_FORMAT] = SLOG_FORMAT_V;
	put16(b, SLOG_H_ERASES, erases);
	put16(b, SLOG_H_CRC, slog_crc16(b, SLOG_H_CRC));
}

/**
 * slog_piece() - one program piece of a slot write, in program order (SL.ORDER, FL.PIECE)
 * @i: piece index 0..SLOG_PIECES - 1
 * @off: first byte of the piece in the slot (out)
 * @len: its length (out)
 *
 * Bytes 0 to SLOG_R_COMMIT - 1 in pieces of at most SLOG_PIECE_BYTES, then the commit byte alone;
 * the caller reads each piece back before the next one.
 *
 * Context: any.
 * Return: false past the last piece.
 */
bool slog_piece(uint8_t i, uint8_t XDATA *off, uint8_t XDATA *len)
{
	uint8_t at;

	if (i >= SLOG_PIECES)
		return false;
	if (i == SLOG_PIECES - 1u) {
		*off = SLOG_R_COMMIT;
		*len = 1u;
		return true;
	}
	at = (uint8_t)(i * SLOG_PIECE_BYTES);
	*off = at;
	*len = (uint8_t)((SLOG_R_COMMIT - at < SLOG_PIECE_BYTES) ? SLOG_R_COMMIT - at :
								   SLOG_PIECE_BYTES);
	return true;
}
