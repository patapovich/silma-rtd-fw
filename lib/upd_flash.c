// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware update: the allow lists of the loader and the updater (spec/update/layout.md
 * UP.L.ALLOW) and the checked flash writes every other part of lib/upd uses. The lists come from
 * the board's update layout (build/board/<board>/upd_layout.h, generated); neither holds a sector
 * of bank 0, the HDCP key sector or the settings sectors (tests/host/test_update_layout.py checks
 * the rows against the board flash map, the static asserts below the generated values). Layout L1b:
 * the live slot holds the old key place of layout L0, whose erase waits for the key guard.
 */
#include "lib/upd.h"
#include "lib/upd_int.h"
#include "lib/crc32.h"

/* The loader's own bank and the key sector stay outside every list (UP.LOADER, UP.L1B.KEYS) */
STATIC_ASSERT(UPD_LE(UPDL_LOADER_START + UPDL_LOADER_SIZE, UPDL_LIVE_START), "live slot in bank 0");
STATIC_ASSERT(UPD_LE(UPDL_LIVE_START + UPDL_LIVE_SIZE, UPDL_STAGE_B_START),
	      "staging B in the live slot");
STATIC_ASSERT(UPD_LE(UPDL_STAGE_B_START + UPDL_STAGE_B_SIZE, UPDL_STAGE_A_START),
	      "staging A in staging B");
/* the log lies above the live slot, between the staging slots or behind them (UP.L.TLOG) */
STATIC_ASSERT(UPD_LE(UPDL_LIVE_START + UPDL_LIVE_SIZE, UPDL_LOG_START), "log in the live slot");
STATIC_ASSERT(UPD_APART(UPDL_LOG_START, UPDL_LOG_SIZE, UPDL_STAGE_B_START, UPDL_STAGE_B_SIZE),
	      "log in staging B");
STATIC_ASSERT(UPD_APART(UPDL_LOG_START, UPDL_LOG_SIZE, UPDL_STAGE_A_START, UPDL_STAGE_A_SIZE),
	      "log in staging A");
#ifdef UPDL_KEYS_START
STATIC_ASSERT(UPD_LE(UPDL_LIVE_START + UPDL_LIVE_SIZE, UPDL_KEYS_START), "keys in the live slot");
STATIC_ASSERT(UPD_APART(UPDL_KEYS_START, UPDL_SECTOR, UPDL_LOG_START, UPDL_LOG_SIZE),
	      "key sector in the log");
STATIC_ASSERT(UPD_APART(UPDL_KEYS_START, UPDL_SECTOR, UPDL_STAGE_A_START, UPDL_STAGE_A_SIZE),
	      "key sector in staging A");
STATIC_ASSERT(UPD_APART(UPDL_KEYS_START, UPDL_SECTOR, UPDL_STAGE_B_START, UPDL_STAGE_B_SIZE),
	      "key sector in staging B");
/* the old key place (UP.L1B.GUARD) is one live slot sector; the KSV lies inside a sector */
STATIC_ASSERT(UPD_LE(UPDL_LIVE_START, UPDL_OLD_KEYS_START) &&
		      UPD_LE(UPDL_OLD_KEYS_START + UPDL_SECTOR, UPDL_LIVE_START + UPDL_LIVE_SIZE),
	      "old key place outside the live slot");
STATIC_ASSERT(UPD_LE(UPDL_KSV_AT + UPDL_KSV_LEN, UPDL_SECTOR), "KSV inside the key sector");
STATIC_ASSERT(((UPDL_KEYS_START | UPDL_OLD_KEYS_START) & (UPDL_SECTOR - 1u)) == 0u,
	      "the key places are whole sectors");
#endif
STATIC_ASSERT(UPD_EQ(UPDL_LOG_SIZE, UPDL_SECTOR << 1), "the log is two sectors");
STATIC_ASSERT(UPD_EQ(UPDL_PAGE % UPD_PROG_MAX, 0u), "an aligned program crosses no page");

