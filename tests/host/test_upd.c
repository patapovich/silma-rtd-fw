// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the firmware update core (lib/upd*.c, spec/update/) on a fake 1 MB NOR part:
 * program ANDs bits, erase sets a sector to 0xFF; a power cut at any program or erase leaves it
 * torn (part of the bytes, or a half-erased sector) or done, and ends the boot there (longjmp).
 *
 *   - CRC-32 table against the polynomial, the check value of "123456789"
 *   - allow lists (layout L1b): the installer and the updater never reach bank 0, the HDCP key
 *     sector (0xBF000), the settings sectors or each other's ranges
 *   - the key guard (UP.L1B.GUARD) on a made-up key sector: the installer erases the old key place
 *     (0x5F000) only when it reads erased or the L1b place holds a KSV of 20 ones and the places
 *     differ; it reads both through upd_fl_key_byte() only; an install on a board whose keys are
 *     still at the old place writes nothing and the running image keeps starting
 *   - package check: good, corrupt, another board, a newer loader, an erased slot
 *   - a coded record that is no whole stream, in a package with every CRC right: the installer
 *     refuses it before the first erase (UP.P.DRY), and so does it or the bank's CRC with a random
 *     bit of the coded bytes changed; the old image keeps running
 *   - installs compared byte for byte with tools/fwpkg.py's unpack (tests/host/gen_upd_vectors.py)
 *   - the boot flow: fresh board, first update (the running image's package staged first, decision
 *     D8), a new image that never confirms (3 tries, BAD, fallback), a corrupt slot, no fallback
 *     package, the log switching sectors
 *   - power-cut fuzz: a cut at every program / erase of a step (sampled; UPD_FULL=1 every one),
 *     torn and done, then boots without cuts: every image the loader starts is whole, the end state
 *     is the expected image, nothing outside the writer's ranges changes
 *
 * test_upd_t is the same test for rtd2556t_97: its log lies behind staging A, and its flash holds
 * no key, so the key guard's parts stay out (UP.L.TLOG, UP.L.NOKEY).
 *
 * usage: test_upd VECTOR_DIR (the output of tests/host/gen_upd_vectors.py)
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lib/upd.h"
#include "lib/crc32.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#include "tests/host/expect.h"

#define FLASH_SIZE 0x100000u
#define MAX_OPS    200000
#define ACT_LOADER 1
#define ACT_IMAGE  2
#define SETTLE     5

struct blob {
	uint8_t *data;
	long len;
};

struct ref {
	uint32_t id;
	int n;
	uint8_t bank[UPD_MAX_BANKS];
	const uint8_t *bytes[UPD_MAX_BANKS];
	struct blob file;
};

static uint8_t nor[FLASH_SIZE];
static uint8_t keep[FLASH_SIZE];
static uint8_t snap[FLASH_SIZE];
static int actor;
static long n_ops;
static long cut_at;
static int cut_done;
static int cut_hit;
static long outside;
static uint32_t rng_state = 1;
static jmp_buf power;
static uint32_t crash_id;
static int log_ops;
static unsigned char op_kind[MAX_OPS + 1];

static struct ref r_old, r_new, r_stored;
static struct blob p_old, p_new, p_corrupt, p_board2, p_newldr, p_stored;
static struct blob p_lowhome, p_lowodd, p_lowrec, p_newlz, p_kinds;
#define lg upd_lg
#define pk upd_pk

static uint32_t rnd(void)
{
	rng_state = rng_state * 1103515245u + 12345u;
	return rng_state >> 8;
}

static int in(uint32_t a, uint32_t n, uint32_t lo, uint32_t size)
{
	return a >= lo && a + n <= lo + size;
}

/* the test's own copy of the ranges each writer may change (layout L1b) */
static int may_write(uint32_t a, uint32_t n)
{
	if (in(a, n, UPDL_LOG_START, UPDL_LOG_SIZE))
		return 1;
	if (actor == ACT_LOADER)
		return in(a, n, UPDL_LIVE_START, UPDL_LIVE_SIZE);
	return in(a, n, UPDL_STAGE_A_START, UPDL_STAGE_A_SIZE) ||
	       in(a, n, UPDL_STAGE_B_START, UPDL_STAGE_B_SIZE);
}

static int updatable(uint32_t a)
{
	return in(a, 1, UPDL_LOG_START, UPDL_LOG_SIZE) ||
	       in(a, 1, UPDL_LIVE_START, UPDL_LIVE_SIZE) ||
	       in(a, 1, UPDL_STAGE_A_START, UPDL_STAGE_A_SIZE) ||
	       in(a, 1, UPDL_STAGE_B_START, UPDL_STAGE_B_SIZE);
}

#ifdef UPDL_KEYS_START
/*
 * key guard: reads through upd_fl_key_byte(), those outside the two key sectors, upd_fl_read() of
 * the key sector
 */
static long key_reads;
static long key_reads_bad;
static long key_sector_reads;
#endif

/* ---- the platform primitives on the fake part */

void upd_fl_read(uint32_t a, uint8_t *buf, uint16_t n)
{
	if (a + n > FLASH_SIZE) {
		EXPECT(0, "read past the part: 0x%06X + %u", a, n);
		memset(buf, 0xFF, n);
		return;
	}
#ifdef UPDL_KEYS_START
	if (a < UPDL_KEYS_START + UPDL_SECTOR && a + n > UPDL_KEYS_START)
		key_sector_reads++;
#endif
	memcpy(buf, nor + a, n);
}

static int recording;

#ifdef UPDL_KEYS_START
static int key_place(uint32_t a)
{
	return in(a, 1, UPDL_KEYS_START, UPDL_SECTOR) || in(a, 1, UPDL_OLD_KEYS_START, UPDL_SECTOR);
}

uint8_t upd_fl_key_byte(uint32_t a)
{
	key_reads++;
	if (!key_place(a)) {
		key_reads_bad++;
		return 0xFF;
	}
	return nor[a];
}
#endif

static void note_op(uint32_t a, int erase)
{
	n_ops++;
	if (recording && n_ops <= MAX_OPS)
		op_kind[n_ops] = (unsigned char)(erase                                   ? 1 :
						 in(a, 1, UPDL_LOG_START, UPDL_LOG_SIZE) ? 2 :
											   0);
	if (in(a, 1, UPDL_LOG_START, UPDL_LOG_SIZE))
		log_ops++;
}

uint8_t upd_fl_erase(uint32_t a)
{
	uint32_t i;

	note_op(a, 1);
	if (!may_write(a, UPDL_SECTOR) || a % UPDL_SECTOR) {
		outside++;
		return E_FLASH;
	}
	if (n_ops == cut_at && !cut_done) {
		for (i = 0; i < UPDL_SECTOR; i++)
			nor[a + i] = (rnd() & 1u) ? 0xFF : (uint8_t)(nor[a + i] & rnd());
		cut_hit = 1;
		longjmp(power, 1);
	}
	memset(nor + a, 0xFF, UPDL_SECTOR);
	if (n_ops == cut_at) {
		cut_hit = 1;
		longjmp(power, 1);
	}
	return E_OK;
}

