// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the image's updater glue (svc/svc_upd.c, compiled in, layout L1b) over a fake flash
 * engine that holds a 1 MB part and checks every call against the engine's rules: the update scope
 * (spec/flash/README.md FL.UPD: staging slots and boot record log, the live header's sector for
 * reads only) while flash_scope(true) is on, the settings sectors otherwise; programs and erases
 * only inside the write window, the window closed and the scope off again when the glue returns.
 * The real update core (lib/upd_*.c without the installer), lib/upd_ci.c and lib/mccs.c run on it.
 *
 * Cases: no flash access before the first tick (DEBUG: the read arm); the first ticks read only the
 * log and the live header, no tick more than UPD_LOG_STEP records, and no update message is taken
 * before the end; the log read in steps gives what the loader's scan makes of it, for logs of every
 * kind (empty, full, torn, damaged, copied, any sequence number); status identity through
 * svc_upd_serve() and the slave reply; requests that are not update messages stay the service's;
 * ARM holds the slave on 0x37 and the backlight steady (100 %), the user's brightness back after
 * the session; a whole upload of a package (erase of every sector, every 8-byte data write) with
 * COMMIT and install ends in the deliberate reset, the log then holds STAGED and INSTALL of its id;
 * that reset waits for the settings store (UP.T.SAVE), a store that never ends holds it 2 s;
 * reads split at sector ends and at 255 bytes, each read checks in; a window the settings service
 * holds refuses the write (flash error, nothing written) and a resend after it passes; a running
 * PWM refuses the erase; the quiet time aborts a session (nothing appended); the confirmation after
 * UPD_CONF_S_S seconds, once, without a second read of the log, and none for a slot without a valid
 * header; the image's key guard refuses the old key place.
 */
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

/* kernel/kshared.h declares SDCC bit variables the host has no type for: the glue uses k_checkin */
#define SILMA_KERNEL_KSHARED_H
static volatile bool k_checkin;
#undef SILMA_BL_PWM
#define SILMA_BL_PWM 1
#ifndef SILMA_UPD
#define SILMA_UPD 1
#endif

#include "svc/svc_upd.c"
#include "lib/crc32.h"
#include "tests/host/upd_log_ldr.h"

/* the image's data of the panel are bad (svc/svc_panel_data.c) */
static uint8_t no_panel;

uint8_t svc_panel_none(void)
{
	return no_panel;
}

#define PART      0x100000UL
#define SEC       0x1000UL
#define LIVE_HDR  (UPDL_HOME_BANK * UPDL_BANK + UPD_HDR_AT)
#define PCT_USER  42u /* the user's brightness the fake settings store holds */
#define PKG_MAX   0x40000UL
#define MS_PER_S  1000u
#define TICK_MS   5u  /* the DDC/CI service tick */
#define QUIET_PWM 10u /* bl_pwm_quiet() of a running PWM: an edge close */

/* ---- fake flash engine (ip/flash/flash.h) */
static uint8_t part[PART];
static bool fl_scope;       /* flash_scope() */
static bool fl_win;         /* the window is open (ours) */
static bool fl_held;        /* the settings service holds the window: flash_open() says E_ORDER */
static unsigned int fl_bad; /* calls outside the engine's rules */
static unsigned int fl_reads;
static unsigned int fl_progs;
static unsigned int fl_erases;
static unsigned int fl_rd_big; /* reads over 255 bytes or across a sector */

static bool in_upd(uint32_t a, bool write)
{
	uint32_t s = a & ~(SEC - 1u);

	if (s >= UPDL_STAGE_A_START && s < UPDL_STAGE_A_START + UPDL_STAGE_A_SIZE)
		return true;
	if (s >= UPDL_STAGE_B_START && s < UPDL_STAGE_B_START + UPDL_STAGE_B_SIZE)
		return true;
	if (s >= UPDL_LOG_START && s < UPDL_LOG_START + UPDL_LOG_SIZE)
		return true;
	return !write && s == LIVE_HDR;
}

