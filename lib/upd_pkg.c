// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware update: the package check (spec/update/package.md UP.P.CHECK), the live slot check
 * (spec/update/boot.md UP.B.CRC) and the installer with its LZSS decoder (UP.B.INST, UP.P.LZSS).
 * The decoder reads its back-references from the flash it has just programmed, so it needs no
 * window buffer: only the bytes not yet programmed (at most UPD_PROG_MAX) sit in XDATA.
 *
 * Internal RAM: none. Every value that lives across a call is an XDATA object of fixed address, a
 * function uses its arguments only before its first call, and a 32-bit sum takes a constant where
 * it can (SDCC spills a value held across a call, or a wide sum of two variables, to internal RAM,
 * which the image has none of).
 */
#include "lib/upd.h"
#include "lib/crc32.h"
#include "lib/xcopy.h"

/* Bytes read per call from a staging slot */
#define UPD_IN_CHUNK 32u

/* The package head fields read with one record-header read */
STATIC_ASSERT(UPD_LE(UPD_PK_OFF_NREC + 1u, UPD_REC_HDR_SIZE), "package head fits the head buffer");
STATIC_ASSERT(UPD_LE(UPD_HDR_MAX, U8_MAX), "an image header is indexed with one byte");

/* First flag bit of an LZSS group (least significant bit first) */
#define LZ_FIRST_BIT 0x01u

/* LZSS match: the second byte's low nibble is the length, its high nibble the distance's low bits
 */
#define LZ_NIBBLE 4u
#define LZ_LOW4   0x0Fu

/* Sector numbers (one byte each: 4 KB sectors of a 1 MB part) of the live slot */
#define UPD_SEC_SHIFT  12u
#define UPD_BANK_SHIFT 16u
#define UPD_BANK_SECS  16u
#define UPD_SEC(a)     ((uint8_t)((a) >> UPD_SEC_SHIFT))
#define UPD_LIVE_S1    UPD_SEC(UPDL_LIVE_START + UPDL_LIVE_SIZE - 1u)
STATIC_ASSERT(UPD_EQ(UPDL_SECTOR, 1UL << UPD_SEC_SHIFT), "sector shift");
STATIC_ASSERT(UPD_EQ(UPDL_BANK, 1UL << UPD_BANK_SHIFT), "bank shift");
STATIC_ASSERT(UPD_EQ(UPDL_BANK, (UPDL_SECTOR * UPD_BANK_SECS)), "sectors per bank");
STATIC_ASSERT(UPD_LE(UPDL_LAST_BANK + 1u, UPD_BANK_SECS), "bank sectors fit one byte");
STATIC_ASSERT(UPD_EQ((UPDL_LIVE_START >> UPD_BANK_SHIFT), UPDL_HOME_BANK) &&
		      UPD_EQ((UPDL_LIVE_START & (UPDL_BANK - 1u)), 0u),
	      "live slot starts at the home bank");
STATIC_ASSERT(UPD_LE(UPDL_LAST_BANK, ((UPDL_LIVE_START + UPDL_LIVE_SIZE - 1u) >> UPD_BANK_SHIFT)),
	      "the last bank starts inside the live slot");

/* High byte of the last code address of a whole bank; the live image header's address */
#define UPD_TOP_FULL HI8(UPD_CODE_TOP - 1u)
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

struct upd_pkg XDATA upd_pk;

/* the image header being checked (a package's or the live slot's) and its length with the CRC */
static uint8_t XDATA upd_hb[UPD_HDR_MAX];
static uint8_t XDATA upd_hb_len;
static uint8_t XDATA upd_head[UPD_REC_HDR_SIZE];
/* a 32-bit field read and a CRC computed, compared once both are in */
static uint32_t XDATA upd_v32;
static uint32_t XDATA upd_c32;
/* record walk: address of the next record header, the common area record, the current record */
static uint32_t XDATA upd_ra;
static struct upd_recinfo XDATA upd_rec0;
static struct upd_recinfo XDATA upd_reck;
/* package walk: slot, end of the records, last address a record header may start at */
static uint8_t XDATA upd_slot;
static uint32_t XDATA upd_end;
static uint32_t XDATA upd_lim;
/* bank row being worked on: its offset in the header, its bank's first address */
static uint8_t XDATA upd_ro;
static uint32_t XDATA upd_base;