uint8_t upd_fl_prog(uint32_t a, const uint8_t *buf, uint8_t n)
{
	uint8_t i;
	uint8_t h = n / 2u;

	note_op(a, 0);
	if (!may_write(a, n)) {
		outside++;
		return E_FLASH;
	}
	if (n_ops == cut_at && !cut_done) {
		for (i = 0; i < h; i++)
			nor[a + i] &= buf[i];
		nor[a + h] &= (uint8_t)(buf[h] | rnd());
		cut_hit = 1;
		longjmp(power, 1);
	}
	for (i = 0; i < n; i++)
		nor[a + i] &= buf[i];
	if (n_ops == cut_at) {
		cut_hit = 1;
		longjmp(power, 1);
	}
	return E_OK;
}

/* ---- vectors */

static struct blob load(const char *dir, const char *name)
{
	char path[512];
	struct blob b = { 0, 0 };
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "test_upd: cannot open %s\n", path);
		exit(2);
	}
	fseek(f, 0, SEEK_END);
	b.len = ftell(f);
	fseek(f, 0, SEEK_SET);
	b.data = malloc((size_t)b.len);
	if (!b.data || fread(b.data, 1, (size_t)b.len, f) != (size_t)b.len) {
		fprintf(stderr, "test_upd: cannot read %s\n", path);
		exit(2);
	}
	fclose(f);
	return b;
}

static uint32_t be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void load_ref(struct ref *r, const char *dir, const char *name)
{
	const long step = 1 + (long)UPDL_BANK; /* a bank byte and the bank */
	long at;
	const uint8_t *h;

	r->file = load(dir, name);
	r->n = 0;
	for (at = 0; r->file.len - at >= step; at += step) {
		r->bank[r->n] = r->file.data[at];
		r->bytes[r->n] = r->file.data + at + 1;
		r->n++;
	}
	h = r->bytes[0] + UPD_HDR_AT;
	r->id = be32(h + UPD_IH_OFF_ROWS + UPD_ROW_SIZE * h[UPD_IH_OFF_NBANKS]);
}

/* ---- board */

#ifdef UPDL_KEYS_START
/*
 * a made-up key sector at @a (random bytes, a KSV of @ones one bits at its offset): no real key
 * byte is in this test
 */
static void fake_keys(uint32_t a, int ones)
{
	uint32_t i;
	int k;
	int pos;

	for (i = 0; i < UPDL_SECTOR; i++)
		nor[a + i] = (uint8_t)rnd();
	memset(nor + a + UPDL_KSV_AT, 0, UPDL_KSV_LEN);
	/* even bits first, then odd ones: 20 ones read 0x55 in every byte */
	for (k = 0; k < ones; k++) {
		pos = k < 20 ? 2 * k : 2 * (k - 20) + 1;
		nor[a + UPDL_KSV_AT + (uint32_t)(pos / 8)] |= (uint8_t)(1u << (pos % 8));
	}
}
#endif

/* a board after the key move: made-up keys at the L1b place */
static void board_fresh(const struct ref *img)
{
	uint32_t i;
	int k;

	memset(nor, 0xFF, sizeof(nor));
	for (i = 0; i < FLASH_SIZE; i++) {
		/* the loader (bank 0), the key sector, the settings and the unused rest hold data
		 */
		if (!updatable(i))
			nor[i] = (uint8_t)rnd();
	}
#ifdef UPDL_KEYS_START
	fake_keys(UPDL_KEYS_START, UPDL_KSV_ONES);
#endif
	for (k = 0; k < img->n; k++)
		memcpy(nor + (uint32_t)img->bank[k] * UPDL_BANK, img->bytes[k], UPDL_BANK);
	memcpy(keep, nor, sizeof(nor));
	crash_id = 0;
}

/* the gaps between the update's ranges, in address order (layout L1b) */
static const uint32_t gap[][2] = {
	{ 0, UPDL_LIVE_START },
	{ UPDL_LIVE_START + UPDL_LIVE_SIZE, UPDL_STAGE_B_START },
#if UPDL_LOG_START < UPDL_STAGE_A_START
	{ UPDL_STAGE_B_START + UPDL_STAGE_B_SIZE, UPDL_LOG_START },
	{ UPDL_LOG_START + UPDL_LOG_SIZE, UPDL_STAGE_A_START },
	{ UPDL_STAGE_A_START + UPDL_STAGE_A_SIZE, FLASH_SIZE },
#else
	{ UPDL_STAGE_B_START + UPDL_STAGE_B_SIZE, UPDL_STAGE_A_START },
	{ UPDL_STAGE_A_START + UPDL_STAGE_A_SIZE, UPDL_LOG_START },
	{ UPDL_LOG_START + UPDL_LOG_SIZE, FLASH_SIZE },
#endif
};

static long protected_diff(void)
{
	long d = 0;
	unsigned int g;

	for (g = 0; g < ARRAY_SIZE(gap); g++) {
		if (gap[g][1] > gap[g][0] &&
		    memcmp(nor + gap[g][0], keep + gap[g][0], gap[g][1] - gap[g][0]))
			d++;
	}
	return d;
}

static const struct ref *ref_of(uint32_t id)
{
	if (id == r_old.id)
		return &r_old;
	if (id == r_new.id)
		return &r_new;
	if (id == r_stored.id)
		return &r_stored;
	return 0;
}

/* the live slot holds every byte of image @id that the loader could run */
static int live_whole(uint32_t id)
{
	const struct ref *r = ref_of(id);
	uint32_t base;
	int k;

	if (!r)
		return 0;
	for (k = 0; k < r->n; k++) {
		base = (uint32_t)r->bank[k] * UPDL_BANK;
		if (memcmp(nor + base, r->bytes[k], UPD_CODE_TOP))
			return 0;
	}
	return 1;
}

static int started_bad;

/* one power-on: the loader, then the image it starts (which confirms unless it is crash_id) */
static int boot(uint32_t *started)
{
	static uint32_t id;
	static int act;

	*started = 0;
	actor = ACT_LOADER;
	if (setjmp(power))
		return -1;
	act = upd_boot();
	if (act != UPD_ACT_START)
		return act;
	id = 0;
	if (upd_live_check(0, &id) != E_OK || !live_whole(id)) {
		started_bad++;
		EXPECT(0, "the loader started a live slot that is not a whole image (id %08X)", id);
	}
	*started = id;
	actor = ACT_IMAGE;
	if (id != crash_id) {
		upd_log_scan();
		upd_confirm(id);
	}
	return act;
}

static uint32_t settle(int n)
{
	uint32_t id = 0;
	int i;

	for (i = 0; i < n; i++)
		boot(&id);
	return id;
}

