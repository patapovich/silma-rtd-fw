// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware update: the installer with its LZSS decoder (spec/update/boot.md UP.B.INST, package.md
 * UP.P.LZSS), loader only; the deflate decoder is lib/upd_inflate.c. A decoder reads its
 * back-references from the flash it has just programmed, so it needs no window buffer: only the
 * bytes not yet programmed (at most UPD_PROG_MAX) sit in XDATA. It installs the package
 * lib/upd_pkg.c checked (upd_pk) and walks its records with that file's helpers (lib/upd_int.h).
 *
 * Internal RAM: none (as lib/upd_pkg.c: fixed XDATA state, arguments used before the first call).
 */
#include "lib/upd.h"
#include "lib/upd_int.h"
#include "lib/xcopy.h"

/* bytes read per call from a staging slot */
#define UPD_IN_CHUNK 32u

/* First flag bit of an LZSS group (least significant bit first) */
#define LZ_FIRST_BIT 0x01u

/*
 * LZSS match: the second byte's low nibble is the length, its high nibble the distance's
 * low bits
 */
#define LZ_NIBBLE 4u
#define LZ_LOW4   0x0Fu

/* the common area record of the package */
static struct upd_recinfo XDATA upd_rec0;
/* out_back()'s flash address */
static uint32_t XDATA upd_oa;

/* decoder state: input reader on the staging slot, output pending bytes of the live slot */
static uint32_t XDATA lz_in;
static uint16_t XDATA lz_left;
static uint8_t XDATA lz_ibuf[UPD_IN_CHUNK];
static uint8_t XDATA lz_ipos;
static uint8_t XDATA lz_ilen;
static uint32_t XDATA out_base;
static uint32_t XDATA out_at;
static uint16_t XDATA out_done;
static uint8_t XDATA out_err;
static uint8_t XDATA out_buf[UPD_PROG_MAX];
static uint8_t XDATA out_old[UPD_PROG_MAX];
/* nothing is written: the walk before the first erase (UP.P.DRY) */
static bool8_t XDATA out_dry;

/* shared with the deflate decoder (lib/upd_int.h) */
bool8_t XDATA upd_bad;
uint16_t XDATA upd_out_n;

/* ---- decoder */