/* decoder state: input reader on the staging slot, output pending bytes of the live slot */
static uint32_t XDATA lz_in;
static uint16_t XDATA lz_left;
static uint8_t XDATA lz_ibuf[UPD_IN_CHUNK];
static uint8_t XDATA lz_ipos;
static uint8_t XDATA lz_ilen;
static bool8_t XDATA lz_bad;
static uint32_t XDATA out_base;
static uint32_t XDATA out_at;
static uint16_t XDATA out_n;
static uint16_t XDATA out_done;
static uint8_t XDATA out_err;
static uint8_t XDATA out_buf[UPD_PROG_MAX];
static uint8_t XDATA out_one[1];

uint32_t upd_slot_base(uint8_t slot)
{
	if (slot == UPD_SLOT_B)
		return UPDL_STAGE_B_START;
	return UPDL_STAGE_A_START;
}

static uint32_t upd_slot_size(uint8_t slot)
{
	if (slot == UPD_SLOT_B)
		return UPDL_STAGE_B_SIZE;
	return UPDL_STAGE_A_SIZE;
}

/* first address of bank @bank */
static uint32_t upd_bank_base(uint8_t bank)
{
	return (uint32_t)bank << UPD_BANK_SHIFT;
}

/*
 * High byte of the last code address bank @bank may use in the live slot (0xFD, lower for a bank
 * the live slot ends inside); 0 when the bank is not a live slot bank.
 */
static uint8_t upd_bank_top(uint8_t bank)
{
	uint8_t last;

	if (bank < UPDL_HOME_BANK || bank > UPDL_LAST_BANK)
		return 0;
	/* the bank's last sector inside the live slot gives the high nibble of its last address */
	last = (uint8_t)(UPD_LIVE_S1 - bank * UPD_BANK_SECS);
	if (last >= UPD_BANK_SECS - 1u)
		return UPD_TOP_FULL;
	return (uint8_t)((last << LZ_NIBBLE) | LZ_LOW4);
}

/* bytes of the code area of the bank row at offset @ro of header @h */
static uint16_t upd_code_len(const uint8_t XDATA *h, uint8_t ro)
{
	return (uint16_t)(U16(h[ro + UPD_ROW_OFF_END], U8_MAX) + 1u - UPD_CODE_START);
}

/* does bank row @i of upd_hb repeat the bank of an earlier row */
static bool8_t upd_row_dup(uint8_t i)
{
	uint8_t bank = upd_hb[UPD_IH_OFF_ROWS + i * UPD_ROW_SIZE + UPD_ROW_OFF_BANK];
	uint8_t j;

	for (j = 0; j < i; j++) {
		if (upd_hb[UPD_IH_OFF_ROWS + j * UPD_ROW_SIZE + UPD_ROW_OFF_BANK] == bank)
			return 1;
	}
	return 0;
}