/* the updater: erase the slot where needed, write the package, check it, append the records */
static int upload(uint8_t slot, const struct blob *p, int install)
{
	static uint32_t base;
	static long i;
	static uint8_t chunk[UPD_PROG_MAX];
	static uint8_t r;

	actor = ACT_IMAGE;
	if (setjmp(power))
		return -1;
	base = upd_slot_base(slot);
	for (i = 0; i < p->len; i += UPDL_SECTOR) {
		if (!upd_blank(base + (uint32_t)i, UPDL_SECTOR)) {
			r = upd_erase(UPD_W_UPDATER, base + (uint32_t)i);
			EXPECT(r == E_OK, "staging erase 0x%06lX: %u", base + i, r);
		}
	}
	for (i = 0; i < p->len; i += UPD_PROG_MAX) {
		memcpy(chunk, p->data + i,
		       p->len - i < UPD_PROG_MAX ? (size_t)(p->len - i) : UPD_PROG_MAX);
		r = upd_prog(UPD_W_UPDATER, base + (uint32_t)i, chunk,
			     p->len - i < UPD_PROG_MAX ? (uint8_t)(p->len - i) : UPD_PROG_MAX);
		EXPECT(r == E_OK, "staging program 0x%06lX: %u", base + i, r);
	}
	upd_log_scan();
	r = upd_pkg_check(slot);
	if (r != E_OK)
		return r;
	return upd_commit(slot, pk.id, (bool8_t)install);
}

/* ---- unit checks */

static void t_crc(void)
{
	static const uint8_t check[] = "123456789";
	uint32_t c;
	uint32_t t;
	int n;
	int k;
	uint8_t b;

	EXPECT(CRC32_FINAL(crc32_buf(CRC32_INIT, check, 9)) == 0xCBF43926u, "CRC-32 check value");
	/* every table entry: the CRC register of one byte n from 0 equals the polynomial's */
	for (n = 0; n < 256; n++) {
		t = (uint32_t)n;
		for (k = 0; k < 8; k++)
			t = (t & 1u) ? (t >> 1) ^ 0xEDB88320u : t >> 1;
		b = (uint8_t)n;
		c = crc32_buf(0, &b, 1);
		EXPECT(c == t, "table entry %d: %08X != %08X", n, c, t);
	}
	/* the byte-store forms of a big-endian field (they assume least significant byte first) */
	{
		static const uint8_t be[4] = { 0x12, 0x34, 0x56, 0x78 };
		uint8_t out[4];
		uint32_t v = 0;

		upd_get32(&v, be);
		EXPECT(v == 0x12345678u, "upd_get32 %08X", v);
		upd_put32(out, &v);
		EXPECT(!memcmp(out, be, 4), "upd_put32");
		EXPECT(upd_newer(1, 0) && upd_newer(0, 0xFFFF) && upd_newer(0x7FFF, 0) &&
			       !upd_newer(0x8000, 0) && !upd_newer(5, 5) && !upd_newer(0, 1),
		       "sequence number serial arithmetic");
		EXPECT(upd_bit8(0) == 1u && upd_bit8(7) == 0x80u, "upd_bit8");
	}
}

/* the test's own numbers of the places that differ: the log and the end of staging A */
#ifdef UPDL_KEYS_START
#define T_LOG          0xBD000
#define T_STAGE_A_LAST 0xFD000
#else
#define T_LOG          0xFC000
#define T_STAGE_A_LAST 0xFB000
#endif

static void t_allow(void)
{
	EXPECT(!upd_allowed(UPD_W_INSTALLER, 0x00000, 1), "installer in bank 0");
	EXPECT(!upd_allowed(UPD_W_INSTALLER, 0x0F000, UPDL_SECTOR), "installer in bank 0 top");
	EXPECT(upd_allowed(UPD_W_INSTALLER, 0x10000, UPDL_SECTOR), "installer bank 1");
	EXPECT(upd_allowed(UPD_W_INSTALLER, 0x5F000, UPDL_SECTOR),
	       "installer on the old key place");
	EXPECT(upd_allowed(UPD_W_INSTALLER, 0x5EFF0, 0x20), "installer across the old key place");
	EXPECT(upd_allowed(UPD_W_INSTALLER, 0x8F000, UPDL_SECTOR), "installer bank 8");
	EXPECT(upd_allowed(UPD_W_INSTALLER, 0x8FFFF, 1), "installer last live byte");
	EXPECT(!upd_allowed(UPD_W_INSTALLER, 0x8FFF0, 0x20), "installer across into staging B");
	EXPECT(!upd_allowed(UPD_W_INSTALLER, 0xBF000, 1), "installer on the HDCP key sector");
	EXPECT(!upd_allowed(UPD_W_INSTALLER, T_LOG + 0x1FF0, 0x20), "installer out of the log");
	EXPECT(!upd_allowed(UPD_W_INSTALLER, 0x90000, 1), "installer in staging B");
	EXPECT(!upd_allowed(UPD_W_INSTALLER, 0xC0000, 1), "installer in staging A");
	EXPECT(!upd_allowed(UPD_W_INSTALLER, 0xBB000, 1), "installer on settings A");
	EXPECT(!upd_allowed(UPD_W_INSTALLER, 0xBC000, 1), "installer on settings B");
	EXPECT(upd_allowed(UPD_W_INSTALLER, T_LOG, UPDL_SECTOR), "installer on the log");
	EXPECT(upd_allowed(UPD_W_UPDATER, T_LOG + 0x1000, UPDL_SECTOR), "updater on the log");
#ifndef UPDL_KEYS_START
	EXPECT(!upd_allowed(UPD_W_INSTALLER, 0xBD000, 1), "installer on settings of this board");
	EXPECT(!upd_allowed(UPD_W_UPDATER, 0xBE000, 1), "updater on settings of this board");
	EXPECT(!upd_allowed(UPD_W_UPDATER, 0xFE000, 1), "updater on the free sectors at the end");
#endif
	EXPECT(!upd_allowed(UPD_W_UPDATER, 0x10000, 1), "updater in the live slot");
	EXPECT(!upd_allowed(UPD_W_UPDATER, 0x00000, 1), "updater in bank 0");
	EXPECT(!upd_allowed(UPD_W_UPDATER, 0x5F000, 1), "updater on the old key place");
	EXPECT(upd_allowed(UPD_W_UPDATER, 0x90000, UPDL_SECTOR), "updater staging B");
	EXPECT(upd_allowed(UPD_W_UPDATER, 0xBA000, UPDL_SECTOR), "updater staging B end");
	EXPECT(!upd_allowed(UPD_W_UPDATER, 0xBAFF0, 0x20), "updater into settings A");
	EXPECT(upd_allowed(UPD_W_UPDATER, T_STAGE_A_LAST, UPDL_SECTOR), "updater staging A end");
	EXPECT(!upd_allowed(UPD_W_UPDATER, T_STAGE_A_LAST + 0xFF0, 0x20), "updater past staging A");
	EXPECT(!upd_allowed(UPD_W_UPDATER, 0xFF000, 1), "updater on calibration B");
	EXPECT(!upd_allowed(UPD_W_UPDATER, 0xBF000, 1), "updater on the HDCP key sector");
	EXPECT(!upd_allowed(UPD_W_UPDATER, 0xBFFF0, 0x20), "updater from the keys into staging A");
	EXPECT(!upd_allowed(UPD_W_UPDATER, 0xFFFFF, 2), "updater past the part");
	EXPECT(!upd_allowed(0, T_LOG, 1), "unknown writer");
	EXPECT(!upd_allowed(UPD_W_UPDATER, T_LOG, 0), "empty range");
	/* refused writes do nothing */
	memset(nor, 0x5A, sizeof(nor));
	n_ops = 0;
	EXPECT(upd_erase(UPD_W_INSTALLER, 0xBF000) == E_UPD_ALLOW && !n_ops, "key sector erase");
	EXPECT(upd_erase(UPD_W_UPDATER, 0xBF000) == E_UPD_ALLOW && !n_ops,
	       "key sector erase (updater)");
	EXPECT(upd_erase(UPD_W_UPDATER, 0x00000) == E_UPD_ALLOW && !n_ops, "bank 0 erase");
	EXPECT(upd_erase(UPD_W_INSTALLER, 0x10800) == E_UPD_ALLOW && !n_ops, "unaligned erase");
	EXPECT(upd_prog(UPD_W_INSTALLER, 0x100F8, nor, 16) == E_UPD_ALLOW && !n_ops,
	       "program across a page");
	EXPECT(upd_prog(UPD_W_INSTALLER, 0x10000, nor, 17) == E_UPD_ALLOW && !n_ops,
	       "program too long");
	EXPECT(upd_tries_used(0xFF) == 0 && upd_tries_used(0xFE) == 1 &&
		       upd_tries_used(0xF8) == 3 && upd_tries_used(0xFA) == 2 &&
		       upd_tries_used(0x00) == 8,
	       "tries count");
}

