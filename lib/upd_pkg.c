// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware update: the package check (spec/update/package.md UP.P.CHECK) and the live slot check
 * (spec/update/boot.md UP.B.CRC), which the loader and the image's updater both link. The
 * installer with its LZSS decoder is lib/upd_inst.c (loader only); it shares the record walk and
 * the bank check of this file through lib/upd_int.h.
 *
 * Internal RAM: none. Every value that lives across a call is an XDATA object of fixed address, a
 * function uses its arguments only before its first call, and a 32-bit sum takes a constant where
 * it can (SDCC spills a value held across a call, or a wide sum of two variables, to internal RAM,
 * which the image has none of).
 */
#include "lib/upd.h"
#include "lib/upd_int.h"
#include "lib/crc32.h"
#include "lib/xcopy.h"

/* The package head fields read with one record-header read */
STATIC_ASSERT(UPD_LE(UPD_PK_OFF_NREC + 1u, UPD_REC_HDR_SIZE), "package head fits the head buffer");
STATIC_ASSERT(UPD_LE(UPD_HDR_MAX, U8_MAX), "an image header is indexed with one byte");

/* the high nibble of a bank's last code address byte */
#define UPD_NIBBLE 4u
#define UPD_LOW4   0x0Fu

/* Sector numbers (one byte each: 4 KB sectors of a 1 MB part) of the live slot */
#define UPD_BANK_SECS (1u << (UPD_BANK_SHIFT - UPD_SEC_SHIFT))
#define UPD_SEC(a)    ((uint8_t)((a) >> UPD_SEC_SHIFT))
#define UPD_LIVE_S1   UPD_SEC(UPDL_LIVE_START + UPDL_LIVE_SIZE - 1u)
STATIC_ASSERT(UPD_EQ(UPDL_SECTOR, 1UL << UPD_SEC_SHIFT), "sector shift");
STATIC_ASSERT(UPD_EQ(UPDL_BANK, 1UL << UPD_BANK_SHIFT), "bank shift");
STATIC_ASSERT(UPD_EQ(UPDL_BANK, (UPDL_SECTOR * UPD_BANK_SECS)), "sectors per bank");
STATIC_ASSERT(UPD_LE(UPDL_LAST_BANK + 1u, UPD_BANK_SECS), "bank sectors fit one byte");
STATIC_ASSERT(UPD_EQ((UPDL_LIVE_START >> UPD_BANK_SHIFT), UPDL_HOME_BANK) &&
		      UPD_EQ((UPDL_LIVE_START & (UPDL_BANK - 1u)), 0u),
	      "live slot starts at the home bank");
STATIC_ASSERT(UPD_LE(UPDL_LAST_BANK, ((UPDL_LIVE_START + UPDL_LIVE_SIZE - 1u) >> UPD_BANK_SHIFT)),
	      "the last bank starts inside the live slot");

/* High byte of the last code address of a whole bank */
#define UPD_TOP_FULL HI8(UPD_CODE_TOP - 1u)

#ifdef SILMA_UPD
/* the image keeps its per-call values in the work arena (lib/upd_int.h struct upd_work) */
WORK_ARENA_FITS(struct upd_work);
#define upd_hb_len (UPD_WORK->pkg.hb_len)
#define upd_head   (UPD_WORK->pkg.head)
#define upd_b4     (UPD_WORK->pkg.b4)
#define upd_v32    (UPD_WORK->pkg.v32)
#define upd_c32    (UPD_WORK->pkg.c32)
#define upd_ra     (UPD_WORK->pkg.ra)
#define upd_slot   (UPD_WORK->pkg.slot)
#define upd_end    (UPD_WORK->pkg.end)
#define upd_lim    (UPD_WORK->pkg.lim)
#else
struct upd_pkg XDATA upd_pk;

/* shared with the installer (lib/upd_int.h) */
uint8_t XDATA upd_hb[UPD_HDR_MAX];
uint8_t XDATA upd_ro;
uint32_t XDATA upd_base;
struct upd_recinfo XDATA upd_reck;
/* the image header's length with the CRC; the head of a package or record and a 4-byte field */
static uint8_t XDATA upd_hb_len;
static uint8_t XDATA upd_head[UPD_REC_HDR_SIZE];
static uint8_t XDATA upd_b4[UPD_CRC_SIZE];
/* a 32-bit field read and a CRC computed, compared once both are in */
static uint32_t XDATA upd_v32;
static uint32_t XDATA upd_c32;
/* record walk: address of the next record header */
static uint32_t XDATA upd_ra;
/* package walk: slot, end of the records, last address a record header may start at */
static uint8_t XDATA upd_slot;
static uint32_t XDATA upd_end;
static uint32_t XDATA upd_lim;
#endif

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
uint32_t upd_bank_base(uint8_t bank)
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
	return (uint8_t)((last << UPD_NIBBLE) | UPD_LOW4);
}