uint8_t upd_in_get(void)
{
	uint8_t k;

	if (lz_ipos == lz_ilen) {
		if (!lz_left) {
			upd_bad = 1;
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

bool8_t upd_in_more(void)
{
	if (lz_left || lz_ipos != lz_ilen)
		return 1;
	return 0;
}

static void out_flush(void)
{
	uint8_t k = (uint8_t)(upd_out_n - out_done);

	if (k && out_err == E_OK) {
		out_err = upd_prog(UPD_W_INSTALLER, out_at, out_buf, k);
		if (out_err != E_OK)
			upd_bad = 1; /* a decoder stops at once */
	}
	/* a constant step: only the last flush of a record is short */
	out_at += UPD_PROG_MAX;
	out_done = upd_out_n;
}

void upd_out_put(uint8_t b)
{
	if (out_dry) {
		upd_out_n++;
		return;
	}
	out_buf[upd_out_n - out_done] = b;
	upd_out_n++;
	if (upd_out_n - out_done == UPD_PROG_MAX)
		out_flush();
}

/*
 * the bytes from @pos on that one read of the flash gives into out_old: at most @n, only the ones
 * programmed already; their number (0: the byte at @pos is still pending in out_buf)
 */
static uint8_t out_back(uint16_t pos, uint8_t n)
{
	if (pos >= out_done)
		return 0;
	if (n > UPD_PROG_MAX)
		n = UPD_PROG_MAX;
	if (n > out_done - pos)
		n = (uint8_t)(out_done - pos);
	upd_oa = out_base + pos;
	upd_fl_read(upd_oa, out_old, n);
	return n;
}

void upd_out_copy(uint16_t dist, uint16_t len)
{
	static uint16_t XDATA pos;
	static uint16_t XDATA left;
	static uint8_t XDATA k;
	static uint8_t XDATA i;

	if (dist > upd_out_n || len > upd_reck.raw - upd_out_n) {
		upd_bad = 1;
		return;
	}
	if (out_dry) {
		upd_out_n += len;
		return;
	}
	pos = upd_out_n - dist;
	left = len;
	while (left && !upd_bad) {
		k = out_back(pos, left > U8_MAX ? U8_MAX : LO8(left));
		if (!k) {
			upd_out_put(out_buf[pos - out_done]);
			pos++;
			left--;
			continue;
		}
		for (i = 0; i < k; i++)
			upd_out_put(out_old[i]);
		pos += k;
		left -= k;
	}
}

/* one LZSS match of the record upd_reck */
static void lz_match(void)
{
	uint8_t b0 = upd_in_get();
	uint8_t b1 = upd_in_get();

	upd_out_copy((uint16_t)(((uint16_t)b0 << LZ_NIBBLE) | (b1 >> LZ_NIBBLE)) + 1u,
		     (uint8_t)((b1 & LZ_LOW4) + UPD_LZ_MIN));
}

/* the stored bytes of the record upd_reck */
static void out_stored(void)
{
	while (upd_out_n < upd_reck.raw && !upd_bad)
		upd_out_put(upd_in_get());
}

/* the LZSS groups of the record upd_reck */
static void out_lzss(void)
{
	static uint8_t XDATA flags;
	static uint8_t XDATA bit;

	bit = 0;
	while (upd_out_n < upd_reck.raw && !upd_bad) {
		if (!bit) {
			flags = upd_in_get();
			bit = LZ_FIRST_BIT;
		}
		if (flags & bit)
			upd_out_put(upd_in_get());
		else
			lz_match();
		bit <<= 1;
	}
}

/* write the record upd_reck (or a stored copy of a flash range) to @dst; the area reads erased */
static uint8_t upd_unpack(uint32_t dst)
{
	out_base = dst;
	out_at = dst;
	lz_in = upd_reck.data;
	lz_left = upd_reck.stored;
	lz_ipos = 0;
	lz_ilen = 0;
	upd_bad = 0;
	upd_out_n = 0;
	out_done = 0;
	out_err = E_OK;
	if (upd_reck.method == UPD_METHOD_STORED)
		out_stored();
	else if (upd_reck.method == UPD_METHOD_LZSS)
		out_lzss();
	else
		upd_inflate();
	if (!out_dry)
		out_flush();
	if (out_err != E_OK)
		return out_err;
	if (upd_bad || upd_out_n != upd_reck.raw || upd_in_more())
		return E_UPD_PKG;
	return E_OK;
}

/* UP.P.DRY: decode every record of upd_pk and write nothing; E_OK when every stream is whole */
static uint8_t upd_dry(void)
{
	static uint8_t XDATA k;
	uint8_t r = E_OK;

	out_dry = 1;
	for (k = 0; k <= upd_pk.hdr[UPD_IH_OFF_NBANKS] && r == E_OK; k++) {
		upd_rec_find(k);
		/* the package check has compared the lengths of a stored record */
		if (upd_reck.method != UPD_METHOD_STORED)
			r = upd_unpack(0);
	}
	out_dry = 0;
	return r;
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
		r = upd_clear(upd_base + upd_code_at(upd_pk.hdr, upd_ro),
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
	return upd_unpack(upd_base + upd_code_at(upd_pk.hdr, upd_ro));
}

uint8_t upd_install(void)
{
	static uint8_t XDATA i;
	uint8_t k;
	uint8_t r;

	/* UP.L1B.GUARD before anything is written: keys still at the old place, nothing installed
	 */
	/* cppcheck-suppress knownConditionTrueFalse ; false on a board without a key place */
	if (UPD_KEYS_STOP())
		return E_UPD_KEYS;
	r = upd_dry();
	if (r != E_OK)
		return r;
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