#ifdef UPDL_KEYS_START
/* the key guard on its own: E_OK or E_UPD_KEYS, and the erase of the old place behind it */
static void t_keys(void)
{
	long reads;

	memset(nor, 0xFF, sizeof(nor));
	actor = ACT_LOADER;
	key_reads = 0;
	key_reads_bad = 0;
	key_sector_reads = 0;
	EXPECT(upd_keys_guard() == E_OK, "both places erased: nothing to lose");
	fake_keys(UPDL_KEYS_START, UPDL_KSV_ONES);
	EXPECT(upd_keys_guard() == E_OK, "keys moved, old place erased");
	memcpy(nor + UPDL_OLD_KEYS_START, nor + UPDL_KEYS_START, UPDL_SECTOR);
	n_ops = 0;
	EXPECT(upd_keys_guard() == E_UPD_KEYS,
	       "both places hold the same keys (move not finished)");
	EXPECT(upd_erase(UPD_W_INSTALLER, UPDL_OLD_KEYS_START) == E_UPD_KEYS && !n_ops,
	       "old place erase refused while both hold the keys");
	nor[UPDL_OLD_KEYS_START + UPDL_SECTOR - 1u] ^= 0x01;
	EXPECT(upd_keys_guard() == E_OK, "the places differ in their last byte");
	memset(nor + UPDL_KEYS_START, 0xFF, UPDL_SECTOR);
	EXPECT(upd_keys_guard() == E_UPD_KEYS, "keys only at the old place (before the move)");
	EXPECT(upd_erase(UPD_W_INSTALLER, UPDL_OLD_KEYS_START) == E_UPD_KEYS && !n_ops,
	       "old place erase refused before the move");
	EXPECT(upd_erase(UPD_W_UPDATER, UPDL_OLD_KEYS_START) == E_UPD_ALLOW && !n_ops,
	       "old place is not the updater's");
	fake_keys(UPDL_KEYS_START, UPDL_KSV_ONES - 1);
	EXPECT(upd_keys_guard() == E_UPD_KEYS, "a KSV of 19 ones is no key sector");
	fake_keys(UPDL_KEYS_START, UPDL_KSV_ONES + 1);
	EXPECT(upd_keys_guard() == E_UPD_KEYS, "a KSV of 21 ones is no key sector");
	fake_keys(UPDL_KEYS_START, UPDL_KSV_ONES);
	memset(nor + UPDL_OLD_KEYS_START, 0x12, UPDL_SECTOR);
	reads = key_reads;
	EXPECT(upd_keys_guard() == E_OK, "keys moved, old place holds image code");
	EXPECT(key_reads - reads <= (long)UPDL_KSV_LEN + 2,
	       "the guard stops at the first difference (%ld reads)", key_reads - reads);
	n_ops = 0;
	EXPECT(upd_erase(UPD_W_INSTALLER, UPDL_OLD_KEYS_START) == E_OK && n_ops == 1 &&
		       upd_blank(UPDL_OLD_KEYS_START, UPDL_SECTOR),
	       "old place erased after the guard");
	EXPECT(!key_reads_bad, "%ld key reads outside the two key sectors", key_reads_bad);
	EXPECT(!key_sector_reads, "%ld plain reads of the key sector", key_sector_reads);
}

/*
 * a board whose keys are still at the old place (a loader there breaks UP.L1B.ORDER; an image of
 * layout L1b cannot run there: its bank 5 holds 0x5F000): the install writes nothing
 */
static void t_keys_unmoved(void)
{
	uint32_t id = 0;
	long reads;

	board_fresh(&r_old);
	memset(nor + UPDL_LIVE_START, 0xFF, UPDL_LIVE_SIZE);
	fake_keys(UPDL_OLD_KEYS_START, UPDL_KSV_ONES);
	memset(nor + UPDL_KEYS_START, 0xFF, UPDL_SECTOR);
	memcpy(keep, nor, sizeof(nor));
	EXPECT(upload(UPD_SLOT_B, &p_new, 1) == E_OK, "unmoved: stage new + INSTALL");
	memcpy(snap, nor, sizeof(nor));
	key_sector_reads = 0;
	reads = key_reads;
	EXPECT(boot(&id) == UPD_ACT_RECOVER, "unmoved: nothing to start, recovery");
	EXPECT(key_reads > reads, "unmoved: the guard ran");
	EXPECT(!memcmp(nor + UPDL_LIVE_START, snap + UPDL_LIVE_START, UPDL_LIVE_SIZE),
	       "unmoved: the live slot is untouched");
	EXPECT(!memcmp(nor + UPDL_OLD_KEYS_START, keep + UPDL_OLD_KEYS_START, UPDL_SECTOR),
	       "unmoved: the old key place is untouched");
	upd_log_scan();
	EXPECT(lg.rec[UPD_LG_BAD].kind && lg.rec[UPD_LG_BAD].id == r_new.id, "unmoved: BAD %08X",
	       lg.rec[UPD_LG_BAD].id);
	n_ops = 0;
	EXPECT(boot(&id) == UPD_ACT_RECOVER && !n_ops, "unmoved: next boot, %ld writes", n_ops);
	EXPECT(!protected_diff() && !outside && !key_sector_reads, "unmoved: outside its ranges");
	/* after the key move (keys at the new place, the old one still holds them, one byte apart)
	 */
	memcpy(nor + UPDL_KEYS_START, nor + UPDL_OLD_KEYS_START, UPDL_SECTOR);
	nor[UPDL_KEYS_START] ^= 0x80;
	memcpy(keep + UPDL_KEYS_START, nor + UPDL_KEYS_START, UPDL_SECTOR);
	EXPECT(upload(UPD_SLOT_B, &p_new, 1) == E_OK, "moved: stage new again");
	EXPECT(settle(2) == r_new.id && live_whole(r_new.id), "moved: new installed over 0x5F000");
	EXPECT(!memcmp(nor + UPDL_KEYS_START, keep + UPDL_KEYS_START, UPDL_SECTOR),
	       "moved: the key sector is untouched");
	EXPECT(!key_sector_reads && !key_reads_bad, "moved: no plain key sector read");
}
#endif

