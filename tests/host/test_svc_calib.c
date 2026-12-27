// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the stored calibration table (svc/svc_calib.c, spec/ddcci/README.md "Calibration
 * table", spec/settings/README.md "Calibration sectors") over a NOR model of its two sectors. The
 * power is cut before every byte of every program and before every step of the erase of an upload,
 * also with a part of the bits changed; a new boot must then find the old table whole, or the new
 * one from the commit byte on, and take another upload. Then the messages: points twice, changed,
 * missing, out of place, a bad frame of each kind, the replies of VCP 0x73 and 0x74, a commit
 * without an upload, flash steps that are refused or fail, damaged tables at a boot, the light. A
 * colour matrix, the points 256 .. 258, with some of the tables: whole, in part, damaged.
 * A step at any other address, or a write without an upload, fails the test.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

/* as in test_svc_upd.c: the SDCC objects of kernel/kshared.h; the state block with host padding */
#define SILMA_KERNEL_KSHARED_H
#define __at(a)
#define X_CALIB_SVC 0x0000u
#define X_HDMI_HR   0x1000u
static volatile bool k_checkin;
#undef SILMA_BL_PWM
#define SILMA_BL_PWM 1
#ifndef SVC_CEC_IMAGE
#define SVC_CEC_IMAGE 1 /* and a CEC line */
#endif
#ifndef SILMA_UPD
#define SILMA_UPD 1 /* an update session beside the upload */
#endif

#include "svc/svc_calib.c"

#define SEC        FLASH_SECTOR_BYTES
#define PTS        256u
#define ERASE_STEP 32u
#define PCT_USER   42u
#define NO_TABLE   0xFFFFFFFFu /* seed of "no table" */

uint8_t XDATA dbgslave_ci_sub;
uint8_t XDATA dbgslave_ci_buf[DBGSLAVE_CI_DEPTH];

static uint8_t nor[2][SEC];
static bool win;               /* the write window is open */
static bool held;              /* the settings store has the window */
static bool pwm;               /* the backlight PWM has edges */
static bool cec_busy;          /* a CEC frame is on the line */
static bool upd_hold;          /* an update session is armed */
static bool stuck;             /* a program or erase never ends */
static unsigned int bad_bits;  /* programs left that lose a bit */
static unsigned int bad_erase; /* erases left that leave a byte */
static unsigned int progs;
static unsigned int erases;
static unsigned int outside;
static unsigned int light; /* the brightness set last */
static uint16_t now;

static bool checking; /* inside a cut check: no further cut */
static bool cutting;
static unsigned long cuts;
static uint32_t seed_old, seed_new; /* the tables before and after the upload being cut */

static void cut_check(int s, uint32_t o, bool erase, uint8_t v);

static int sector_of(uint32_t a, uint32_t n)
{
	if (a >= FLASH_CALIB_A_START && a + n <= FLASH_CALIB_A_START + SEC)
		return 0;
	if (a >= FLASH_CALIB_B_START && a + n <= FLASH_CALIB_B_START + SEC)
		return 1;
	outside++;
	return -1;
}

void flash_read(uint32_t addr, uint8_t XDATA *dst, uint8_t n)
{
	int s = sector_of(addr, n);

	if (s >= 0)
		memcpy(dst, &nor[s][addr % SEC], n);
}

uint8_t flash_verify(uint32_t addr, const uint8_t XDATA *src, uint8_t n)
{
	int s = sector_of(addr, n);
	uint8_t i;

	if (s < 0)
		return E_ARG;
	for (i = 0u; i < n; i++)
		if (nor[s][addr % SEC + i] != (src ? src[i] : 0xFFu))
			return E_FLASH;
	return E_OK;
}

uint8_t flash_open(void)
{
	EXPECT(!pwm, "%s", "the window opens under PWM edges");
	if (held || win)
		return E_ORDER;
	win = true;
	return E_OK;
}

