// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/settings_log (spec/settings/README.md, exit E3.1, host half): a NOR flash model
 * of the two settings sectors runs the save and tidy sequences the settings service plays, and the
 * power is cut at every byte of every program and at every 32-byte step of every erase (before the
 * step, and with a random part of its bits changed; an erase step also with every byte but the
 * commit bytes risen). After each cut a new boot must load the newest
 * committed values, a dark window must make the log writable again and the next save must succeed
 * and load back. The first record of the run is one of payload version 1, without an extension. The
 * model holds only the two sectors of the board table: a plan that touches any other address fails
 * the test (FL.ALLOW).
 */
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lib/settings_log.h"
#include "lib/settings_values.h"
#include "board/pcb800869/flash_layout.h"
#include "tests/host/expect.h"

#define SECTOR     FLASH_SECTOR_BYTES
#define SAVES      150u    /* two sector switches (63 saves of two slots each; 25 with SL.VGA) */
#define ERASE_STEP 32u     /* bytes erased per model step */
#define SEQ_SEED   0xFFF0u /* the first record of the fuzz run: the sequence numbers cross 0xFFFF */

_Static_assert(SLOG_SECTOR_BYTES == FLASH_SECTOR_BYTES,
	       "settings log sector = the board's erase sector");
_Static_assert(SLOG_PIECE_BYTES <= FLASH_PIECE_BYTES,
	       "settings log pieces fit the board's piece limit");
_Static_assert(SLOG_PIECES == 5u, "pieces of a slot: 0-7, 8-15, 16-23, 24-30, 31");

static uint8_t main_fl[SLOG_SECTORS][SECTOR];
static uint8_t shadow_fl[SLOG_SECTORS][SECTOR];
static uint8_t (*fl)[SECTOR] = main_fl;

/* ref_state: the payload of the last record whose commit byte reached 0x00 */
static struct ref_state {
	bool have;
	uint8_t committed[SLOG_VALUES];
	bool inflight;          /* a record slot is being written */
	uint32_t inflight_addr; /* its commit byte */
	uint8_t pending[SLOG_VALUES];
} orc;

static uint32_t rng = 0x1234567u;
static uint8_t rnd8(void)
{
	rng = rng * 1103515245u + 12345u;
	return (uint8_t)(rng >> 16);
}

/* cut injection: each_unit() is called before every program byte and erase step of the main run */
static int checking; /* 0: the main run; 1: inside a cut check (no injection) */
static unsigned long units, erase_units, outside, cuts_checked;
static void cut_check(int sector, uint32_t off, int kind, uint8_t value);

/* the sector index of a flash address, or -1 outside the allow list (FL.ALLOW) */
static int sector_of(uint32_t addr, uint32_t n)
{
	if (addr >= FLASH_ALLOW_0 && addr + n <= FLASH_ALLOW_0 + SECTOR)
		return 0;
	if (addr >= FLASH_ALLOW_1 && addr + n <= FLASH_ALLOW_1 + SECTOR)
		return 1;
	return -1;
}

static void ref_byte(uint32_t addr)
{
	int s = sector_of(addr, 1u);

	if (orc.inflight && addr == orc.inflight_addr && s >= 0 &&
	    fl[s][addr - (s ? FLASH_ALLOW_1 : FLASH_ALLOW_0)] == SLOG_COMMIT_V) {
		orc.have = true;
		memcpy(orc.committed, orc.pending, SLOG_VALUES);
	}
}

/* NOR program: only clears bits; n <= FLASH_PIECE_BYTES and inside one page (FL.PIECE) */
static bool nor_program(uint32_t addr, const uint8_t *data, uint8_t n)
{
	int s = sector_of(addr, n);
	uint32_t o, i;

	if (s < 0 || n > FLASH_PIECE_BYTES ||
	    (addr / FLASH_PAGE_BYTES) != ((addr + n - 1u) / FLASH_PAGE_BYTES)) {
		outside++;
		return false;
	}
	o = addr - (s ? FLASH_ALLOW_1 : FLASH_ALLOW_0);
	for (i = 0u; i < n; i++) {
		if (!checking)
			cut_check(s, o + i, 0, data[i]);
		fl[s][o + i] &= data[i];
		ref_byte(addr + i);
	}
	return true;
}