/* first address of the code area of the bank row at offset @ro of header @h */
uint16_t upd_code_at(const uint8_t XDATA *h, uint8_t ro)
{
	if (h[ro + UPD_ROW_OFF_START] == U8_MAX)
		return UPD_CODE_START;
	return U16(h[ro + UPD_ROW_OFF_START], 0u);
}

/* bytes of the code area of the bank row at offset @ro of header @h */
uint16_t upd_code_len(const uint8_t XDATA *h, uint8_t ro)
{
	return (uint16_t)(U16(h[ro + UPD_ROW_OFF_END], U8_MAX) + 1u - upd_code_at(h, ro));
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
		/* the code begins at 0x7000 only behind the home bank, whose header is there */
		top = upd_hb[upd_ro + UPD_ROW_OFF_START];
		if (top != U8_MAX && (top != HI8(UPD_CODE_LOW) || !i))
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
void upd_rec_find(uint8_t k)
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
	if (upd_reck.method != UPD_METHOD_STORED && upd_reck.method != UPD_METHOD_LZSS &&
	    upd_reck.method != UPD_METHOD_DEFLATE)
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
	    upd_reck.addr != upd_code_at(upd_pk.hdr, upd_ro) ||
	    upd_reck.raw > upd_code_len(upd_pk.hdr, upd_ro))
		return 0;
	return 1;
}

/* the package head at upd_pk.base: magic, format, length, loader version */
static uint8_t upd_head_ok(void)
{
	upd_fl_read(upd_pk.base, upd_head, UPD_REC_HDR_SIZE);
	upd_fl_read(upd_pk.base + UPD_PK_OFF_LEN, upd_b4, UPD_CRC_SIZE);
	upd_get32(&upd_pk.total, upd_b4);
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

uint8_t upd_pkg_head(uint8_t slot)
{
	uint8_t r;

	upd_slot = slot;
	upd_pk.base = upd_slot_base(upd_slot);
	r = upd_head_ok();
	if (r != E_OK)
		return r;
	upd_fl_read(upd_pk.base + UPD_PK_OFF_IMAGE, upd_hb, UPD_HDR_MAX);
	r = upd_hdr_ok();
	if (r != E_OK)
		return r;
	xdata_copy(upd_pk.hdr, upd_hb, UPD_HDR_MAX);
	upd_pk.hdr_n = upd_hb_len;
	upd_get32(&upd_pk.id, &upd_hb[upd_hb_len - UPD_CRC_SIZE]);
	return E_OK;
}

uint8_t upd_pkg_check(uint8_t slot)
{
	static uint8_t XDATA n;
	static uint8_t XDATA k;
	uint8_t r;

	r = upd_pkg_head(slot);
	if (r != E_OK)
		return r;
	n = upd_head[UPD_PK_OFF_NREC];
	upd_end = upd_pk.base + upd_pk.total;
	upd_end -= UPD_CRC_SIZE;
	upd_fl_read(upd_end, upd_b4, UPD_CRC_SIZE);
	upd_get32(&upd_v32, upd_b4);
	upd_c32 = upd_pk.total - UPD_CRC_SIZE;
	upd_c32 = upd_crc(upd_pk.base, upd_c32);
	if (upd_c32 != upd_v32)
		return E_UPD_PKG;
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
bool8_t upd_bank_ok(const uint8_t XDATA *h)
{
	static const uint8_t XDATA *XDATA hp;

	hp = h;
	upd_base = upd_bank_base(hp[upd_ro + UPD_ROW_OFF_BANK]);
	upd_get32(&upd_v32, &hp[UPD_IH_OFF_COMMON_CRC]);
	upd_c32 = upd_crc(upd_base, UPD_COMMON_SIZE);
	if (upd_c32 != upd_v32)
		return 0;
	upd_get32(&upd_v32, &hp[upd_ro + UPD_ROW_OFF_CRC]);
	upd_c32 = upd_crc(upd_base + upd_code_at(hp, upd_ro), upd_code_len(hp, upd_ro));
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