void flash_close(void)
{
	EXPECT(win && !held, "%s", "a window that is not ours is closed");
	win = false;
}

bool flash_busy(void)
{
	if (stuck)
		now++;
	return stuck;
}

uint8_t flash_program(uint32_t addr, const uint8_t XDATA *src, uint8_t n)
{
	int s = sector_of(addr, n);
	uint32_t o = addr % SEC;
	uint8_t i;

	progs++;
	EXPECT(win && n != 0u && n <= FLASH_PIECE_BYTES &&
		       o / FLASH_PAGE_BYTES == (o + n - 1u) / FLASH_PAGE_BYTES,
	       "a piece of %u at 0x%X", n, addr);
	if (s < 0)
		return E_ARG;
	for (i = 0u; i < n; i++) {
		if (cutting && !checking)
			cut_check(s, o + i, false, src[i]);
		nor[s][o + i] &= src[i];
	}
	if (bad_bits != 0u) {
		bad_bits--;
		nor[s][o] ^= 0x01u;
	}
	return E_OK;
}

uint8_t flash_erase(uint32_t addr)
{
	int s = sector_of(addr, SEC);
	uint32_t o;

	erases++;
	EXPECT(win && addr % SEC == 0u, "erase at 0x%X", addr);
	if (s < 0)
		return E_ARG;
	for (o = 0u; o < SEC; o += ERASE_STEP) {
		if (cutting && !checking)
			cut_check(s, o, true, 0u);
		memset(&nor[s][o], 0xFF, ERASE_STEP);
	}
	if (bad_erase != 0u) {
		bad_erase--;
		nor[s][SEC - 1u] = 0xFEu;
	}
	return E_OK;
}

uint16_t k_now16(void)
{
	return now;
}

uint16_t bl_pwm_quiet(void)
{
	if (!pwm)
		return BL_PWM_QUIET_ALL;
	now++;
	return 0u;
}

void svc_bl_now(uint8_t pct)
{
	light = pct;
}

void svc_bl_brightness(uint8_t pct)
{
	light = pct;
}

uint8_t svc_set_get(uint8_t id)
{
	return id == SV_BRIGHTNESS ? PCT_USER : 0u;
}

#if SVC_CEC_IMAGE
bool svc_cec_quiet(void)
{
	return !cec_busy;
}
#endif

/* the settings store and the display service: what a new table tells them */
static uint8_t put_src[2];
static unsigned int set_puts;
static unsigned int shows;

uint8_t svc_set_put(uint8_t id, uint8_t v, uint8_t src)
{
	EXPECT(id == SV_COLOUR && v == COLOUR_PRESET_CALIBRATED && cal.have != CAL_NONE,
	       "value %u = %u", id, v);
	put_src[set_puts++ % 2u] = src;
	return E_OK;
}

void svc_disp_calib(void)
{
	shows++;
}

bool svc_upd_hold(void)
{
	return upd_hold;
}

void led_soft_erase_begin(void)
{
}

void led_soft_erase_end(void)
{
}

/* value @c of point @i of the table @seed */
static uint16_t value(uint32_t seed, unsigned int i, unsigned int c)
{
	return (uint16_t)(i * 257u ^ (seed * (c + 3u)));
}

/* a request as the slave gives it: length byte, @n payload bytes, checksum */
static uint8_t send(const uint8_t *p, uint8_t n, uint8_t *out)
{
	uint8_t i;
	uint8_t cs = 0x6Eu ^ 0x51u ^ (0x80u | n);

	memset(dbgslave_ci_buf, 0xEE, sizeof(dbgslave_ci_buf));
	dbgslave_ci_buf[0] = 0x80u | n;
	for (i = 0u; i < n; i++) {
		dbgslave_ci_buf[1u + i] = p[i];
		cs ^= p[i];
	}
	dbgslave_ci_buf[1u + n] = cs;
	n = svc_calib_serve();
	memcpy(out, dbgslave_ci_buf, sizeof(dbgslave_ci_buf));
	return n;
}