static bool nor_erase(uint32_t addr)
{
	int s = sector_of(addr, SECTOR);
	uint32_t o;

	if (s < 0 || addr % SECTOR) {
		outside++;
		return false;
	}
	for (o = 0u; o < SECTOR; o += ERASE_STEP) {
		if (!checking) {
			erase_units++;
			cut_check(s, o, 1, 0);
		}
		memset(&fl[s][o], SLOG_ERASED, ERASE_STEP);
	}
	return true;
}

static void nor_read(uint32_t addr, uint8_t *out, uint32_t n)
{
	int s = sector_of(addr, n);

	if (s < 0) {
		outside++;
		memset(out, 0, n);
		return;
	}
	memcpy(out, &fl[s][addr - (s ? FLASH_ALLOW_1 : FLASH_ALLOW_0)], n);
}

static uint32_t base(uint8_t sector)
{
	return sector ? FLASH_ALLOW_1 : FLASH_ALLOW_0;
}

/* ---- the service's sequence (svc/svc_set plays the same plans step by step) */
static void scan(struct slog_scan *s)
{
	uint8_t b[SLOG_SLOT_BYTES];
	uint8_t sec, slot;

	slog_scan_begin(s);
	for (sec = 0u; sec < SLOG_SECTORS; sec++) {
		for (slot = 0u; slot < SLOG_SLOTS; slot++) {
			nor_read(base(sec) + (uint32_t)slot * SLOG_SLOT_BYTES, b, SLOG_SLOT_BYTES);
			slog_scan_slot(s, sec, slot, b);
		}
	}
}

#if SILMA_VGA_IN
/* what the analog input keeps in the fuzz run: made of the values, so a mix of two saves shows */
static void vga_of(const uint8_t *values, uint8_t *out)
{
	uint8_t i;

	for (i = 0u; i < SLOG_VGA_SLOTS * SLOG_PAYLOAD; i++)
		out[i] = (uint8_t)(values[i % SLOG_VALUES] ^ i);
}

/* SL.VGA: the slots before the extension at @at are those of the same save */
static void vga_check(const struct slog_scan *s, uint32_t at, const uint8_t *values)
{
	uint8_t b[SLOG_SLOT_BYTES], want[SLOG_VGA_SLOTS * SLOG_PAYLOAD], part;

	vga_of(values, want);
	for (part = SLOG_VGA_SLOTS; part-- != 0u;) {
		at -= SLOG_SLOT_BYTES;
		nor_read(at, b, SLOG_SLOT_BYTES);
		EXPECT(slog_vga_ok(b, part, s->seq) &&
			       !memcmp(&b[SLOG_R_PAYLOAD], &want[part * SLOG_PAYLOAD],
				       SLOG_PAYLOAD),
		       "record %u without its part %u", s->seq, part);
		EXPECT(!slog_vga_ok(b, part ^ 1u, s->seq) &&
			       !slog_vga_ok(b, part, (uint16_t)(s->seq + 1u)),
		       "another part, another save");
		EXPECT(slog_slot_kind(b, 1u) == SLOG_SLOT_USED, "no record for other images");
	}
}
#endif

/* the values of the newest record: with its extension from version 2 on (SL.EXT), else 0xFF */
static bool load(const struct slog_scan *s, uint8_t *v)
{
	uint8_t b[SLOG_SLOT_BYTES];
	uint32_t at = base(s->sector) + (uint32_t)s->slot * SLOG_SLOT_BYTES;

	if (!s->have)
		return false;
	memset(v, SLOG_ERASED, SLOG_VALUES);
	nor_read(at, b, SLOG_SLOT_BYTES);
	memcpy(v, &b[SLOG_R_PAYLOAD], SLOG_PAYLOAD);
	if (s->version < SLOG_VERSION_V)
		return true;
	nor_read(at - SLOG_SLOT_BYTES, b, SLOG_SLOT_BYTES);
	EXPECT(slog_ext_ok(b, s->seq), "record %u without its extension", s->seq);
	memcpy(v + SLOG_PAYLOAD, &b[SLOG_R_PAYLOAD], SLOG_PAYLOAD);
#if SILMA_VGA_IN
	vga_check(s, at - SLOG_SLOT_BYTES, v);
#endif
	return true;
}

/* SL.ORDER: pieces in order, each read back */
static uint8_t write_slot(uint32_t at, const uint8_t *b)
{
	uint8_t i, off, len, rb[SLOG_SLOT_BYTES];

	for (i = 0u; slog_piece(i, &off, &len); i++) {
		if (!nor_program(at + off, b + off, len))
			return E_ARG;
		nor_read(at + off, rb, len);
		if (memcmp(rb, b + off, len))
			return E_FLASH;
	}
	return E_OK;
}