static void put_slot(uint8_t slot, const struct blob *p)
{
	uint32_t base = upd_slot_base(slot);

	memset(nor + base, 0xFF, slot == UPD_SLOT_B ? UPDL_STAGE_B_SIZE : UPDL_STAGE_A_SIZE);
	memcpy(nor + base, p->data, (size_t)p->len);
}

static void t_pkg(void)
{
	memset(nor, 0xFF, sizeof(nor));
	EXPECT(upd_pkg_check(UPD_SLOT_A) == E_UPD_PKG, "erased slot");
	put_slot(UPD_SLOT_A, &p_new);
	EXPECT(upd_pkg_check(UPD_SLOT_A) == E_OK && pk.id == r_new.id &&
		       pk.total == (uint32_t)p_new.len,
	       "good package: id %08X total %u", pk.id, pk.total);
	put_slot(UPD_SLOT_B, &p_old);
	EXPECT(upd_pkg_check(UPD_SLOT_B) == E_OK && pk.id == r_old.id, "good package in B");
	put_slot(UPD_SLOT_A, &p_corrupt);
	EXPECT(upd_pkg_check(UPD_SLOT_A) == E_UPD_PKG, "corrupt package");
	put_slot(UPD_SLOT_A, &p_board2);
	EXPECT(upd_pkg_check(UPD_SLOT_A) == E_UPD_ID, "package of board 2");
	put_slot(UPD_SLOT_A, &p_newldr);
	EXPECT(upd_pkg_check(UPD_SLOT_A) == E_UPD_ID, "package for a newer loader");
	/* code from 0x7000 (UP.P.LOW): p_new has two such banks; not the home bank, no other place
	 */
	put_slot(UPD_SLOT_A, &p_lowhome);
	EXPECT(upd_pkg_check(UPD_SLOT_A) == E_UPD_ID, "the home bank's code from 0x7000");
	put_slot(UPD_SLOT_A, &p_lowodd);
	EXPECT(upd_pkg_check(UPD_SLOT_A) == E_UPD_ID, "code from 0x6000");
	put_slot(UPD_SLOT_A, &p_lowrec);
	EXPECT(upd_pkg_check(UPD_SLOT_A) == E_UPD_PKG, "a record that is not at its row's start");
	put_slot(UPD_SLOT_A, &p_new);
	nor[UPDL_STAGE_A_START + UPD_PK_OFF_LEN + 1u] ^= 0x10; /* length beyond the slot */
	EXPECT(upd_pkg_check(UPD_SLOT_A) == E_UPD_PKG, "length beyond the slot");
	put_slot(UPD_SLOT_A, &p_new);
	nor[UPDL_STAGE_A_START + p_new.len - 1] ^= 1; /* trailing CRC */
	EXPECT(upd_pkg_check(UPD_SLOT_A) == E_UPD_PKG, "trailing CRC");
}

/* install @p over the live slot of @from (no log), compare with @want */
static void t_install(const struct ref *from, const struct blob *p, const struct ref *want)
{
	uint32_t id = 0;

	board_fresh(from);
	put_slot(UPD_SLOT_A, p);
	actor = ACT_LOADER;
	EXPECT(upd_pkg_check(UPD_SLOT_A) == E_OK, "install: package check");
	EXPECT(upd_install() == E_OK, "install returns E_OK");
	EXPECT(live_whole(want->id), "installed bytes = fwpkg unpack of %08X", want->id);
	EXPECT(upd_live_check(1, &id) == E_OK && id == want->id, "full live check after install");
	EXPECT(!protected_diff() && !outside, "install outside its ranges");
	n_ops = 0;
	EXPECT(upd_install() == E_OK && !n_ops, "second install writes nothing (%ld ops)", n_ops);
}

/* the package's trailing CRC made right again after a change of its bytes */
static void mend_crc(uint8_t slot, long len)
{
	uint32_t base = upd_slot_base(slot);
	uint32_t c = upd_crc(base, (uint32_t)len - UPD_CRC_SIZE);

	upd_put32(nor + base + len - UPD_CRC_SIZE, &c);
}

static const char *const bad_name[] = { "type", "dist",  "short",  "behind", "less",
					"more", "codes", "repeat", "noend" };

/* UP.P.DRY: a stream that is not whole, every CRC right: nothing is erased or written */
static void t_bad_streams(const char *dir)
{
	char name[32];
	struct blob p;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(bad_name); i++) {
		snprintf(name, sizeof(name), "bad_%s.slmp", bad_name[i]);
		p = load(dir, name);
		board_fresh(&r_old);
		put_slot(UPD_SLOT_A, &p);
		actor = ACT_LOADER;
		n_ops = 0;
		EXPECT(upd_pkg_check(UPD_SLOT_A) == E_OK, "%s: the package check passes", name);
		EXPECT(upd_install() == E_UPD_PKG, "%s: the installer refuses", name);
		EXPECT(!n_ops && live_whole(r_old.id), "%s: %ld writes", name, n_ops);
		free(p.data);
	}
}

/* ---- scenarios */

static void prep_fresh(void)
{
	uint32_t id;

	board_fresh(&r_old);
	boot(&id);
}

/* the running image's package as the fallback (D8), the new one to install */
static void prep_update(void)
{
	prep_fresh();
	EXPECT(upload(UPD_SLOT_A, &p_old, 0) == E_OK, "stage old");
	EXPECT(upload(UPD_SLOT_B, &p_new, 1) == E_OK, "stage new + INSTALL");
}

/* one random bit of the coded records of @p, both CRCs of the package right: the old image runs */
static void t_bit_flips(const struct blob *p, int runs)
{
	long from = (long)(UPD_PK_OFF_IMAGE + UPD_HDR_MAX);
	uint32_t id;
	int untouched = 0;
	int n;

	for (n = 0; n < runs; n++) {
		board_fresh(&r_old);
		put_slot(UPD_SLOT_A, &p_old);
		put_slot(UPD_SLOT_B, p);
		nor[UPDL_STAGE_B_START + from + rnd() % (uint32_t)(p->len - from - UPD_CRC_SIZE)] ^=
			(uint8_t)(1u << (rnd() & 7u));
		mend_crc(UPD_SLOT_B, p->len);
		if (upd_pkg_check(UPD_SLOT_B) != E_OK)
			continue; /* a record header */
		upd_log_scan();
		upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_STAGED, UPD_SLOT_A, r_old.id);
		upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_CONFIRMED, UPD_SLOT_NONE, r_old.id);
		upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_INSTALL, UPD_SLOT_B, r_new.id);
		n_ops = 0;
		EXPECT(boot(&id) == UPD_ACT_START && id == r_old.id && live_whole(r_old.id),
		       "bit flip %d: the old image runs (%08X)", n, id);
		if (n_ops < 40) /* records of the log only */
			untouched++;
	}
	printf("test_upd: %d bit flips, %d refused before the first erase\n", runs, untouched);
	EXPECT(untouched, "bit flips refused before the first erase: none of %d", runs);
}