/* Valid sequence span: a record newer than another is ahead by 1..UPD_SEQ_SPAN */
#define UPD_SEQ_SPAN (U16_MAX >> 1)

#ifdef SILMA_UPD
/* the image keeps its per-call values in the work arena (lib/upd_int.h struct upd_work) */
#define upd_wa (UPD_WORK->fl.wa)
#define upd_wn (UPD_WORK->fl.wn)
#define upd_wc (UPD_WORK->fl.wc)
#else
static uint8_t XDATA upd_chunk[UPD_CHUNK];
static uint8_t XDATA upd_back[UPD_PROG_MAX];
/* range walks: address, bytes left, CRC register */
static uint32_t XDATA upd_wa;
static uint32_t XDATA upd_wn;
static uint32_t XDATA upd_wc;
#endif

bool8_t upd_newer(uint16_t a, uint16_t b)
{
	if ((uint16_t)(a - b - 1u) < UPD_SEQ_SPAN)
		return 1;
	return 0;
}

/*
 * Both targets keep a uint32_t least significant byte first (SDCC's 8051 port and the host); the
 * byte stores keep SDCC from building the value in a 4-byte internal RAM temporary. test_upd
 * checks both against the shift form.
 */
void upd_get32(uint32_t XDATA *v, const uint8_t XDATA *p)
{
	uint8_t XDATA *d = (uint8_t XDATA *)v;

	d[3] = p[0];
	d[2] = p[1];
	d[1] = p[2];
	d[0] = p[3];
}

void upd_put32(uint8_t XDATA *p, const uint32_t XDATA *v)
{
	const uint8_t XDATA *s = (const uint8_t XDATA *)v;

	p[0] = s[3];
	p[1] = s[2];
	p[2] = s[1];
	p[3] = s[0];
}

void upd_fill(uint8_t XDATA *p, uint8_t v, uint8_t n)
{
	uint8_t i;

	for (i = 0; i < n; i++)
		p[i] = v;
}

/* (C type): a bit of a byte by the low bits of its number */
#define BIT_M 7u

uint8_t upd_bit8(uint8_t k)
{
	return (uint8_t)(1u << (k & BIT_M));
}

/* Every range of the lists is whole sectors: the checks compare sector numbers (one byte each) */
#define UPD_PART_SIZE (1UL << 20)
STATIC_ASSERT(UPD_EQ(UPDL_SECTOR, 1UL << UPD_SEC_SHIFT), "sector shift");
STATIC_ASSERT(((UPDL_LIVE_START | UPDL_LIVE_SIZE | UPDL_STAGE_A_START | UPDL_STAGE_A_SIZE |
		UPDL_STAGE_B_START | UPDL_STAGE_B_SIZE | UPDL_LOG_START | UPDL_LOG_SIZE) &
	       (UPDL_SECTOR - 1u)) == 0u,
	      "list ranges are whole sectors");
STATIC_ASSERT(UPD_LE(UPDL_STAGE_A_START + UPDL_STAGE_A_SIZE, UPD_PART_SIZE),
	      "lists inside the part");

#define UPD_SEC(a) ((uint8_t)((a) >> UPD_SEC_SHIFT))

/* first and last sector of the range being checked */
static uint8_t XDATA upd_s0;
static uint8_t XDATA upd_s1;

/* are sectors upd_s0..upd_s1 inside the list range of sectors @lo..@hi */
static bool8_t upd_in(uint8_t lo, uint8_t hi)
{
	if (upd_s0 < lo || upd_s1 > hi)
		return 0;
	return 1;
}