static void point_raw(unsigned int i, uint16_t r, uint16_t g, uint16_t b)
{
	uint8_t out[DBGSLAVE_CI_DEPTH];
	const uint8_t m[] = { 0xE7u,  0x74u,  0u,     0u,     1u,     HI8(i), LO8(i),
			      HI8(r), LO8(r), HI8(g), LO8(g), HI8(b), LO8(b) };

	EXPECT(send(m, sizeof(m), out) == 0u, "point %u: a reply", i);
	now++;
}

static void point_of(uint32_t seed, unsigned int i)
{
	point_raw(i, value(seed, i, 0u), value(seed, i, 1u), value(seed, i, 2u));
}

/* 1: point @i reads as @seed has it, 0: other values, -1: the null message */
static int point_is(uint32_t seed, unsigned int i)
{
	uint8_t out[DBGSLAVE_CI_DEPTH];
	const uint8_t name[] = { 0xE7u, 0x74u, 0u, 0u, 2u, HI8(i), LO8(i) };
	const uint8_t rd[] = { 0xE2u, 0x74u, 0u, 0u };
	unsigned int c;
	uint8_t n;
	uint8_t cs = 0x50u;

	EXPECT(send(name, sizeof(name), out) == 0u, "%s", "the name of a point has a reply");
	n = send(rd, sizeof(rd), out);
	if (n == SVC_CALIB_NOT_MINE)
		return -1;
	EXPECT(n == 12u && out[0] == 0x6Eu && out[1] == 0x89u && out[2] == 0xE4u && !out[3] &&
		       !out[4],
	       "reply of %u bytes", n);
	for (c = 0u; c < n; c++)
		cs ^= out[c];
	EXPECT(cs == 0u, "reply checksum off by %02X", cs);
	for (c = 0u; c < 3u; c++)
		if (U16(out[5u + 2u * c], out[6u + 2u * c]) != value(seed, i, c))
			return 0;
	return 1;
}

static void ticks(unsigned int n)
{
	while (n-- != 0u) {
		now += 5u;
		svc_calib_tick();
	}
}

static void boot(void)
{
	win = false;
	memset(&cal, 0xA5, sizeof(cal));
	cal_mx = 0xA5u;
	cal_high = 0xA5u;
	cal_rd_high = 0xA5u;
	svc_calib_start();
	ticks(100u);
}

/* the tables with this bit in their seed have a matrix */
#define SEED_MX 0x1000u

static void upload(uint32_t seed)
{
	unsigned int i;

	for (i = 0u; i < PTS + (seed & SEED_MX ? CAL_MX_ROWS : 0u); i++)
		point_of(seed, i);
}

static void commit(void)
{
	svc_calib_commit();
	ticks(100u);
}

/* the table in use is that of @seed, every point */
static bool table_is(uint32_t seed)
{
	unsigned int i;

	if (seed == NO_TABLE)
		return cal.have == CAL_NONE;
	if (cal.have == CAL_NONE || cal.up != CAL_NONE)
		return false;
	for (i = 0u; i < PTS; i++)
		if (point_is(seed, i) != 1)
			return false;
	if (svc_calib_table() != cal.have + (seed & SEED_MX ? 3u : 1u))
		return false;
	for (; i < PTS + CAL_MX_ROWS; i++)
		if (point_is(seed, i) != (seed & SEED_MX ? 1 : -1))
			return false;
	return true;
}

/*
 * the power goes before a unit of the upload (byte @o of a program, a step of the erase), then with
 * some of its bits changed; after each the next boot, and now and then another upload
 */