/* check the image header in upd_hb (magic, format, CRC, board, chip, home bank, bank rows) */
static uint8_t upd_hdr_ok(void)
{
	uint8_t n = upd_hb[UPD_IH_OFF_NBANKS];
	uint8_t i;
	uint8_t top;

	if (upd_hb[0] != UPD_IH_MAGIC0 || upd_hb[1] != UPD_IH_MAGIC1 ||
	    upd_hb[2] != UPD_IH_MAGIC2 || upd_hb[3] != UPD_IH_MAGIC3 ||
	    upd_hb[UPD_IH_OFF_FORMAT] != UPD_IH_FORMAT || !n || n > UPD_MAX_BANKS)
		return E_UPD_PKG;
	upd_hb_len = (uint8_t)(UPD_IH_OFF_ROWS + n * UPD_ROW_SIZE);
	upd_get32(&upd_v32, &upd_hb[upd_hb_len]);
	upd_c32 = CRC32_FINAL(crc32_buf(CRC32_INIT, upd_hb, upd_hb_len));
	upd_hb_len += UPD_CRC_SIZE;
	if (upd_c32 != upd_v32)
		return E_UPD_PKG;
	if (upd_hb[UPD_IH_OFF_BOARD] != UPDL_BOARD_ID || upd_hb[UPD_IH_OFF_CHIP] != UPDL_CHIP_ID ||
	    upd_hb[UPD_IH_OFF_HOME] != UPDL_HOME_BANK || upd_hb[UPD_IH_OFF_ROWS] != UPDL_HOME_BANK)
		return E_UPD_ID;
	for (i = 0; i < upd_hb[UPD_IH_OFF_NBANKS]; i++) {
		upd_ro = (uint8_t)(UPD_IH_OFF_ROWS + i * UPD_ROW_SIZE);
		top = upd_bank_top(upd_hb[upd_ro + UPD_ROW_OFF_BANK]);
		if (!top || upd_hb[upd_ro + UPD_ROW_OFF_END] > top ||
		    upd_hb[upd_ro + UPD_ROW_OFF_END] < HI8(UPD_CODE_START))
			return E_UPD_ID;
		if (upd_row_dup(i))
			return E_UPD_ID;
	}
	return E_OK;
}

/* read the record header at upd_ra into upd_reck; upd_ra moves to the next record */
static void upd_rec_next(void)
{
	upd_fl_read(upd_ra, upd_head, UPD_REC_HDR_SIZE);
	upd_reck.bank = upd_head[UPD_REC_OFF_BANK];
	upd_reck.addr = U16(upd_head[UPD_REC_OFF_ADDR], upd_head[UPD_REC_OFF_ADDR + 1u]);
	upd_reck.raw = U16(upd_head[UPD_REC_OFF_RAW], upd_head[UPD_REC_OFF_RAW + 1u]);
	upd_reck.stored = U16(upd_head[UPD_REC_OFF_STORED], upd_head[UPD_REC_OFF_STORED + 1u]);
	upd_reck.method = upd_head[UPD_REC_OFF_METHOD];
	upd_ra += UPD_REC_HDR_SIZE;
	upd_reck.data = upd_ra;
	upd_ra += upd_reck.stored;
}

/* upd_ra at the first record (the common area) of the package upd_pk */
static void upd_rec_first(void)
{
	upd_ra = upd_pk.base + UPD_PK_OFF_IMAGE;
	upd_ra += upd_pk.hdr_n;
}

/* record @k of the checked package upd_pk into upd_reck (0: the common area, k: bank row k - 1) */
static void upd_rec_find(uint8_t k)
{
	static uint8_t XDATA left;

	left = k;
	upd_rec_first();
	upd_rec_next();
	while (left) {
		upd_rec_next();
		left--;
	}
}

/* is upd_reck a well-formed record number @k of the package (method, bank, address, length) */
static bool8_t upd_rec_ok(uint8_t k)
{
	if (upd_reck.method != UPD_METHOD_STORED && upd_reck.method != UPD_METHOD_LZSS)
		return 0;
	if (upd_reck.method == UPD_METHOD_STORED && upd_reck.stored != upd_reck.raw)
		return 0;
	if (!k) {
		if (upd_reck.bank != UPDL_HOME_BANK || upd_reck.addr ||
		    upd_reck.raw > UPD_COMMON_SIZE)
			return 0;
		return 1;
	}
	upd_ro = (uint8_t)(UPD_IH_OFF_ROWS + (k - 1u) * UPD_ROW_SIZE);
	if (upd_reck.bank != upd_pk.hdr[upd_ro + UPD_ROW_OFF_BANK] ||
	    upd_reck.addr != UPD_CODE_START || upd_reck.raw > upd_code_len(upd_pk.hdr, upd_ro))
		return 0;
	return 1;
}