static void prep_crash(void)
{
	uint32_t id;
	int i;

	prep_update();
	crash_id = r_new.id;
	for (i = 0; i < (int)UPD_TRIES; i++)
		boot(&id);
}

static int step_boot(void)
{
	uint32_t id;

	return boot(&id);
}

static int step_upload_new(void)
{
	return upload(UPD_SLOT_B, &p_new, 1);
}

static void prep_logfull(void)
{
	int i;

	prep_fresh();
	upd_log_scan();
	actor = ACT_IMAGE;
	/* CONFIRMED records up to two slots before the sector end: the update switches sectors */
	for (i = 0; lg.free && lg.free < lg.active + UPDL_SECTOR - 2u * UPD_BL_REC_SIZE; i++)
		upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_CONFIRMED, UPD_SLOT_NONE, r_old.id);
	EXPECT(upload(UPD_SLOT_A, &p_old, 0) == E_OK, "logfull: stage old");
	EXPECT(upload(UPD_SLOT_B, &p_new, 1) == E_OK, "logfull: stage new");
	upd_log_scan();
	EXPECT(lg.active != UPDL_LOG_START, "logfull: the log switched sectors (active %05X)",
	       lg.active);
}

static void prep_logfull2(void)
{
	int i;

	prep_fresh();
	upd_log_scan();
	actor = ACT_IMAGE;
	for (i = 0; lg.free && lg.free < lg.active + UPDL_SECTOR - 3u * UPD_BL_REC_SIZE; i++)
		upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_CONFIRMED, UPD_SLOT_NONE, r_old.id);
	EXPECT(upload(UPD_SLOT_A, &p_old, 0) == E_OK, "logfull2: stage old");
}

#define WANT_NEW    1 /* the cut must end with the new image */
#define WANT_OLD    2 /* the cut must end with the old image */
#define WANT_EITHER 3 /* old or new, new after every later cut once new won, new after the last */

/* the host's resume after a cut of the upload (UP.T.RESUME): send the whole package again */
static int resume_upload(void)
{
	return upload(UPD_SLOT_B, &p_new, 1);
}

static int fuzz_full;
static long fuzz_runs;

/*
 * Cut every chosen operation of @step (torn, then done) on the state @prep leaves; after each cut
 * SETTLE boots without cuts. @want judges the end image; @mono: once the new image wins, every
 * later cut ends with it too.
 */
static void fuzz(const char *name, void (*prep)(void), int (*step)(void), int want,
		 int (*resume)(void), uint32_t crash)
{
	static long total;
	static long k;
	static int mode;
	static uint32_t id;
	static long picked;
	static int seen_new;
	static long fails0;
	int pick;
	int ok;

	prep();
	crash_id = crash;
	memcpy(snap, nor, sizeof(nor));
	n_ops = 0;
	cut_at = 0;
	recording = 1;
	step();
	recording = 0;
	total = n_ops < MAX_OPS ? n_ops : MAX_OPS;
	fails0 = expect_failures;
	picked = 0;
	for (k = 1; k <= total; k++)
		picked += fuzz_full || op_kind[k] || k <= 24 || k > total - 24 || !(k % 97);
	printf("test_upd: %s: %ld operations, %ld cut points x torn/done\n", name, total, picked);
	picked = 0;
	seen_new = 0;
	for (k = 1; k <= total; k++) {
		/* every erase and log write, the first and last 24 operations, every 97th program
		 */
		pick = fuzz_full || op_kind[k] || k <= 24 || k > total - 24 || !(k % 97);
		if (!pick)
			continue;
		picked++;
		for (mode = 0; mode < 2; mode++) {
			memcpy(nor, snap, sizeof(nor));
			upd_log_scan();
			crash_id = crash;
			rng_state = (uint32_t)k * 7u + (uint32_t)mode;
			n_ops = 0;
			cut_at = k;
			cut_done = mode;
			cut_hit = 0;
			outside = 0;
			step();
			EXPECT(cut_hit, "%s: op %ld not reached on replay", name, k);
			cut_at = 0;
			if (resume) {
				settle(1);
				EXPECT(resume() == E_OK, "%s: resume after op %ld", name, k);
			}
			id = settle(SETTLE);
			fuzz_runs++;
			ok = want == WANT_NEW ? id == r_new.id :
			     want == WANT_OLD ? id == r_old.id :
						(id == r_old.id || id == r_new.id) &&
							(id == r_new.id || !(k == total && mode));
			EXPECT(ok, "%s: cut %s at op %ld/%ld ends with image %08X", name,
			       mode ? "done" : "torn", k, total, id);
			EXPECT(!outside, "%s: cut at op %ld: %ld writes outside", name, k, outside);
			EXPECT(!protected_diff(), "%s: cut at op %ld: protected bytes changed",
			       name, k);
			if (want == WANT_EITHER && id == r_new.id)
				seen_new = 1;
			else if (want == WANT_EITHER && seen_new)
				EXPECT(0, "%s: cut at op %ld ends old after a new one", name, k);
			if (expect_failures - fails0 > 20) {
				printf("%s: stopping after 20 failures\n", name);
				return;
			}
		}
	}
}

/*
 * UP.T.HOLD on a board whose slot A holds the confirmed image's package (STAGED A, nothing in B): a
 * slot written over since its record (a restore of the whole flash keeps the log) is free again; a
 * body fault behind a good head still counts as held (the package check at the fallback finds it);
 * with a copy in both slots the one with the newer record stays. The board is left as found.
 */
static void t_holds(void)
{
	static uint8_t save[FLASH_SIZE];
	static const uint8_t spot[] = { 0u, UPD_PK_OFF_IMAGE + 2u };
	unsigned int i;

	memcpy(save, nor, sizeof(save));
	upd_log_scan();
	put_slot(UPD_SLOT_A, &p_new);
	EXPECT(!upd_slot_holds(UPD_SLOT_A) && upd_free_slot() == UPD_SLOT_A,
	       "holds: A written over with another package: A free");
	memset(nor + UPDL_STAGE_A_START, 0xFF, UPDL_STAGE_A_SIZE);
	EXPECT(!upd_slot_holds(UPD_SLOT_A) && upd_free_slot() == UPD_SLOT_A,
	       "holds: A erased: A free");
	for (i = 0; i < ARRAY_SIZE(spot); i++) {
		memcpy(nor, save, sizeof(save));
		nor[UPDL_STAGE_A_START + spot[i]] ^= 0x01;
		EXPECT(!upd_slot_holds(UPD_SLOT_A) && upd_free_slot() == UPD_SLOT_A,
		       "holds: A head byte %u broken: A free", spot[i]);
	}
	memcpy(nor, save, sizeof(save));
	nor[UPDL_STAGE_A_START + (uint32_t)p_old.len / 2u] ^= 0x01;
	EXPECT(upd_slot_holds(UPD_SLOT_A) && upd_free_slot() == UPD_SLOT_B,
	       "holds: a body fault behind a good head: A still held");

	/* a copy in both slots: the newer record stays */
	memcpy(nor, save, sizeof(save));
	EXPECT(upload(UPD_SLOT_B, &p_old, 0) == E_OK, "holds: old staged in B too");
	upd_log_scan();
	EXPECT(upd_free_slot() == UPD_SLOT_A, "holds: both hold old, B newer: A free");
	EXPECT(upload(UPD_SLOT_A, &p_old, 0) == E_OK, "holds: old staged in A again");
	upd_log_scan();
	EXPECT(upd_free_slot() == UPD_SLOT_B, "holds: both hold old, A newer: B free");

	/*
	 * A written over, then an upload of old into A cut after its first sector: the head names
	 * old again over the stale record, so A counts as held and old goes to B; then B stays
	 */
	memcpy(nor, save, sizeof(save));
	memset(nor + UPDL_STAGE_A_START, 0xFF, UPDL_STAGE_A_SIZE);
	memcpy(nor + UPDL_STAGE_A_START, p_old.data, UPDL_SECTOR);
	upd_log_scan();
	EXPECT(upd_slot_holds(UPD_SLOT_A) && upd_free_slot() == UPD_SLOT_B,
	       "holds: only the head of old in A: B free");
	EXPECT(upload(UPD_SLOT_B, &p_old, 0) == E_OK, "holds: old staged in B");
	upd_log_scan();
	EXPECT(upd_free_slot() == UPD_SLOT_A, "holds: the whole copy in B stays, A free");

	memcpy(nor, save, sizeof(save));
	upd_log_scan();
	EXPECT(upd_slot_holds(UPD_SLOT_A) && upd_free_slot() == UPD_SLOT_B, "holds: A back");
}