static void cut_check(int s, uint32_t o, bool erase, uint8_t v)
{
	static uint8_t flash[2][SEC];
	static uint32_t rng = 0x1234567u;
	uint8_t buf[DBGSLAVE_CI_DEPTH];
	struct cal_svc keep = cal;
	const uint8_t keep_mx[] = { cal_mx, cal_high, cal_rd_high };
	uint16_t t = now;
	unsigned int kind, k;

	checking = true;
	memcpy(flash, nor, sizeof(flash));
	memcpy(buf, dbgslave_ci_buf, sizeof(buf));
	for (kind = 0u; kind < 2u; kind++) {
		if (kind == 1u && !erase) {
			rng = rng * 1103515245u + 12345u;
			nor[s][o] &= (uint8_t)(v | (rng >> 16) | 1u);
		} else if (kind == 1u) {
			for (k = 0u; k < ERASE_STEP; k++) {
				rng = rng * 1103515245u + 12345u;
				nor[s][o + k] |= (uint8_t)(rng >> 16);
			}
		}
		k = progs + erases;
		boot();
		EXPECT(k == progs + erases, "%s", "a boot writes");
		EXPECT(table_is(seed_old), "cut at sector %d + 0x%X kind %u", s, o, kind);
		if (++cuts % 61u == 0u) {
			upload(99u);
			commit();
			EXPECT(table_is(99u), "upload after the cut at %d + 0x%X", s, o);
			boot();
			EXPECT(table_is(99u), "its boot after the cut at %d + 0x%X", s, o);
		}
		memcpy(nor, flash, sizeof(flash));
	}
	cal = keep;
	cal_mx = keep_mx[0];
	cal_high = keep_mx[1];
	cal_rd_high = keep_mx[2];
	now = t;
	win = true;
	memcpy(dbgslave_ci_buf, buf, sizeof(buf));
	checking = false;
}

/* an upload over each state of the sectors, cut everywhere */
static void power_cuts(void)
{
	uint32_t n;

	memset(nor, 0xFF, sizeof(nor));
	boot();
	EXPECT(table_is(NO_TABLE) && point_is(0u, 0u) == -1, "%s", "a table on an empty flash");
	seed_old = NO_TABLE;
	for (n = 1u; n <= 3u; n++) {
		seed_new = n * 0x1235u;
		cutting = true;
		upload(seed_new);
		commit();
		cutting = false;
		EXPECT(table_is(seed_new), "upload %u", n);
		boot();
		EXPECT(table_is(seed_new), "upload %u after a boot", n);
		seed_old = seed_new;
	}
	EXPECT(cal.seq == 3u, "table number %u", cal.seq);
}