/* the package head at upd_pk.base: magic, format, length, loader version */
static uint8_t upd_head_ok(void)
{
	upd_fl_read(upd_pk.base, upd_head, UPD_REC_HDR_SIZE);
	upd_fl_read(upd_pk.base + UPD_PK_OFF_LEN, out_buf, UPD_CRC_SIZE);
	upd_get32(&upd_pk.total, out_buf);
	upd_v32 = upd_slot_size(upd_slot);
	if (upd_head[0] != UPD_PK_MAGIC0 || upd_head[1] != UPD_PK_MAGIC1 ||
	    upd_head[2] != UPD_PK_MAGIC2 || upd_head[3] != UPD_PK_MAGIC3 ||
	    upd_head[UPD_PK_OFF_FORMAT] != UPD_PK_FORMAT || upd_pk.total > upd_v32 ||
	    upd_pk.total < UPD_PK_OFF_IMAGE + UPD_CRC_SIZE)
		return E_UPD_PKG;
	upd_pk.flags = upd_head[UPD_PK_OFF_FLAGS];
	if (upd_head[UPD_PK_OFF_LOADER] > UPD_LOADER_VERSION)
		return E_UPD_ID;
	return E_OK;
}

uint8_t upd_pkg_check(uint8_t slot)
{
	static uint8_t XDATA n;
	static uint8_t XDATA k;
	uint8_t r;

	upd_slot = slot;
	upd_pk.base = upd_slot_base(upd_slot);
	r = upd_head_ok();
	if (r != E_OK)
		return r;
	n = upd_head[UPD_PK_OFF_NREC];
	upd_end = upd_pk.base + upd_pk.total;
	upd_end -= UPD_CRC_SIZE;
	upd_fl_read(upd_end, out_buf, UPD_CRC_SIZE);
	upd_get32(&upd_v32, out_buf);
	upd_c32 = upd_pk.total - UPD_CRC_SIZE;
	upd_c32 = upd_crc(upd_pk.base, upd_c32);
	if (upd_c32 != upd_v32)
		return E_UPD_PKG;
	upd_fl_read(upd_pk.base + UPD_PK_OFF_IMAGE, upd_hb, UPD_HDR_MAX);
	r = upd_hdr_ok();
	if (r != E_OK)
		return r;
	xdata_copy(upd_pk.hdr, upd_hb, UPD_HDR_MAX);
	upd_pk.hdr_n = upd_hb_len;
	upd_get32(&upd_pk.id, &upd_hb[upd_hb_len - UPD_CRC_SIZE]);
	if (n != upd_pk.hdr[UPD_IH_OFF_NBANKS] + 1u)
		return E_UPD_PKG;
	upd_lim = upd_end - UPD_REC_HDR_SIZE;
	upd_rec_first();
	for (k = 0; k < n; k++) {
		if (upd_ra > upd_lim)
			return E_UPD_PKG;
		upd_rec_next();
		if (upd_ra > upd_end || !upd_rec_ok(k))
			return E_UPD_PKG;
	}
	if (upd_ra != upd_end)
		return E_UPD_PKG;
	return E_OK;
}

/* do the common area and the code area of bank row upd_ro of header @h match their CRCs */
static bool8_t upd_bank_ok(const uint8_t XDATA *h)
{
	static const uint8_t XDATA *XDATA hp;

	hp = h;
	upd_base = upd_bank_base(hp[upd_ro + UPD_ROW_OFF_BANK]);
	upd_get32(&upd_v32, &hp[UPD_IH_OFF_COMMON_CRC]);
	upd_c32 = upd_crc(upd_base, UPD_COMMON_SIZE);
	if (upd_c32 != upd_v32)
		return 0;
	upd_get32(&upd_v32, &hp[upd_ro + UPD_ROW_OFF_CRC]);
	upd_c32 = upd_crc(upd_base + UPD_CODE_START, upd_code_len(hp, upd_ro));
	if (upd_c32 != upd_v32)
		return 0;
	return 1;
}