static uint8_t do_erase(const struct slog_plan *p)
{
	uint8_t b[SLOG_SLOT_BYTES], rb[SLOG_SLOT_BYTES];
	uint32_t o;

	if (!nor_erase(base(p->sector)))
		return E_ARG;
	for (o = 0u; o < SECTOR; o += SLOG_SLOT_BYTES) {
		nor_read(base(p->sector) + o, rb, SLOG_SLOT_BYTES);
		memset(b, SLOG_ERASED, sizeof(b));
		if (memcmp(rb, b, SLOG_SLOT_BYTES))
			return E_FLASH;
	}
	slog_header(b, p->erases);
	return write_slot(base(p->sector), b);
}

static uint8_t save(const uint8_t *values, bool dark)
{
	struct slog_scan s;
	struct slog_plan p;
	uint8_t b[SLOG_SLOT_BYTES], r, tries;
	uint32_t at;
#if SILMA_VGA_IN
	uint8_t kept[SLOG_VGA_SLOTS * SLOG_PAYLOAD], part;

	vga_of(values, kept);
#endif

	for (tries = 0u; tries < 4u; tries++) {
		scan(&s);
		switch (slog_plan(&s, (uint8_t)(SLOG_WANT_SAVE | (dark ? SLOG_WANT_DARK : 0u)),
				  &p)) {
		case SLOG_OP_WRITE:
			at = base(p.sector) + (uint32_t)p.slot * SLOG_SLOT_BYTES;
			EXPECT(p.slot + SLOG_SAVE_SLOTS <= SLOG_SLOTS, "all slots fit the sector");
#if SILMA_VGA_IN
			for (part = 0u; part < SLOG_VGA_SLOTS; part++) {
				slog_vga(b, part, p.seq, &kept[part * SLOG_PAYLOAD]);
				r = write_slot(at, b);
				if (r != E_OK)
					return r;
				at += SLOG_SLOT_BYTES;
			}
#endif
			slog_record(b, SLOG_KIND_EXT_V, p.seq, values, SLOG_VALUES);
			r = write_slot(at, b);
			if (r != E_OK)
				return r;
			at += SLOG_SLOT_BYTES;
			slog_record(b, SLOG_KIND_V, p.seq, values, SLOG_VALUES);
			orc.inflight = true;
			orc.inflight_addr = at + SLOG_R_COMMIT;
			memcpy(orc.pending, values, SLOG_VALUES);
			r = write_slot(at, b);
			orc.inflight = false;
			return r;
		case SLOG_OP_ERASE:
			r = do_erase(&p);
			if (r != E_OK)
				return r;
			break;
		case SLOG_OP_WAIT:
			return E_BUSY;
		default:
			return E_ARG;
		}
	}
	return E_ARG;
}

static uint8_t tidy(void)
{
	struct slog_scan s;
	struct slog_plan p;
	uint8_t r, tries;

	for (tries = 0u; tries < 4u; tries++) {
		scan(&s);
		if (slog_plan(&s, SLOG_WANT_DARK, &p) != SLOG_OP_ERASE)
			return E_OK;
		r = do_erase(&p);
		if (r != E_OK)
			return r;
	}
	return E_ARG;
}

static void payload_of(unsigned int k, uint8_t *out)
{
	uint8_t i;

	for (i = 0u; i < SLOG_VALUES; i++)
		out[i] = (uint8_t)(k * 7u + i * 13u + (k >> 8));
}

/* a new boot: the newest committed values load */
static bool boot_loads(const char *where, unsigned long u)
{
	struct slog_scan s;
	uint8_t v[SLOG_VALUES];

	scan(&s);
	if (orc.have != load(&s, v) || (s.have && memcmp(v, orc.committed, SLOG_VALUES))) {
		EXPECT(0, "%s unit %lu: boot loads %s, the last committed record %s", where, u,
		       s.have ? "a record" : "nothing", orc.have ? "exists" : "does not exist");
		return false;
	}
	return true;
}

/*
 * One cut: the shadow copy gets the state before the unit, with the unit not done (variant 0) or
 * partly done (variant 1: a random part of the programmed bits cleared, or of the erased bits set),
 * then a new boot loads, a dark window tidies and one more save must succeed and load.
 */