/*
 * Two failing images (UP.B.ONEBAD): new installed without a fallback package never confirms; while
 * it is still trying, an INSTALL of old whose slot fails the check (BAD old); new's tries run out
 * (BAD new). The log keeps one BAD entry: BAD new must not bring the failed INSTALL of old back.
 * prep_twobad() leaves the board before the boot that finds new's tries used up.
 */
static void prep_twobad(void)
{
	uint32_t id = 0;
	int i;

	prep_fresh();
	EXPECT(upload(UPD_SLOT_B, &p_new, 1) == E_OK, "twobad: stage new, no fallback package");
	crash_id = r_new.id;
	EXPECT(boot(&id) == UPD_ACT_START && id == r_new.id, "twobad: new installed, try 1");
	EXPECT(upload(UPD_SLOT_A, &p_old, 1) == E_OK, "twobad: INSTALL old while new tries");
	nor[UPDL_STAGE_A_START + (uint32_t)p_old.len / 2u] ^= 0x01;
	EXPECT(boot(&id) == UPD_ACT_START && id == r_new.id,
	       "twobad: old fails its check, new try 2");
	upd_log_scan();
	EXPECT(lg.rec[UPD_LG_BAD].kind && lg.rec[UPD_LG_BAD].id == r_old.id, "twobad: BAD old");
	for (i = 2; i < (int)UPD_TRIES; i++)
		boot(&id);
	upd_log_scan();
	EXPECT(upd_tries_used(lg.rec[UPD_LG_INSTALLED].tries) == UPD_TRIES &&
		       lg.rec[UPD_LG_BAD].id == r_old.id,
	       "twobad: new's tries used, BAD old the newest BAD");
}

static void t_two_bad(void)
{
	uint32_t id = 0;
	int act;
	int i;

	prep_twobad();
	boot(&id);
	upd_log_scan();
	EXPECT(lg.rec[UPD_LG_BAD].kind && lg.rec[UPD_LG_BAD].id == r_new.id,
	       "twobad: BAD new (BAD %08X)", lg.rec[UPD_LG_BAD].id);
	EXPECT(id == r_new.id, "twobad: no fallback: new still starts (%08X)", id);
	for (i = 0; i < 3; i++) {
		n_ops = 0;
		act = boot(&id);
		EXPECT(act == UPD_ACT_START && id == r_new.id && !n_ops,
		       "twobad: boot %d after both BADs: new (%08X), %ld writes", i, id, n_ops);
	}
	upd_log_scan();
	EXPECT(lg.rec[UPD_LG_BAD].id == r_new.id, "twobad: BAD old not written again");
	/* a newer INSTALL of a good package still installs */
	crash_id = 0;
	EXPECT(upload(UPD_SLOT_A, &p_old, 1) == E_OK, "twobad: old again, slot rewritten");
	EXPECT(settle(2) == r_old.id, "twobad: a newer INSTALL installs");
	upd_log_scan();
	EXPECT(lg.rec[UPD_LG_CONFIRMED].id == r_old.id, "twobad: old confirmed");
	EXPECT(!protected_diff(), "twobad: protected bytes");
}