/* the engine's allow check (FL.ALLOW / FL.UPD) of [a, a + n) inside one sector */
static bool fl_ok(uint32_t a, uint16_t n, bool write)
{
	if (n == 0u || (a & (SEC - 1u)) + n > SEC)
		return false;
	if (fl_scope)
		return in_upd(a, write);
	return (a & ~(SEC - 1u)) == FLASH_ALLOW_0 || (a & ~(SEC - 1u)) == FLASH_ALLOW_1;
}

void flash_scope(bool upd)
{
	fl_scope = upd;
}

void flash_read(uint32_t addr, uint8_t XDATA *dst, uint8_t n)
{
	fl_reads++;
	if ((addr & (SEC - 1u)) + n > SEC)
		fl_rd_big++;
	if (!fl_ok(addr, n, false)) {
		fl_bad++;
		memset(dst, 0xFF, n);
		return;
	}
	memcpy(dst, &part[addr], n);
}

uint8_t flash_verify(uint32_t addr, const uint8_t XDATA *src, uint8_t n)
{
	uint8_t i;

	if (!fl_ok(addr, n, false))
		return E_ARG;
	for (i = 0; i < n; i++)
		if (part[addr + i] != (src ? src[i] : 0xFFu))
			return E_FLASH;
	return E_OK;
}

uint8_t flash_open(void)
{
	if (fl_held || fl_win)
		return E_ORDER;
	fl_win = true;
	return E_OK;
}

void flash_close(void)
{
	if (fl_held)
		fl_bad++; /* the settings service's window closed by the updater */
	fl_win = false;
}

uint8_t flash_program(uint32_t addr, const uint8_t XDATA *src, uint8_t n)
{
	uint8_t i;

	fl_progs++;
	if (n == 0u || n > FLASH_PIECE_BYTES || (addr & 0xFFu) + n > 0x100u ||
	    !fl_ok(addr, n, true)) {
		fl_bad++;
		return E_ARG;
	}
	if (!fl_win) {
		fl_bad++;
		return E_ORDER;
	}
	for (i = 0; i < n; i++)
		part[addr + i] &= src[i];
	return E_OK;
}

/* the green LED's erase hook (hal/led_soft.h, every image): every erase runs inside it, none other
 */
static bool led_held;

void led_soft_erase_begin(void)
{
	if (led_held)
		fl_bad++;
	led_held = true;
}

void led_soft_erase_end(void)
{
	if (!led_held)
		fl_bad++;
	led_held = false;
}

uint8_t flash_erase(uint32_t addr)
{
	fl_erases++;
	if (!led_held)
		fl_bad++;
	if ((addr & (SEC - 1u)) != 0u || !fl_ok(addr, (uint16_t)SEC, true)) {
		fl_bad++;
		return E_ARG;
	}
	if (!fl_win) {
		fl_bad++;
		return E_ORDER;
	}
	memset(&part[addr], 0xFF, SEC);
	return E_OK;
}

bool flash_busy(void)
{
	return false;
}

uint8_t flash_status(bool sr2)
{
	(void)sr2;
	return 0u;
}

/* ---- fake kernel, PWM, backlight, settings, slave */
static uint16_t now;
static uint16_t pwm_quiet = BL_PWM_QUIET_ALL;
static uint8_t bl_pct = PCT_USER;
static unsigned int bl_sets;
static jmp_buf reset_jb;
static unsigned int resets;
uint8_t XDATA dbgslave_ci_sub;
uint8_t XDATA dbgslave_ci_buf[DBGSLAVE_CI_DEPTH];
static uint8_t reply[32];
static uint8_t reply_n;

uint16_t k_now16(void)
{
	return now;
}

uint16_t bl_pwm_quiet(void)
{
	if (pwm_quiet != BL_PWM_QUIET_ALL)
		now++; /* time moves on while the glue waits for a steady backlight */
	return pwm_quiet;
}