static void messages(void)
{
	uint8_t out[DBGSLAVE_CI_DEPTH];
	const uint8_t size[] = { 0xE2u, 0x73u, 0u, 0u };
	const uint8_t size_end[] = { 0xE2u, 0x73u, 0u, 9u };
	const uint8_t want[] = {
		0x6Eu, 0x8Cu, 0xE4u, 0u, 0u, 1u, 0u, 1u, 0u, 1u, 0u, 16u, 16u, 16u
	};
	const uint8_t block[] = { 0xE2u, 0x75u, 0u, 0u };
	const uint8_t upd[] = { 0xE7u, 0xF0u, 0u, 0u };
	const uint8_t tail[] = { 0xE7u, 0x74u, 0u, 9u };
	const uint8_t shifted[] = { 0xE7u, 0x74u, 0u, 9u, 1u, 0u, 5u, 1u, 2u, 3u, 4u, 5u, 6u };
	const uint8_t high[] = { 0xE7u, 0x74u, 0u, 0u, 1u, 1u, 5u, 1u, 2u, 3u, 4u, 5u, 6u };
	const uint8_t higher[] = { 0xE7u, 0x74u, 0u, 0u, 1u, 2u, 1u, 1u, 2u, 3u, 4u, 5u, 6u };
	const uint8_t cut[] = { 0xE7u, 0x74u, 0u, 0u, 1u, 0u, 5u, 1u, 2u, 3u, 4u, 5u };
	const uint8_t sub[] = { 0xE7u, 0x74u, 0u, 0u, 3u, 0u, 5u, 1u, 2u, 3u, 4u, 5u, 6u };
	const uint8_t to_size[] = { 0xE7u, 0x73u, 0u, 0u, 1u, 0u, 5u, 1u, 2u, 3u, 4u, 5u, 6u };
	unsigned int p, i;
	uint32_t was = seed_old;

	EXPECT(send(size, sizeof(size), out) == 15u && memcmp(out, want, sizeof(want)) == 0, "%s",
	       "the table size");
	EXPECT(send(size_end, sizeof(size_end), out) == 6u && out[1] == 0x83u && out[4] == 9u, "%s",
	       "the end of the table size");
	EXPECT(send(block, sizeof(block), out) == SVC_CALIB_NOT_MINE, "%s", "VCP 75 is answered");
	EXPECT(send(upd, sizeof(upd), out) == SVC_CALIB_NOT_MINE, "%s", "an update message taken");

	/* no upload: a point in the middle and a commit do nothing */
	p = progs + erases;
	point_of(7u, 5u);
	commit();
	EXPECT(p == progs + erases && table_is(was), "%s", "a write without an upload");

	/* the sixth point missing: the commit waits for it; no odd message fills it */
	for (i = 0u; i < PTS; i++)
		if (i != 5u)
			point_of(7u, i);
	(void)send(tail, sizeof(tail), out);
	(void)send(shifted, sizeof(shifted), out);
	(void)send(high, sizeof(high), out);
	(void)send(higher, sizeof(higher), out);
	(void)send(cut, sizeof(cut), out);
	(void)send(sub, sizeof(sub), out);
	(void)send(to_size, sizeof(to_size), out);
	EXPECT(point_is(7u, 5u) == -1 && point_is(7u, 6u) == 1, "%s", "the missing point");
	commit();
	EXPECT(cal.up != CAL_NONE, "%s", "a table with a hole is committed");
	p = erases;
	point_raw(6u, 1u, 2u, 3u);
	EXPECT(point_is(7u, 6u) == 1, "%s", "a point is changed");
	point_of(7u, 5u);
	svc_calib_commit();
	ticks(1u);
	point_raw(0u, 1u, 2u, 3u); /* a new upload during the check: dropped */
	ticks(100u);
	EXPECT(table_is(7u) && p == erases, "%s", "the table with the late point");

	/* point 0 twice at the start is one, later it starts again */
	p = erases;
	point_of(8u, 0u);
	point_of(8u, 0u);
	EXPECT(erases == p + 1u, "%u erases for a point 0 sent twice", erases - p);
	point_of(8u, 1u);
	point_of(9u, 0u);
	EXPECT(erases == p + 2u && point_is(9u, 0u) == 1 && point_is(8u, 1u) == -1, "%s",
	       "a new start");
	boot();
	EXPECT(table_is(7u), "%s", "an upload that was left");
}