uint8_t upd_live_check(bool8_t full, uint32_t XDATA *id)
{
	static bool8_t XDATA all;
	static uint32_t XDATA *XDATA idp;
	static uint8_t XDATA i;
	uint8_t r;

	all = full;
	idp = id;
	upd_fl_read(UPD_LIVE_HDR, upd_hb, UPD_HDR_MAX);
	r = upd_hdr_ok();
	if (r != E_OK)
		return r;
	upd_get32(idp, &upd_hb[upd_hb_len - UPD_CRC_SIZE]);
	if (!all)
		return E_OK;
	for (i = 0; i < upd_hb[UPD_IH_OFF_NBANKS]; i++) {
		upd_ro = (uint8_t)(UPD_IH_OFF_ROWS + i * UPD_ROW_SIZE);
		if (!upd_bank_ok(upd_hb))
			return E_UPD_PKG;
	}
	return E_OK;
}

/* ---- decoder */

static uint8_t lz_get(void)
{
	uint8_t k;

	if (lz_ipos == lz_ilen) {
		if (!lz_left) {
			lz_bad = 1;
			return 0;
		}
		k = UPD_IN_CHUNK;
		if (lz_left < UPD_IN_CHUNK)
			k = LO8(lz_left);
		upd_fl_read(lz_in, lz_ibuf, k);
		/* a constant step: after a short (last) chunk the address is not used again */
		lz_in += UPD_IN_CHUNK;
		lz_left -= k;
		lz_ipos = 0;
		lz_ilen = k;
	}
	return lz_ibuf[lz_ipos++];
}

static void out_flush(void)
{
	uint8_t k = (uint8_t)(out_n - out_done);

	if (k && out_err == E_OK)
		out_err = upd_prog(UPD_W_INSTALLER, out_at, out_buf, k);
	/* a constant step: only the last flush of a record is short */
	out_at += UPD_PROG_MAX;
	out_done = out_n;
}

static void out_put(uint8_t b)
{
	out_buf[out_n - out_done] = b;
	out_n++;
	if (out_n - out_done == UPD_PROG_MAX)
		out_flush();
}

/* byte @pos of the record's output: still pending, or read back from the flash */
static uint8_t out_back(uint16_t pos)
{
	if (pos >= out_done)
		return out_buf[pos - out_done];
	upd_v32 = out_base + pos;
	upd_fl_read(upd_v32, out_one, 1);
	return out_one[0];
}

/* one LZSS match of the record upd_reck; 0 when it reaches before the start or past the end */
static bool8_t lz_match(void)
{
	static uint16_t XDATA dist;
	static uint8_t XDATA len;
	uint8_t b0 = lz_get();
	uint8_t b1 = lz_get();

	dist = (uint16_t)(((uint16_t)b0 << LZ_NIBBLE) | (b1 >> LZ_NIBBLE)) + 1u;
	len = (uint8_t)((b1 & LZ_LOW4) + UPD_LZ_MIN);
	if (dist > out_n || len > upd_reck.raw - out_n)
		return 0;
	while (len) {
		out_put(out_back(out_n - dist));
		len--;
	}
	return 1;
}

/* write the record upd_reck (or a stored copy of a flash range) to @dst; the area reads erased */
static uint8_t upd_unpack(uint32_t dst)
{
	static uint8_t XDATA flags;
	static uint8_t XDATA bit;

	out_base = dst;
	out_at = dst;
	lz_in = upd_reck.data;
	lz_left = upd_reck.stored;
	lz_ipos = 0;
	lz_ilen = 0;
	lz_bad = 0;
	out_n = 0;
	out_done = 0;
	out_err = E_OK;
	flags = 0;
	bit = 0;
	while (out_n < upd_reck.raw && !lz_bad && out_err == E_OK) {
		if (upd_reck.method == UPD_METHOD_STORED) {
			out_put(lz_get());
			continue;
		}
		if (!bit) {
			flags = lz_get();
			bit = LZ_FIRST_BIT;
		}
		if (flags & bit)
			out_put(lz_get());
		else if (!lz_match())
			lz_bad = 1;
		bit <<= 1;
	}
	out_flush();
	if (out_err != E_OK)
		return out_err;
	if (lz_bad || lz_left || lz_ipos != lz_ilen)
		return E_UPD_PKG;
	return E_OK;
}