void svc_bl_brightness(uint8_t pct)
{
	bl_pct = pct;
	bl_sets++;
}

/* the session's steady light: at once, no ramp */
void svc_bl_now(uint8_t pct)
{
	svc_bl_brightness(pct);
}

uint8_t svc_set_get(uint8_t id)
{
	return id == SV_BRIGHTNESS ? PCT_USER : 0u;
}

/* what is left of a save: svc_set_flush() says 1 that often; FLUSH_EVER: it never ends */
#define FLUSH_EVER 0xFFFFu
static unsigned int flush_left;
static unsigned int flush_calls;

uint8_t svc_set_flush(void)
{
	flush_calls++;
	if (flush_left != 0u && flush_left != FLUSH_EVER)
		flush_left--;
	else if (flush_left == 0u)
		return 0u;
	return 1u;
}

void dbgslave_ci_reply(const uint8_t XDATA *buf, uint8_t n)
{
	memcpy(reply, buf, n);
	reply_n = n;
}

void k_reset_deliberate(void)
{
	resets++;
	longjmp(reset_jb, 1);
}

/* ---- host side: DDC/CI frames */

/* one host write of @p (payload, opcode first) as the slave takes it; the glue's answer */
static bool host_write(const uint8_t *p, uint8_t n)
{
	uint8_t cs = UPP_CI_DEST ^ UPP_CI_SRC ^ (uint8_t)(UPP_CI_LEN | n);
	uint8_t i;

	dbgslave_ci_sub = UPP_CI_SRC;
	dbgslave_ci_buf[0] = (uint8_t)(UPP_CI_LEN | n);
	for (i = 0; i < n; i++) {
		dbgslave_ci_buf[1u + i] = p[i];
		cs ^= p[i];
	}
	dbgslave_ci_buf[1u + n] = cs;
	reply_n = 0;
	return svc_upd_serve((uint8_t)(n + 2u));
}

static uint16_t crc16(const uint8_t *p, unsigned int n)
{
	uint16_t c = 0xFFFFu;
	unsigned int i;
	int b;

	for (i = 0; i < n; i++) {
		c ^= (uint16_t)(p[i] << 8);
		for (b = 0; b < 8; b++)
			c = (uint16_t)((c & 0x8000u) ? ((unsigned int)c << 1) ^ 0x1021u :
						       (unsigned int)c << 1);
	}
	return c;
}

static void cmd(uint8_t c, const uint8_t *args, uint8_t na)
{
	uint8_t p[16] = { UPP_OP_TABLE_WRITE, UPP_VCP_CTRL, 0, 0, c };

	memcpy(p + 5, args, na);
	EXPECT(host_write(p, (uint8_t)(5u + na)), "command %u taken", c);
}

/* the data bytes of status offset @off (reply: E4, the offset, the data), their count */
static unsigned int status_of(uint16_t off, uint8_t *out)
{
	const uint8_t p[4] = { UPP_OP_TABLE_READ, UPP_VCP_STATUS, (uint8_t)(off >> 8),
			       (uint8_t)off };

	EXPECT(host_write(p, 4), "status 0x%04X taken", off);
	if (reply_n < 6u || reply[2] != UPP_OP_TABLE_REPLY)
		return 0;
	memcpy(out, reply + 5, (size_t)(reply_n - 6u));
	return reply_n - 6u;
}

/* a data write of @n (4 or 8) bytes at slot offset @off */
static bool data_write(uint32_t off, const uint8_t *d, uint8_t n)
{
	uint8_t p[14] = { UPP_OP_TABLE_WRITE, UPP_VCP_DATA, (uint8_t)((off / 4u) >> 8),
			  (uint8_t)(off / 4u) };
	uint16_t c;

	memcpy(p + 4, d, n);
	c = crc16(p + 2, 2u + n);
	p[4u + n] = (uint8_t)(c >> 8);
	p[5u + n] = (uint8_t)c;
	return host_write(p, (uint8_t)(6u + n));
}