static void cut_check(int sector, uint32_t off, int kind, uint8_t value)
{
	static struct ref_state keep;
	uint8_t v, newp[SLOG_VALUES], got[SLOG_VALUES], i;
	int variant;
	struct slog_scan s;

	units++;
	for (variant = 0; variant < (kind ? 3 : 2); variant++) {
		memcpy(shadow_fl, main_fl, sizeof(main_fl));
		keep = orc;
		fl = shadow_fl;
		checking = 1;
		if (variant) {
			if (kind == 0) {
				v = (uint8_t)(value | rnd8()); /* some of the zero bits of value */
				shadow_fl[sector][off] &= v;
			} else {
				/* variant 2: the cells rise unevenly, a commit byte may stay 0x00
				 */
				for (i = 0u; i < ERASE_STEP; i++) {
					if (variant == 1 ||
					    (off + i) % SLOG_SLOT_BYTES != SLOG_R_COMMIT)
						shadow_fl[sector][off + i] |= rnd8();
				}
			}
			ref_byte(base((uint8_t)sector) + off);
		}
		orc.inflight = false;
		if (boot_loads(variant ? "cut inside" : "cut before", units)) {
			EXPECT(tidy() == E_OK, "unit %lu: tidy after the cut", units);
			payload_of(0xBEEFu + units, newp);
			EXPECT(save(newp, true) == E_OK, "unit %lu: save after the cut", units);
			scan(&s);
			EXPECT(load(&s, got) && !memcmp(got, newp, SLOG_VALUES),
			       "unit %lu: the save after the cut loads", units);
		}
		cuts_checked++;
		fl = main_fl;
		checking = 0;
		orc = keep;
	}
}

/* the definition of the CRC, bit by bit: what slog_crc16() is compared with */
static uint16_t crc_bits(uint16_t c, uint8_t v)
{
	int k;

	c ^= (uint16_t)(v << 8);
	for (k = 0; k < 8; k++)
		c = (uint16_t)((c & 0x8000u) != 0u ? (c << 1) ^ 0x1021 : c << 1);
	return c;
}

/*
 * The two-byte messages reach every one of the 65536 states of the CRC, and a third byte steps on
 * from each: 0 and the eight single bits
 */
static void test_crc_steps(void)
{
	static uint8_t seen[65536];
	uint8_t m[3];
	uint32_t i, states = 0u, bad = 0u;
	uint16_t c;
	int k;

	memset(seen, 0, sizeof(seen));
	for (i = 0u; i < 65536u; i++) {
		m[0] = (uint8_t)(i >> 8);
		m[1] = (uint8_t)i;
		c = crc_bits(crc_bits(0xFFFFu, m[0]), m[1]);
		bad += slog_crc16(m, 2u) != c;
		states += seen[c] == 0u;
		seen[c] = 1u;
		for (k = 0; k <= 8; k++) {
			m[2] = (uint8_t)((1u << k) >> 1);
			bad += slog_crc16(m, 3u) != crc_bits(c, m[2]);
		}
	}
	EXPECT(states == 65536u, "every CRC state reached");
	EXPECT(bad == 0u, "the byte steps equal the bit loop");
}

static void test_crc_and_order(void)
{
	static const uint8_t check[] = "123456789";

	EXPECT(slog_crc16(check, 9u) == 0x29B1u, "CRC-16/CCITT-FALSE check value");
	EXPECT(slog_crc16(check, 0u) == 0xFFFFu, "no byte: the start value");
	EXPECT(slog_newer(1u, 0u) && !slog_newer(0u, 1u), "newer 1 > 0");
	EXPECT(slog_newer(0u, 0xFFFFu), "newer across the wrap");
	EXPECT(!slog_newer(5u, 5u), "equal is not newer");
	EXPECT(!slog_newer(0x8000u, 0u) && !slog_newer(0u, 0x8000u), "half way is neither");
}

static void test_pieces(void)
{
	uint8_t i, off, len, seen[SLOG_SLOT_BYTES];

	memset(seen, 0, sizeof(seen));
	for (i = 0u; slog_piece(i, &off, &len); i++) {
		EXPECT(len >= 1u && len <= FLASH_PIECE_BYTES, "piece %u length %u", i, len);
		while (len--)
			seen[off++]++;
	}
	EXPECT(i == SLOG_PIECES, "piece count");
	for (i = 0u; i < SLOG_SLOT_BYTES; i++)
		EXPECT(seen[i] == 1u, "byte %u in exactly one piece", i);
	EXPECT(slog_piece(SLOG_PIECES - 1u, &off, &len) && off == SLOG_R_COMMIT && len == 1u,
	       "commit last");
}