static void faults(void)
{
	unsigned int p;

	/* each leaves point 0 out, and the table in use */
	held = true;
	point_of(11u, 0u);
	held = false;
	EXPECT(table_is(7u), "%s", "an upload without the window");
	pwm = true;
	point_of(11u, 0u);
	pwm = false;
	EXPECT(table_is(7u), "%s", "an upload under PWM edges");
#if SVC_CEC_IMAGE
	cec_busy = true;
	point_of(11u, 0u);
	cec_busy = false;
	EXPECT(table_is(7u), "%s", "an erase under a CEC frame");
#endif
	bad_erase = 1u;
	point_of(11u, 0u);
	EXPECT(table_is(7u), "%s", "an upload on a bad erase");
	stuck = true;
	point_of(11u, 0u);
	stuck = false;
	EXPECT(table_is(7u) && !win, "%s", "an upload on a stuck flash");

	/* a point that does not read back spoils the table: its commit must fail */
	upload(11u);
	EXPECT(point_is(11u, 9u) == 1, "%s", "a good point");
	point_of(12u, 0u);
	bad_bits = 1u;
	point_of(12u, 1u);
	EXPECT(point_is(12u, 1u) == 0, "%s", "a bad point reads as sent");

	/* the head does not read back: the old table stays, now and at the next boot */
	upload(13u);
	svc_calib_commit();
	bad_bits = 1u;
	ticks(100u);
	EXPECT(bad_bits == 0u && table_is(7u), "%s", "a bad head");
	boot();
	EXPECT(table_is(7u), "%s", "a bad head at the boot");

	/* the newest table damaged: the one before it; both: none; then a new one */
	upload(14u);
	commit();
	EXPECT(table_is(14u), "%s", "table 14");
	p = cal.have;
	nor[p][CAL_POINTS_AT + 700u] ^= 0x10u;
	boot();
	EXPECT(table_is(7u), "%s", "the older table behind a damaged one");
	nor[p ^ 1u][CAL_POINTS_AT + CAL_PT_MARK] = 0x01u;
	boot();
	EXPECT(table_is(NO_TABLE), "%s", "two damaged tables");
	upload(15u);
	commit();
	boot();
	EXPECT(table_is(15u), "%s", "a table after two damaged ones");

	/* the numbers wrap */
	cal.seq = 0xFFFEu;
	upload(15u);
	commit();
	upload(16u);
	commit();
	boot();
	EXPECT(table_is(16u) && cal.seq == 0u, "number %u after the last", cal.seq);
	upload(17u);
	commit();
	boot();
	EXPECT(table_is(17u) && cal.seq == 1u, "number %u", cal.seq);
}

static void backlight(void)
{
	light = PCT_USER;
	point_of(18u, 0u);
	EXPECT(light == 100u, "light %u in an upload", light);
	ticks(CAL_LIGHT_MS / 5u - 2u);
	EXPECT(light == 100u, "light %u before its time", light);
	ticks(3u);
	EXPECT(light == PCT_USER, "light %u after an upload that stopped", light);
	point_of(18u, 1u);
	EXPECT(light == 100u && point_is(18u, 1u) == 1, "%s", "the upload goes on");
	upload(18u);
	commit();
	EXPECT(light == PCT_USER && table_is(18u), "light %u after the commit", light);
	point_of(19u, 0u);
	upd_hold = true;
	ticks(CAL_LIGHT_MS / 5u + 2u);
	EXPECT(light == 100u, "light %u in an update session", light);
	upd_hold = false;
	ticks(1u);
	EXPECT(light == PCT_USER, "light %u after the session", light);
}

/* the preset Calibrated: a commit chooses and saves it, a boot does not; the curves by parts */
static void preset(void)
{
	const uint8_t *p;
	unsigned int n, i;

	memset(nor, 0xFF, sizeof(nor));
	set_puts = 0u;
	shows = 0u;
	boot();
	EXPECT(svc_calib_table() == 0u && set_puts == 0u && shows == 0u, "%s", "no table");
	upload(20u);
	EXPECT(svc_calib_table() == 0u && set_puts == 0u, "%s", "an upload is no table yet");
	commit();
	EXPECT(svc_calib_table() == 1u && set_puts == 2u && put_src[0] == SV_SRC_DDC &&
		       put_src[1] == SV_SRC_KEY && shows == 1u,
	       "table %u, %u set_puts, %u shows", svc_calib_table(), set_puts, shows);
	commit();
	EXPECT(set_puts == 2u && shows == 1u, "%s", "a save without an upload");
	win = false;
	svc_calib_start();
	EXPECT(svc_calib_table() == 0u, "%s", "a boot: not before the check");
	ticks(100u);
	EXPECT(svc_calib_table() == 1u && set_puts == 2u && shows == 2u, "%s",
	       "a boot: shown, no save");
	upload(21u);
	for (n = 0u; n < 3u * SVC_CALIB_PARTS; n++) {
		p = svc_calib_points((uint8_t)n);
		for (i = 0u; i < SVC_CALIB_PART_POINTS; i++)
			EXPECT(U16(p[2u * i], p[2u * i + 1u]) ==
				       value(20u, n % SVC_CALIB_PARTS * SVC_CALIB_PART_POINTS + i,
					     n / SVC_CALIB_PARTS),
			       "part %u value %u", n, i);
	}
	commit();
	EXPECT(svc_calib_table() == 2u && set_puts == 4u && shows == 3u, "%s", "the other sector");
}