static void arm(uint8_t slot, unsigned long len)
{
	const uint8_t a[8] = { UPP_ARM_MAGIC0,      UPP_ARM_MAGIC1, UPP_ARM_MAGIC2,
			       UPP_ARM_MAGIC3,      slot,           (uint8_t)(len >> 16),
			       (uint8_t)(len >> 8), (uint8_t)len };

	cmd(UPP_CMD_ARM, a, 8);
}

static uint8_t session_err(void)
{
	uint8_t d[8];

	return status_of(UPP_ST_SESSION, d) == 8u ? d[2] : 0xEEu;
}

static void ticks(unsigned int ms)
{
	unsigned int i;

	for (i = 0; i < ms; i += TICK_MS) {
		now = (uint16_t)(now + TICK_MS);
		svc_upd_tick();
	}
}

/* the ticks from a boot to the end of the start (the log and the running image's id read) */
static unsigned int start_up(void)
{
	const uint8_t ids[4] = { UPP_OP_TABLE_READ, UPP_VCP_STATUS, (uint8_t)(UPP_ST_IDS >> 8),
				 (uint8_t)UPP_ST_IDS };
	unsigned int n = 0;
	unsigned int before;

	while (su.phase != UPD_PH_READY && n < 1000u) {
		EXPECT(!host_write(ids, 4), "tick %u: no update message before the log is read", n);
		before = fl_reads;
		ticks(TICK_MS);
		EXPECT(fl_reads - before <= UPD_LOG_STEP, "tick %u: %u flash reads", n,
		       fl_reads - before);
		n++;
	}
	return n;
}

/* one 16-byte record at @at, as lib/upd_log.c writes it */
static void rec_put(uint32_t at, uint8_t kind, uint8_t slot, uint16_t seq, uint32_t id)
{
	uint8_t *r = &part[at];
	uint32_t c;

	memset(r, 0xFF, UPD_BL_REC_SIZE);
	r[UPD_BL_OFF_KIND] = kind;
	r[UPD_BL_OFF_SEQ] = (uint8_t)(seq >> 8);
	r[UPD_BL_OFF_SEQ + 1u] = (uint8_t)seq;
	r[UPD_BL_OFF_SLOT] = slot;
	upd_put32(r + UPD_BL_OFF_ID, &id);
	r[UPD_BL_OFF_TRIES] = (uint8_t)(0xFFu << (rand() % 4));
	c = CRC32_FINAL(crc32_buf(CRC32_INIT, r, UPD_BL_CHECKED));
	upd_put32(r + UPD_BL_OFF_CHECK, &c);
	r[UPD_BL_OFF_COMMIT] = UPD_BL_COMMIT;
}

/* a sector of @n slots in use from sequence number @seq on, some of them torn, damaged or skipped
 */
static void log_fill(uint32_t at, unsigned int n, uint16_t seq)
{
	unsigned int i;
	uint8_t kind;

	for (i = 0; i < n; i++, at += UPD_BL_REC_SIZE) {
		kind = (uint8_t)(1 + rand() % 6); /* 6: no kind of the log */
		rec_put(at, kind,
			kind == UPD_BL_KIND_CONFIRMED || kind == UPD_BL_KIND_BAD ?
				UPD_SLOT_NONE :
				(uint8_t)(rand() % 2),
			(uint16_t)(seq + i), (uint32_t)rand());
		switch (rand() % 12) {
		case 0:
			part[at + UPD_BL_OFF_COMMIT] = 0xFFu; /* a cut before the commit byte */
			break;
		case 1:
			part[at + (unsigned int)rand() % UPD_BL_CHECKED] ^= 0x10u;
			break;
		case 2:
			memset(&part[at], 0xFF, UPD_BL_REC_SIZE); /* nothing of it was written */
			break;
		default:
			break;
		}
	}
}