/* golden bytes of both builders (spec/settings/README.md "Layout"), and slot kinds */
static void test_golden(void)
{
	static const uint8_t hdr[SLOG_SLOT_BYTES] = {
		0x53, 0x48, 0x01, 0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xED, 0xB4,
	};
	static const uint8_t rec[SLOG_SLOT_BYTES] = { 0x52, 0x02, 0x12, 0x34, 0x00, 0x01, 0x02,
						      0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
						      0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10,
						      0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
						      0x53, 0x40, 0xFF, 0x00 };
	static const uint8_t ext[SLOG_SLOT_BYTES] = { 0x58, 0x02, 0x12, 0x34, 0x18, 0x19, 0x1A,
						      0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x20, 0x21,
						      0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0xFF,
						      0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
						      0x40, 0xB2, 0xFF, 0x00 };
	/* a record of the firmware before the extension */
	static const uint8_t old[SLOG_SLOT_BYTES] = { 0x52, 0x01, 0x12, 0x34, 0x00, 0x01, 0x02,
						      0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
						      0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10,
						      0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
						      0x6C, 0xEA, 0xFF, 0x00 };
	uint8_t b[SLOG_SLOT_BYTES], pl[SLOG_VALUES], i;

	for (i = 0u; i < SLOG_VALUES; i++)
		pl[i] = i;
	slog_header(b, 1u);
	EXPECT(!memcmp(b, hdr, sizeof(b)), "header bytes");
	slog_record(b, SLOG_KIND_V, 0x1234u, pl, 40u);
	EXPECT(!memcmp(b, rec, sizeof(b)), "record bytes");
	slog_record(b, SLOG_KIND_EXT_V, 0x1234u, pl, 40u);
	EXPECT(!memcmp(b, ext, sizeof(b)), "extension bytes, 0xFF past the last value");
	EXPECT(slog_slot_kind(ext, 1u) == SLOG_SLOT_EXT, "extension at slot 1");
	EXPECT(slog_slot_kind(ext, 0u) == SLOG_SLOT_USED, "extension at slot 0");
	EXPECT(slog_slot_kind(old, 1u) == SLOG_SLOT_RECORD, "a version 1 record");
	EXPECT(slog_ext_ok(ext, 0x1234u), "the extension of its record");
	EXPECT(!slog_ext_ok(ext, 0x1235u) && !slog_ext_ok(ext, 0x1334u),
	       "not the one of another record");
	EXPECT(!slog_ext_ok(rec, 0x1234u) && !slog_ext_ok(hdr, 0x0100u), "no extension");
	b[SLOG_R_COMMIT] = 0x80u;
	EXPECT(!slog_ext_ok(b, 0x1234u), "an extension without its commit byte");
	EXPECT(slog_slot_kind(hdr, 0u) == SLOG_SLOT_HEADER, "header at slot 0");
	EXPECT(slog_slot_kind(hdr, 1u) == SLOG_SLOT_USED, "header at slot 1");
	EXPECT(slog_slot_kind(rec, 1u) == SLOG_SLOT_RECORD, "record at slot 1");
	EXPECT(slog_slot_kind(rec, 0u) == SLOG_SLOT_USED, "record at slot 0");
	memcpy(b, rec, sizeof(b));
	b[SLOG_R_KIND] = 0x53u;
	EXPECT(slog_slot_kind(b, 1u) == SLOG_SLOT_USED, "bad kind byte");
	memcpy(b, rec, sizeof(b));
	b[SLOG_R_PAYLOAD + 5u] ^= 0x10u;
	EXPECT(slog_slot_kind(b, 1u) == SLOG_SLOT_USED, "one payload bit flipped");
	memcpy(b, rec, sizeof(b));
	b[SLOG_R_COMMIT] = 0x01u;
	EXPECT(slog_slot_kind(b, 1u) == SLOG_SLOT_USED, "commit byte not 0x00");
	memset(b, SLOG_ERASED, sizeof(b));
	EXPECT(slog_slot_kind(b, 0u) == SLOG_SLOT_FREE && slog_slot_kind(b, 5u) == SLOG_SLOT_FREE,
	       "free slot");
}

static void test_defaults_table(void)
{
	uint8_t i;

	for (i = 0u; i < SV_COUNT; i++)
		EXPECT(sv_default[i] >= sv_min[i] && sv_default[i] <= sv_max[i],
		       "default of value %u in range", i);
	EXPECT(SV_COUNT <= SLOG_VALUES, "values fit a save");
}