bool8_t upd_allowed(uint8_t who, uint32_t a, uint16_t n)
{
	if (!n || (who != UPD_W_INSTALLER && who != UPD_W_UPDATER) || a >= UPD_PART_SIZE)
		return 0;
	upd_wa = a + n - 1u;
	if (upd_wa >= UPD_PART_SIZE)
		return 0;
	upd_s0 = UPD_SEC(a);
	upd_s1 = UPD_SEC(upd_wa);
	if (upd_in(UPD_SEC(UPDL_LOG_START), UPD_SEC(UPDL_LOG_START + UPDL_LOG_SIZE - 1u)))
		return 1;
	if (who == UPD_W_INSTALLER)
		return upd_in(UPD_SEC(UPDL_LIVE_START),
			      UPD_SEC(UPDL_LIVE_START + UPDL_LIVE_SIZE - 1u));
	if (upd_in(UPD_SEC(UPDL_STAGE_A_START),
		   UPD_SEC(UPDL_STAGE_A_START + UPDL_STAGE_A_SIZE - 1u)))
		return 1;
	return upd_in(UPD_SEC(UPDL_STAGE_B_START),
		      UPD_SEC(UPDL_STAGE_B_START + UPDL_STAGE_B_SIZE - 1u));
}

uint8_t upd_erase(uint8_t who, uint32_t a)
{
	if ((a & (UPDL_SECTOR - 1u)) || !upd_allowed(who, a, UPDL_SECTOR))
		return E_UPD_ALLOW;
	/* the sector check compares one byte: a 32-bit compare costs internal RAM in SDCC */
	/* cppcheck-suppress knownConditionTrueFalse ; false on a board without a key place */
	if (who == UPD_W_INSTALLER && UPD_OLD_KEYS(a) && UPD_KEYS_STOP())
		return E_UPD_KEYS;
	if (upd_fl_erase(a) != E_OK)
		return E_FLASH;
	if (!upd_blank(a, UPDL_SECTOR))
		return E_FLASH;
	return E_OK;
}

/* upd_same() - E_OK when the @n bytes at flash address @a are the ones of @p */
static uint8_t upd_same(uint32_t a, const uint8_t XDATA *p, uint8_t n)
{
	uint8_t i;

	upd_fl_read(a, upd_back, n);
	for (i = 0; i < n; i++) {
		if (upd_back[i] != p[i])
			return E_FLASH;
	}
	return E_OK;
}

/*
 * The write is on the deepest call chain of an image with the updater, and SDCC pushes what stays
 * live across it: the read back has its own function, so that nothing of it is live here.
 */
uint8_t upd_prog(uint8_t who, uint32_t a, const uint8_t XDATA *p, uint8_t n)
{
	if (!n || n > UPD_PROG_MAX || (uint8_t)((LO8(a) & (UPD_PROG_MAX - 1u)) + n) > UPD_PROG_MAX)
		return E_UPD_ALLOW;
	if (!upd_allowed(who, a, n))
		return E_UPD_ALLOW;
	if (upd_fl_prog(a, p, n) != E_OK)
		return E_FLASH;
	return upd_same(a, p, n);
}

/* the next chunk of the walk upd_wa / upd_wn into upd_chunk; its length (0 at the end) */
static uint8_t upd_walk(void)
{
	uint8_t k = UPD_CHUNK;

	/* constant steps only: a 32-bit sum of two variables takes internal RAM in SDCC */
	if (upd_wn < UPD_CHUNK) {
		k = LO8(upd_wn);
		upd_wn = 0;
	} else {
		upd_wn -= UPD_CHUNK;
	}
	if (k)
		upd_fl_read(upd_wa, upd_chunk, k);
	upd_wa += UPD_CHUNK;
	return k;
}

uint32_t upd_crc(uint32_t a, uint32_t n)
{
	uint8_t k;

	upd_wa = a;
	upd_wn = n;
	upd_wc = CRC32_INIT;
	for (;;) {
		k = upd_walk();
		if (!k)
			break;
		upd_wc = crc32_buf(upd_wc, upd_chunk, k);
	}
	return CRC32_FINAL(upd_wc);
}

bool8_t upd_blank(uint32_t a, uint32_t n)
{
	uint8_t k;
	uint8_t i;

	upd_wa = a;
	upd_wn = n;
	for (;;) {
		k = upd_walk();
		if (!k)
			return 1;
		for (i = 0; i < k; i++) {
			if (upd_chunk[i] != U8_MAX)
				return 0;
		}
	}
}