/* the log read in steps against the loader's scan, over logs of every kind */
static void scan_forms(void)
{
	const unsigned int slots = SEC / UPD_BL_REC_SIZE;
	unsigned int i, k, n0, n1, bad = 0, any = 0, second = 0, full = 0;
	uint16_t seq;

	srand(1);
	for (i = 0; i < 2000u; i++) {
		memset(&part[UPDL_LOG_START], 0xFF, UPDL_LOG_SIZE);
		n0 = rand() % 4 ? (unsigned int)rand() % (slots + 1u) : slots;
		n1 = rand() % 3 ? (unsigned int)rand() % (slots + 1u) : 0u;
		seq = (uint16_t)rand();
		log_fill(UPDL_LOG_START, n0, seq);
		/* the other sector: newer, older, or copies of the same records (a switch) */
		if (rand() % 4 == 0)
			memcpy(&part[UPDL_LOG_START + SEC],
			       &part[UPDL_LOG_START + (slots - n1) * UPD_BL_REC_SIZE],
			       n1 * UPD_BL_REC_SIZE);
		else
			log_fill(UPDL_LOG_START + SEC, n1, (uint16_t)(seq + rand() % 600 - 300));
		memset(&upd_lg, 0xA5, sizeof(upd_lg));
		memset(&ldr_lg, 0x5A, sizeof(ldr_lg));
		upd_log_begin();
		for (k = 1; upd_log_step(); k++)
			;
		ldr_log_scan();
		if (k != 2u * slots / UPD_LOG_STEP + 2u || upd_lg.seq != ldr_lg.seq ||
		    upd_lg.any != ldr_lg.any || upd_lg.active != ldr_lg.active ||
		    upd_lg.free != ldr_lg.free)
			bad++;
		for (k = 0; k < UPD_LG_KEPT; k++)
			if (upd_lg.rec[k].kind != ldr_lg.rec[k].kind ||
			    upd_lg.rec[k].slot != ldr_lg.rec[k].slot ||
			    upd_lg.rec[k].seq != ldr_lg.rec[k].seq ||
			    upd_lg.rec[k].tries != ldr_lg.rec[k].tries ||
			    upd_lg.rec[k].id != ldr_lg.rec[k].id ||
			    upd_lg.rec[k].at != ldr_lg.rec[k].at)
				bad++;
		any += ldr_lg.any;
		second += ldr_lg.active != UPDL_LOG_START;
		full += ldr_lg.free == 0u;
	}
	EXPECT(bad == 0u, "log in steps against the loader's scan: %u differences", bad);
	EXPECT(any > 1000u && second > 200u && full > 200u,
	       "the logs are of every kind: %u with records, %u second sector, %u full", any,
	       second, full);
	memset(&part[UPDL_LOG_START], 0xFF, UPDL_LOG_SIZE);
	EXPECT(!fl_scope && fl_bad == 0u, "scan forms: %u engine calls outside its rules", fl_bad);
}

static uint8_t *load(const char *path, unsigned long *n)
{
	FILE *f = fopen(path, "rb");
	uint8_t *b = malloc(PKG_MAX);

	if (!f || !b) {
		printf("test_svc_upd: cannot open %s\n", path);
		exit(1);
	}
	*n = fread(b, 1, PKG_MAX, f);
	fclose(f);
	return b;
}

/* a boot of the image: fresh glue state; the flash stays */
static void boot(void)
{
	memset(&su, 0, sizeof(su));
	memset(&upd_ci, 0, sizeof(upd_ci));
	svc_upd_start();
}

static void clean_after(const char *what)
{
	EXPECT(!fl_scope && !fl_win, "%s: scope off and window closed after the call", what);
	EXPECT(fl_bad == 0u, "%s: %u engine calls outside its rules", what, fl_bad);
}