/* the matrix beside the table: in any order after point 0, whole or not at all */
static void matrix(void)
{
	const uint8_t *p;
	unsigned int i, c, was;

	memset(nor, 0xFF, sizeof(nor));
	boot();
	was = progs + erases;
	point_of(SEED_MX, PTS);
	EXPECT(was == progs + erases, "%s", "a row without an upload");
	upload(30u);
	commit();
	EXPECT(table_is(30u) && svc_calib_table() == 1u, "%s", "a table without a matrix");
	/* rows first, row 0 is not a new point 0; a part of the rows does not commit */
	was = erases;
	point_of(SEED_MX, 0u);
	point_of(SEED_MX, PTS + 2u);
	point_of(SEED_MX, PTS);
	point_of(SEED_MX, PTS);
	for (i = 1u; i < PTS; i++)
		point_of(SEED_MX, i);
	EXPECT(erases == was + 1u, "%u erases", erases - was);
	commit();
	EXPECT(cal.up != CAL_NONE && svc_calib_table() == 1u, "%s", "a part of a matrix committed");
	EXPECT(point_is(SEED_MX, PTS + 1u) == -1 && point_is(SEED_MX, PTS + 2u) == 1, "%s",
	       "the missing row");
	point_raw(PTS + 2u, 1u, 2u, 3u);
	EXPECT(point_is(SEED_MX, PTS + 2u) == 1, "%s", "a row is changed");
	point_of(SEED_MX, PTS + 1u);
	commit();
	EXPECT(table_is(SEED_MX) && svc_calib_table() == 4u, "%s", "a table with a matrix");
	for (i = 0u; i < CAL_MX_ROWS; i++) {
		p = svc_calib_row((uint8_t)i);
		for (c = 0u; c < 3u; c++)
			EXPECT(U16(p[2u * c], p[2u * c + 1u]) == value(SEED_MX, PTS + i, c),
			       "row %u value %u", i, c);
	}
	boot();
	EXPECT(table_is(SEED_MX), "%s", "its boot");
	/* a damaged row: the table goes on without the matrix */
	nor[1][CAL_POINTS_AT + CAL_SUM_BYTES + 9u] ^= 0x04u;
	boot();
	EXPECT(svc_calib_table() == 2u && point_is(SEED_MX, 77u) == 1, "%s", "a damaged matrix");
	/* the head of an image that does not know the matrix has none, whatever lies in the rows */
	nor[1][CAL_POINTS_AT + CAL_SUM_BYTES + 9u] ^= 0x04u;
	nor[1][CAL_H_MX] = 0xFFu;
	boot();
	EXPECT(svc_calib_table() == 1u, "%s", "a changed head");
	upload(31u);
	commit();
	EXPECT(table_is(31u), "%s", "the next table without a matrix");
}

/* the check value of CRC-16/CCITT-FALSE */
static void crc(void)
{
	const char *p = "123456789";

	crc_start();
	while (*p)
		crc_add((uint8_t)*p++);
	EXPECT(cal.crc_hi == 0x29u && cal.crc_lo == 0xB1u, "CRC %02X%02X", cal.crc_hi, cal.crc_lo);
}

int main(void)
{
	crc();
	power_cuts();
	messages();
	faults();
	backlight();
	preset();
	matrix();
	EXPECT(outside == 0u, "%u flash steps outside the sectors", outside);
	EXPECT(cuts > 11000u, "%lu cuts", cuts);
	printf("power cuts: %lu\n", cuts);
	return expect_summary("test_svc_calib");
}