static void t_flow(void)
{
	uint32_t id = 0;
	uint32_t live_before[4];
	int i;
	int act;

	/* fresh board after an ISP flash: no log, the image starts, the loader writes nothing */
	board_fresh(&r_old);
	n_ops = 0;
	actor = ACT_LOADER;
	act = upd_boot();
	EXPECT(act == UPD_ACT_START && n_ops == 0, "fresh: start, %ld writes", n_ops);
	EXPECT(boot(&id) == UPD_ACT_START && id == r_old.id, "fresh: old runs");
	upd_log_scan();
	EXPECT(lg.rec[UPD_LG_CONFIRMED].kind && lg.rec[UPD_LG_CONFIRMED].id == r_old.id,
	       "fresh: old confirmed");
	EXPECT(upd_free_slot() == UPD_SLOT_A, "fresh: slot A free (nothing staged)");
	n_ops = 0;
	boot(&id);
	EXPECT(n_ops == 0, "a confirmed image boots without a write (%ld)", n_ops);

	/* refusals at upload time: another board, a newer loader, a corrupt package */
	EXPECT(upload(UPD_SLOT_B, &p_board2, 1) == E_UPD_ID, "the other board refused at commit");
	EXPECT(upload(UPD_SLOT_B, &p_newldr, 1) == E_UPD_ID, "a newer loader refused at commit");
	EXPECT(upload(UPD_SLOT_B, &p_corrupt, 1) == E_UPD_PKG, "corrupt refused at commit");
	upd_log_scan();
	EXPECT(!lg.rec[UPD_LG_INSTALL].kind, "no INSTALL after refusals");

	/* first update: the running image's package first (D8), then the new one */
	EXPECT(upload(UPD_SLOT_A, &p_old, 0) == E_OK, "stage old in A");
	upd_log_scan();
	EXPECT(upd_free_slot() == UPD_SLOT_B, "A holds the confirmed image's package");
	EXPECT(upd_slot_holds(UPD_SLOT_A) && !upd_slot_holds(UPD_SLOT_B),
	       "holds: A yes, B no record");
	t_holds();
	EXPECT(upload(UPD_SLOT_B, &p_new, 1) == E_OK, "stage new in B");
	EXPECT(boot(&id) == UPD_ACT_START && id == r_new.id, "update: new runs");
	upd_log_scan();
	EXPECT(lg.rec[UPD_LG_CONFIRMED].id == r_new.id && lg.rec[UPD_LG_INSTALLED].id == r_new.id,
	       "update: confirmed");
	EXPECT(upd_free_slot() == UPD_SLOT_A, "update: A (old) is free now");
	EXPECT(!protected_diff(), "update: protected bytes");

	/* a new image that never confirms: three tries, BAD, fallback to old */
	prep_update();
	crash_id = r_new.id;
	for (i = 0; i < (int)UPD_TRIES; i++) {
		EXPECT(boot(&id) == UPD_ACT_START && id == r_new.id, "crash try %d runs new", i);
		upd_log_scan();
		EXPECT(upd_tries_used(lg.rec[UPD_LG_INSTALLED].tries) == i + 1,
		       "try %d counted (%u)", i, upd_tries_used(lg.rec[UPD_LG_INSTALLED].tries));
	}
	EXPECT(boot(&id) == UPD_ACT_START && id == r_old.id, "after %d tries: old again",
	       UPD_TRIES);
	upd_log_scan();
	EXPECT(lg.rec[UPD_LG_BAD].kind && lg.rec[UPD_LG_BAD].id == r_new.id, "new marked BAD");
	EXPECT(lg.rec[UPD_LG_CONFIRMED].id == r_old.id && lg.rec[UPD_LG_INSTALLED].id == r_old.id,
	       "old confirmed again");
	n_ops = 0;
	EXPECT(boot(&id) == UPD_ACT_START && id == r_old.id && !n_ops, "then calm: %ld writes",
	       n_ops);
	EXPECT(upd_free_slot() == UPD_SLOT_B, "B (the bad one) is free");

	/* the same package again: a newer INSTALL names it, it may try again */
	crash_id = 0;
	EXPECT(upload(UPD_SLOT_B, &p_new, 1) == E_OK, "new again");
	EXPECT(settle(2) == r_new.id, "a new INSTALL lifts BAD");

	/* a slot that went bad after the commit: BAD, the live slot is not touched */
	prep_update();
	nor[UPDL_STAGE_B_START + (uint32_t)p_new.len / 2u] ^= 0x01;
	for (i = 0; i < 4; i++)
		live_before[i] = upd_crc(UPDL_LIVE_START + (uint32_t)i * UPDL_BANK, UPDL_BANK);
	EXPECT(boot(&id) == UPD_ACT_START && id == r_old.id, "corrupt slot: old runs");
	for (i = 0; i < 4; i++)
		EXPECT(live_before[i] ==
			       upd_crc(UPDL_LIVE_START + (uint32_t)i * UPDL_BANK, UPDL_BANK),
		       "corrupt slot: live bank %d untouched", i + 1);
	upd_log_scan();
	EXPECT(lg.rec[UPD_LG_BAD].kind && lg.rec[UPD_LG_BAD].id == r_new.id, "corrupt slot: BAD");

	/* no fallback package (the D8 step skipped): the new image keeps starting (UP.B.REC) */
	prep_fresh();
	EXPECT(upload(UPD_SLOT_B, &p_new, 1) == E_OK, "nofallback: stage new");
	crash_id = r_new.id;
	for (i = 0; i < (int)UPD_TRIES + 1; i++)
		boot(&id);
	EXPECT(id == r_new.id, "nofallback: new still starts");
	n_ops = 0;
	EXPECT(boot(&id) == UPD_ACT_START && id == r_new.id && !n_ops,
	       "nofallback: no write per boot after BAD (%ld)", n_ops);

	t_two_bad();

	/* stored records */
	t_install(&r_old, &p_stored, &r_stored);
	/* over a live slot that holds garbage, and over an erased one */
	board_fresh(&r_old);
	for (i = 0; i < 0x30000; i++)
		nor[UPDL_LIVE_START + (uint32_t)i] = (uint8_t)rnd();
	put_slot(UPD_SLOT_A, &p_new);
	actor = ACT_LOADER;
	EXPECT(upd_pkg_check(UPD_SLOT_A) == E_OK && upd_install() == E_OK && live_whole(r_new.id),
	       "install over garbage");
	board_fresh(&r_old);
	memset(nor + UPDL_LIVE_START, 0xFF, UPDL_LIVE_SIZE);
	EXPECT(upd_boot() == UPD_ACT_RECOVER, "erased live slot, no package: recovery");
	put_slot(UPD_SLOT_A, &p_old);
	actor = ACT_IMAGE;
	upd_log_scan();
	upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_STAGED, UPD_SLOT_A, r_old.id);
	upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_CONFIRMED, UPD_SLOT_NONE, r_old.id);
	EXPECT(settle(1) == r_old.id, "erased live slot with a confirmed package: reinstalled");
}

int main(int nargs, char **args)
{
	const char *dir = nargs > 1 ? args[1] : ".";
	const char *full = getenv("UPD_FULL");

	fuzz_full = full && *full == '1';
	setvbuf(stdout, 0, _IOLBF, 0);
	p_old = load(dir, "old.slmp");
	p_new = load(dir, "new.slmp");
	p_corrupt = load(dir, "corrupt.slmp");
	p_board2 = load(dir, "board2.slmp");
	p_newldr = load(dir, "newldr.slmp");
	p_stored = load(dir, "stored.slmp");
	p_lowhome = load(dir, "lowhome.slmp");
	p_lowodd = load(dir, "lowodd.slmp");
	p_lowrec = load(dir, "lowrec.slmp");
	p_newlz = load(dir, "newlz.slmp");
	p_kinds = load(dir, "kinds.slmp");
	load_ref(&r_old, dir, "old.live");
	load_ref(&r_new, dir, "new.live");
	load_ref(&r_stored, dir, "stored.live");

	t_crc();
	t_allow();
#ifdef UPDL_KEYS_START
	t_keys();
#endif
	t_pkg();
	t_install(&r_old, &p_new, &r_new);
	t_install(&r_new, &p_old, &r_old);
	t_install(&r_old, &p_newlz, &r_new);
	t_install(&r_old, &p_kinds, &r_new);
	t_bad_streams(dir);
	t_bit_flips(&p_new, 40);
	t_bit_flips(&p_newlz, 10);
	t_flow();
#ifdef UPDL_KEYS_START
	t_keys_unmoved();
#endif
	fuzz("install", prep_update, step_boot, WANT_NEW, 0, 0);
	fuzz("fallback", prep_crash, step_boot, WANT_OLD, 0, r_new.id);
	fuzz("upload", prep_fresh, step_upload_new, WANT_EITHER, 0, 0);
	fuzz("upload resume", prep_fresh, step_upload_new, WANT_NEW, resume_upload, 0);
	fuzz("log switch install", prep_logfull, step_boot, WANT_NEW, 0, 0);
	fuzz("log switch upload", prep_logfull2, step_upload_new, WANT_EITHER, 0, 0);
	fuzz("log switch resume", prep_logfull2, step_upload_new, WANT_NEW, resume_upload, 0);
	fuzz("two bad", prep_twobad, step_boot, WANT_NEW, 0, r_new.id);
	EXPECT(!started_bad, "%d starts of a slot that is not whole", started_bad);
	printf("test_upd: %ld cut runs%s\n", fuzz_runs, fuzz_full ? " (every operation)" : "");
	return expect_summary("test_upd");
}