int main(int nargs, char **vargs)
{
	const char *dir = nargs > 1 ? vargs[1] : "build/host/upd";
	char path[512];
	unsigned long new_n, old_n, off;
	uint8_t *newp, *oldp, d[8], args[8];
	uint8_t hdr_n;
	unsigned int u, reads0;
	uint32_t id_new, id_old;

	snprintf(path, sizeof(path), "%s/new.slmp", dir);
	newp = load(path, &new_n);
	snprintf(path, sizeof(path), "%s/old.slmp", dir);
	oldp = load(path, &old_n);
	memset(part, 0xFF, sizeof(part));
	/* the running image: the old package's image header in the live slot */
	hdr_n = (uint8_t)(UPD_IH_OFF_ROWS +
			  oldp[UPD_PK_OFF_IMAGE + UPD_IH_OFF_NBANKS] * UPD_ROW_SIZE + UPD_CRC_SIZE);
	memcpy(&part[LIVE_HDR], oldp + UPD_PK_OFF_IMAGE, hdr_n);
	id_old = (uint32_t)oldp[UPD_PK_OFF_IMAGE + hdr_n - 4] << 24 |
		 (uint32_t)oldp[UPD_PK_OFF_IMAGE + hdr_n - 3] << 16 |
		 (uint32_t)oldp[UPD_PK_OFF_IMAGE + hdr_n - 2] << 8 |
		 oldp[UPD_PK_OFF_IMAGE + hdr_n - 1];
	u = (uint8_t)(UPD_IH_OFF_ROWS + newp[UPD_PK_OFF_IMAGE + UPD_IH_OFF_NBANKS] * UPD_ROW_SIZE);
	id_new = (uint32_t)newp[UPD_PK_OFF_IMAGE + u] << 24 |
		 (uint32_t)newp[UPD_PK_OFF_IMAGE + u + 1] << 16 |
		 (uint32_t)newp[UPD_PK_OFF_IMAGE + u + 2] << 8 | newp[UPD_PK_OFF_IMAGE + u + 3];

	/* boot: nothing read before the first tick, then the log and the live header only */
	boot();
	EXPECT(fl_reads == 0u, "no flash read at EV_START (%u)", fl_reads);
	u = start_up();
	EXPECT(fl_reads > 0u && upd_ci.id == id_old, "start: running id %08X (want %08X)",
	       (unsigned int)upd_ci.id, (unsigned int)id_old);
	EXPECT(u * TICK_MS < 2u * MS_PER_S, "start: the log read within 2 s (%u ticks)", u);
	clean_after("start");

	/* status identity: protocol version, board, chip */
	EXPECT(status_of(UPP_ST_IDENTITY, d) == 8u && d[0] == UPP_PROTO_VERSION &&
		       d[1] == UPDL_BOARD_ID && d[2] == UPDL_CHIP_ID,
	       "identity reply");
	clean_after("status");
	/* not update messages: a Get VCP (lib/mccs serves it) and a broken checksum */
	{
		const uint8_t g[2] = { 0x01, 0x10 };

		EXPECT(!host_write(g, 2), "Get VCP stays the service's");
		dbgslave_ci_buf[3] ^= 1u;
		EXPECT(!svc_upd_serve(4u), "a broken checksum stays the service's");
	}

	/* the image's key guard refuses the old key place: no engine call */
	fl_erases = 0;
	EXPECT(upd_keys_guard() == E_UPD_KEYS, "key guard refuses");
	EXPECT(upd_erase(UPD_W_INSTALLER, UPDL_OLD_KEYS_START) == E_UPD_KEYS && fl_erases == 0u,
	       "old key place not erased");

	/* reads split at sector ends and 255 bytes, each read checks in */
	{
		static uint8_t XDATA big[700];

		fl_rd_big = 0;
		k_checkin = false;
		reads0 = fl_reads;
		upd_fl_read(UPDL_STAGE_A_START + SEC - 300u, big, sizeof(big));
		EXPECT(fl_rd_big == 0u && fl_reads - reads0 == 4u && k_checkin,
		       "700-byte read across a sector: %u engine reads", fl_reads - reads0);
		clean_after("split read");
	}

	/* ARM slot A with the package length: the slave held, backlight steady */
	arm(UPD_SLOT_A, new_n);
	EXPECT(svc_upd_hold() && bl_pct == 100u, "armed: hold %d, backlight %u", svc_upd_hold(),
	       bl_pct);
	EXPECT(session_err() == UPP_ERR_NONE, "ARM error %u", session_err());

	/* a running PWM refuses the erase: nothing erased */
	pwm_quiet = QUIET_PWM;
	fl_erases = 0;
	args[0] = 0;
	cmd(UPP_CMD_ERASE, args, 1);
	EXPECT(fl_erases == 0u && session_err() == UPP_ERR_FLASH,
	       "erase refused under a running PWM");
	pwm_quiet = BL_PWM_QUIET_ALL;
	clean_after("PWM refusal");

	/* the upload: every sector erased, every 8-byte unit written */
	for (off = 0; off < new_n; off += 8u) {
		if (off % SEC == 0u) {
			args[0] = (uint8_t)(off / SEC);
			cmd(UPP_CMD_ERASE, args, 1);
		}
		memset(d, 0xFF, 8);
		memcpy(d, newp + off, new_n - off < 8u ? new_n - off : 8u);
		if (off == 0x100u) {
			/* the settings service holds the window: refused, nothing written */
			fl_held = true;
			EXPECT(data_write(off, d, 8u), "held: write taken");
			EXPECT(session_err() == UPP_ERR_FLASH &&
				       part[UPDL_STAGE_A_START + off] == 0xFFu,
			       "held window: flash error, nothing written");
			fl_held = false;
		}
		/* the last unit of 4 bytes when no more remain (the armed length rounds up to 4) */
		EXPECT(data_write(off, d, new_n - off <= 4u ? 4u : 8u), "data write 0x%lX taken",
		       off);
		now = (uint16_t)(now + TICK_MS);
		svc_upd_tick();
	}
	for (off = 0; off < new_n && part[UPDL_STAGE_A_START + off] == newp[off]; off++)
		;
	EXPECT(off == new_n,
	       "slot A holds the package (first difference at 0x%lX of 0x%lX, err %u)", off, new_n,
	       session_err());
	clean_after("upload");

	/* COMMIT with install: STAGED + INSTALL, then the deliberate reset */
	args[0] = UPP_COMMIT_INSTALL;
	memcpy(args + 1, newp + new_n - 4u, 4);
	flush_left = 20u;
	bl_pct = PCT_USER; /* a key dimmed it during the session */
	if (setjmp(reset_jb) == 0) {
		cmd(UPP_CMD_COMMIT, args, 5);
		EXPECT(resets == 0u && bl_pct == 100u,
		       "UP.T.SAVE: no reset before the settings are saved, light %u", bl_pct);
		d[0] = UPP_OP_TABLE_READ;
		d[1] = UPP_VCP_STATUS;
		d[2] = (uint8_t)(UPP_ST_IDS >> 8);
		d[3] = (uint8_t)UPP_ST_IDS;
		EXPECT(!host_write(d, 4) && reply_n == 0u, "%s",
		       "no update message is served any more");
		ticks(MS_PER_S);
		EXPECT(0, "COMMIT with install did not reset");
	}
	EXPECT(resets == 1u && flush_left == 0u && flush_calls == 21u,
	       "one reset (%u), after the save (%u calls)", resets, flush_calls);
	fl_scope = false; /* the reset left the glue mid-call: the hardware forgets it */
	upd_log_scan();
	EXPECT(upd_lg.rec[UPD_SLOT_A].kind && upd_lg.rec[UPD_SLOT_A].id == id_new &&
		       upd_lg.rec[UPD_LG_INSTALL].kind && upd_lg.rec[UPD_LG_INSTALL].id == id_new,
	       "log: STAGED and INSTALL of %08X", (unsigned int)id_new);
	EXPECT(fl_bad == 0u, "commit: %u engine calls outside its rules", fl_bad);

	/* a store that never ends: the reset comes after UPD_SAVE_MS all the same */
	boot();
	(void)start_up();
	flush_left = FLUSH_EVER;
	upd_leave();
	if (setjmp(reset_jb) == 0) {
		ticks(UPD_SAVE_MS - TICK_MS);
		EXPECT(resets == 1u, "%s", "a save that lasts holds the reset");
		ticks(2u * TICK_MS);
		EXPECT(0, "no reset after UPD_SAVE_MS");
	}
	EXPECT(resets == 2u, "the reset after UPD_SAVE_MS (%u)", resets);
	flush_left = 0u;

	/* new boot (as if the loader had not installed yet): a session left quiet is aborted */
	boot();
	bl_pct = PCT_USER;
	(void)start_up();
	arm(upd_free_slot(), new_n);
	EXPECT(svc_upd_hold() && bl_pct == 100u, "second session armed");
	upd_log_scan();
	u = upd_lg.seq;
	ticks(UPP_SESSION_S_S * MS_PER_S + 2u * TICK_MS);
	EXPECT(!svc_upd_hold() && bl_pct == PCT_USER, "quiet time: aborted, backlight %u", bl_pct);
	upd_log_scan();
	EXPECT(upd_lg.seq == u || upd_lg.rec[UPD_LG_CONFIRMED].kind, "abort appends no record");

	/* an image that cannot use its data of the panel does not confirm itself */
	memset(&part[UPDL_LOG_START], 0xFF, UPDL_LOG_SIZE);
	no_panel = 1u;
	boot();
	ticks((UPD_CONF_S_S + 5u) * MS_PER_S);
	no_panel = 0u;
	upd_log_scan();
	EXPECT(!upd_lg.rec[UPD_LG_CONFIRMED].kind, "bad data of the panel: not confirmed");
	clean_after("bad data of the panel");

	/* confirmation: UPD_CONF_S_S s after the first tick, once (on an empty log) */
	memset(&part[UPDL_LOG_START], 0xFF, UPDL_LOG_SIZE);
	boot();
	reads0 = start_up() * TICK_MS;
	upd_log_scan();
	u = upd_lg.seq;
	ticks((UPD_CONF_S_S - 1u) * MS_PER_S - reads0);
	upd_log_scan();
	EXPECT(upd_lg.seq == u && !upd_lg.rec[UPD_LG_CONFIRMED].kind, "no confirmation before %u s",
	       UPD_CONF_S_S);
	reads0 = fl_reads;
	ticks(2u * MS_PER_S);
	EXPECT(fl_reads - reads0 < 8u, "the confirmation does not read the log again: %u reads",
	       fl_reads - reads0);
	upd_log_scan();
	EXPECT(upd_lg.rec[UPD_LG_CONFIRMED].kind && upd_lg.rec[UPD_LG_CONFIRMED].id == id_old,
	       "CONFIRMED of the running image");
	u = upd_lg.seq;
	reads0 = fl_reads;
	ticks(20u * MS_PER_S);
	EXPECT(fl_reads == reads0, "no flash read after the confirmation (%u)", fl_reads - reads0);
	upd_log_scan();
	EXPECT(upd_lg.seq == u, "confirmed once per boot");
	clean_after("confirm");

	/* a live slot without a valid header confirms nothing */
	part[LIVE_HDR] ^= 0xFFu;
	boot();
	(void)start_up();
	upd_log_scan();
	u = upd_lg.seq;
	ticks((UPD_CONF_S_S + 2u) * MS_PER_S);
	upd_log_scan();
	EXPECT(upd_ci.id == 0u && upd_lg.seq == u, "no header: no confirmation");
	clean_after("no header");

	scan_forms();

	free(newp);
	free(oldp);
	return expect_summary("test_svc_upd");
}