/* no dark window: a save into a clean log works, a full log waits (SL.SPARE), never an erase */
static void test_wait_without_dark(void)
{
	uint8_t p[SLOG_VALUES];
	unsigned int k, waited = 0u, ok = 0u;

	checking = 1;
	memset(main_fl, 0x5A, sizeof(main_fl)); /* foreign data: SL.FIRST */
	memset(&orc, 0, sizeof(orc));
	payload_of(1u, p);
	EXPECT(save(p, false) == E_BUSY, "first save without a header waits");
	EXPECT(tidy() == E_OK, "first dark window formats");
	for (k = 0u; k < 2u * SLOG_SLOTS + 4u; k++) {
		payload_of(k + 2u, p);
		if (save(p, false) == E_OK)
			ok++;
		else
			waited++;
	}
	/* two slots a save, the last slot of a sector stays free; five with SL.VGA, two stay free
	 */
	EXPECT(ok == (SILMA_VGA_IN ? 50u : 126u), "saves without a dark window: %u", ok);
	EXPECT(waited == (SILMA_VGA_IN ? 210u : 134u), "waits once both sectors are full: %u",
	       waited);
	EXPECT(tidy() == E_OK, "dark window");
	payload_of(999u, p);
	EXPECT(save(p, false) == E_OK, "save after the dark window");
	EXPECT(outside == 0u, "no access outside the settings sectors");
	checking = 0;
}

/* the main run with a cut check before every unit */
static void test_power_cut_fuzz(void)
{
	uint8_t p[SLOG_VALUES], seed[SLOG_SLOT_BYTES];
	struct slog_scan s;
	unsigned int k;
	uint16_t c;
	uint8_t r;

	memset(&orc, 0, sizeof(orc));
	for (k = 0u; k < sizeof(main_fl); k++)
		((uint8_t *)main_fl)[k] = rnd8(); /* foreign data in both sectors (SL.FIRST) */
	fl = main_fl;
	EXPECT(boot_loads("first boot", 0u), "nothing to load before the first save");
	EXPECT(tidy() == E_OK, "first dark window");
	/* seed: a version 1 record, SEQ_SEED, slot 1 of sector A (no cut points here) */
	checking = 1;
	payload_of(0u, p);
	memset(&p[SLOG_PAYLOAD], SLOG_ERASED, SLOG_PAYLOAD);
	slog_record(seed, SLOG_KIND_V, SEQ_SEED, p, SLOG_PAYLOAD);
	seed[SLOG_R_VERSION] = 1u;
	c = slog_crc16(seed, SLOG_R_CRC);
	seed[SLOG_R_CRC] = (uint8_t)(c >> 8);
	seed[SLOG_R_CRC + 1u] = (uint8_t)c;
	EXPECT(write_slot(base(0u) + SLOG_SLOT_BYTES, seed) == E_OK, "seed record");
	orc.have = true;
	memcpy(orc.committed, p, SLOG_VALUES);
	checking = 0;
	EXPECT(boot_loads("version 1", 0u), "the old record loads, its extension 0xFF");
	for (k = 1u; k <= SAVES; k++) {
		payload_of(k, p);
		r = save(p, (k % 5u) != 0u);
		if (r == E_BUSY) {
			EXPECT(tidy() == E_OK, "save %u: dark window", k);
			r = save(p, false);
		}
		EXPECT(r == E_OK, "save %u: %u", k, r);
		if ((k % 50u) == 0u)
			EXPECT(tidy() == E_OK, "save %u: dark window", k);
		EXPECT(boot_loads("after save", k), "save %u loads", k);
	}
	scan(&s);
	EXPECT(s.have && s.seq == (uint16_t)(SEQ_SEED + SAVES), "sequence after the wrap: %04X",
	       s.seq);
	printf("fuzz: %lu units (%lu erase steps), %lu cut checks\n", units, erase_units,
	       cuts_checked);
	EXPECT(erase_units > 0u && erase_units % (SECTOR / ERASE_STEP) == 0u,
	       "every erase step was a cut point");
	EXPECT(units > SAVES * 2u * (SLOG_SLOT_BYTES - 1u), "every byte was a cut point");
	EXPECT(outside == 0u, "no access outside the settings sectors");
}

int main(void)
{
	test_crc_and_order();
	test_crc_steps();
	test_pieces();
	test_golden();
	test_defaults_table();
	test_wait_without_dark();
	test_power_cut_fuzz();
	return expect_summary(SILMA_VGA_IN ? "settings_log (analog input)" : "settings_log");
}