/* erase the sectors of [a, a + n) that do not read erased; @n whole sectors */
static uint8_t upd_clear(uint32_t a, uint16_t n)
{
	static uint32_t XDATA at;
	static uint8_t XDATA left;
	uint8_t r;

	at = a;
	left = (uint8_t)(n >> UPD_SEC_SHIFT);
	while (left) {
		if (!upd_blank(at, UPDL_SECTOR)) {
			r = upd_erase(UPD_W_INSTALLER, at);
			if (r != E_OK)
				return r;
		}
		at += UPDL_SECTOR;
		left--;
	}
	return E_OK;
}

/* does the live slot already hold the header of upd_pk (read into upd_hb) */
static bool8_t upd_hdr_same(void)
{
	uint8_t i;

	for (i = 0; i < upd_pk.hdr_n; i++) {
		if (upd_hb[i] != upd_pk.hdr[i])
			return 0;
	}
	return 1;
}

/*
 * erase and write bank row upd_ro (number @i) of upd_pk at upd_base; the common area comes from
 * the package for the first row and from the bank of the row before (already checked) otherwise
 */
static uint8_t upd_bank_write(uint8_t i)
{
	static uint8_t XDATA row;
	uint8_t r;

	row = i;
	r = upd_clear(upd_base, UPD_HDR_AT);
	if (r == E_OK && upd_base != UPDL_HOME_BANK * UPDL_BANK)
		r = upd_clear(upd_base + UPD_HDR_AT, UPDL_SECTOR);
	if (r == E_OK)
		r = upd_clear(upd_base + UPD_CODE_START,
			      (uint16_t)((upd_code_len(upd_pk.hdr, upd_ro) + UPDL_SECTOR - 1u) &
					 ~(UPDL_SECTOR - 1u)));
	if (r != E_OK)
		return r;
	XDATA_COPY(upd_reck, upd_rec0);
	if (row) {
		upd_reck.data = upd_bank_base(upd_pk.hdr[upd_ro - UPD_ROW_SIZE + UPD_ROW_OFF_BANK]);
		upd_reck.stored = upd_rec0.raw;
		upd_reck.method = UPD_METHOD_STORED;
	}
	r = upd_unpack(upd_base);
	if (r != E_OK)
		return r;
	upd_rec_find((uint8_t)(row + 1u));
	return upd_unpack(upd_base + UPD_CODE_START);
}

uint8_t upd_install(void)
{
	static uint8_t XDATA i;
	uint8_t k;
	uint8_t r;

	/* UP.L1B.GUARD before anything is written: keys still at the old place, nothing installed
	 */
	if (upd_keys_guard() != E_OK)
		return E_UPD_KEYS;
	/* a slot without a valid header is never started: invalidate it before the first bank */
	upd_fl_read(UPD_LIVE_HDR, upd_hb, UPD_HDR_MAX);
	if (!upd_hdr_same()) {
		r = upd_clear(UPD_LIVE_HDR, UPDL_SECTOR);
		if (r != E_OK)
			return r;
	}
	upd_rec_find(0);
	XDATA_COPY(upd_rec0, upd_reck);
	for (i = 0; i < upd_pk.hdr[UPD_IH_OFF_NBANKS]; i++) {
		upd_ro = (uint8_t)(UPD_IH_OFF_ROWS + i * UPD_ROW_SIZE);
		if (upd_bank_ok(upd_pk.hdr))
			continue;
		r = upd_bank_write(i);
		if (r != E_OK)
			return r;
		upd_ro = (uint8_t)(UPD_IH_OFF_ROWS + i * UPD_ROW_SIZE);
		if (!upd_bank_ok(upd_pk.hdr))
			return E_FLASH;
	}
	/* the header last (UP.B.INST), unless the slot already holds it */
	if (upd_hdr_same())
		return E_OK;
	for (i = 0; i < upd_pk.hdr_n; i += UPD_PROG_MAX) {
		k = (uint8_t)(upd_pk.hdr_n - i);
		if (k > UPD_PROG_MAX)
			k = UPD_PROG_MAX;
		r = upd_prog(UPD_W_INSTALLER, UPD_LIVE_HDR + i, &upd_pk.hdr[i], k);
		if (r != E_OK)
			return r;
	}
	return E_OK;
}
