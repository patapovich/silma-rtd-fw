// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the settings service (svc/svc_set.c, compiled in) over a fake flash engine that
 * holds the two settings sectors in RAM (NOR rules: a program only clears bits, an erase sets the
 * whole sector to 0xFF). The fake kernel runs every posted EV_SET_STEP at 1 ms per call and fires
 * the TMR_SET timer when the test asks. Built twice: release (load, erase and program at boot) and
 * DEBUG (-DSILMA_DEBUG=1: nothing on the flash before the bench's arms, SL.ARM, and the B3.2 hook).
 *
 * Rules (spec/settings/README.md): SL.LOAD (empty, factory, old 10-value and out-of-range
 * records), SL.EXT (version 1 records, a save in two slots, a change between them), SL.FIRST,
 * SL.SOURCE / BLD.DDC, SL.DEBOUNCE, SL.ORDER, SL.APPEND after a cut, SL.ERASE / SL.SPARE (dark
 * window, the wait), SL.FLUSH (the save before an update's reset), BLD.FLASH (the piece quiet
 * window), SL.ONLY (no address outside the two sectors), the fail / retry / SET_FAILS_MAX path, the
 * stuck flash (SET_BUSY_MAX_MS), and the calls to the other sides (svc_bl_brightness,
 * svc_led_values, EV_OSD_VALUES), the migration of the retired LED rows (spec/led_menu.md).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

/*
 * kernel/kshared.h declares SDCC bit variables the host compiler has no type for; the service
 * uses only X_SET_CUT and X_SET_SVC of it, through __at(), which the host has no use for (plain
 * objects), and X_DDCCI_SVC for the size check of its state block: on the host a block large
 * enough for the padded host layout of the struct (the firmware's check uses kernel/kshared.h)
 */
#define SILMA_KERNEL_KSHARED_H
#define __at(a)
#define X_SET_SVC   0x0000u
#define X_DDCCI_SVC 0x1000u
/* the PWM build: bl_pwm_quiet() is a function the test answers (dark window, piece window) */
#undef SILMA_BL_PWM
#define SILMA_BL_PWM 1
/* svc_set_flush(), which only the images with the updater have */
#ifndef SILMA_UPD
#define SILMA_UPD 1
#endif

#include "svc/svc_set.c"
#include "svc/svc_vcp.c"
#if SILMA_VGA_IN
#include "lib/vga_store.c"
#endif

#define PIECES (2u * SLOG_PIECES) /* of a save: the extension and the record */

/* the most EV_SET_STEP calls one drive runs before the test calls it stuck */
#define STEPS_MAX 50000u
/* the most TMR_SET events timers fires in a row */
#define TIMERS_MAX 16u
/* flash_busy polls a program or an erase stays busy in the fake */
#define FL_BUSY_POLLS 3u
/* the most program calls the fake logs */
#define FL_LOG_MAX 64u
/* the factory bytes the fake puts in the sectors (m3-3b: not a Silma pattern) */
#define FACTORY_0 0x55u
#define FACTORY_1 0xAAu

/* ---- fake flash engine (ip/flash/flash.h) */
static uint8_t fl[SLOG_SECTORS][SLOG_SECTOR_BYTES];
static bool fl_open;
static unsigned int fl_bad;    /* calls outside the two sectors or out of order (SL.ONLY) */
static unsigned int fl_reads;  /* flash_read() calls */
static unsigned int fl_status; /* flash_status() calls */
static unsigned int fl_opens;  /* flash_open() calls */
static unsigned int fl_erases; /* flash_erase() calls */
static uint8_t fl_erased[4];   /* the sectors erased, in order */
static unsigned int fl_progs;  /* program pieces: flash_program() bytes up to a read-back */
static bool fl_in_piece;       /* a piece has bytes and no read-back yet */
static uint32_t fl_piece_end;  /* the address after its last byte */
static uint32_t fl_log_at[FL_LOG_MAX];
static uint8_t fl_log_n[FL_LOG_MAX];
static uint16_t fl_log_t[FL_LOG_MAX];         /* k_now16() of each program */
static unsigned int fl_busy;                  /* polls left of the running program / erase */
static unsigned int fl_polls = FL_BUSY_POLLS; /* busy polls of the next program / erase */
static unsigned int fl_verify_fail;           /* the next n flash_verify() calls fail */
static unsigned int fl_erase_bad;             /* the next n erases leave one byte 0x00 */
static unsigned int fl_cut_after; /* the power goes after this many more programs (0 = never) */
static bool fl_cut;               /* the power went: the drive stops */

static uint8_t *fl_at(uint32_t addr, uint16_t n)
{
	uint8_t s;

	for (s = 0u; s < SLOG_SECTORS; s++)
		if (addr >= sector_base(s) && addr + n <= sector_base(s) + SLOG_SECTOR_BYTES)
			return &fl[s][addr - sector_base(s)];
	fl_bad++;
	return NULL;
}

void flash_read(uint32_t addr, uint8_t XDATA *dst, uint8_t n)
{
	const uint8_t *p = fl_at(addr, n);

	fl_reads++;
	if (p)
		memcpy(dst, p, n);
}

uint8_t flash_open(void)
{
	fl_opens++;
	if (fl_open) {
		fl_bad++; /* a window left open (flash.h: E_ORDER) */
		return E_ORDER;
	}
	fl_open = true;
	return E_OK;
}

void flash_close(void)
{
	fl_open = false;
	fl_in_piece = false;
}

uint8_t flash_program(uint32_t addr, const uint8_t XDATA *src, uint8_t n)
{
	uint8_t *p = fl_at(addr, n);
	uint8_t i;

	/* flash.h: E_ARG for a piece that is too long or crosses a page (FL.PIECE); the service
	 * programs one port byte per call (FL.PIECE), each right after the last one of its piece
	 */
	if (!fl_open || fl_busy != 0u || n != 1u ||
	    addr / FLASH_PAGE_BYTES != (addr + n - 1u) / FLASH_PAGE_BYTES ||
	    (fl_in_piece && addr != fl_piece_end))
		fl_bad++;
	if (p)
		for (i = 0u; i < n; i++)
			p[i] &= src[i]; /* NOR: a program clears bits only */
	fl_busy = fl_polls;
	fl_piece_end = addr + n;
	if (fl_in_piece) {
		/* the next byte of the piece: one log entry per piece */
		if (fl_progs - 1u < FL_LOG_MAX)
			fl_log_n[fl_progs - 1u] += n;
		return E_OK;
	}
	fl_in_piece = true;
	if (fl_progs < FL_LOG_MAX) {
		fl_log_at[fl_progs] = addr;
		fl_log_n[fl_progs] = n;
		fl_log_t[fl_progs] = k_now16();
	}
	fl_progs++;
	/* a cut after the first byte of a piece: the rest of the piece never comes */
	if (fl_cut_after != 0u && --fl_cut_after == 0u)
		fl_cut = true;
	return E_OK;
}

#if LED_SOFT_IMAGE
/* the green LED's erase hook (hal/led_soft.h): every erase command runs inside it, none other */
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

#define LED_HELD() led_held
#else
#define LED_HELD() true
#endif

uint8_t flash_erase(uint32_t addr)
{
	uint8_t *p = fl_at(addr, SLOG_SECTOR_BYTES);

	if (!fl_open || fl_busy != 0u || !p || p != fl[addr == FLASH_SETTINGS_B_START] ||
	    !LED_HELD())
		fl_bad++;
	if (fl_erases < ARRAY_LEN(fl_erased))
		fl_erased[fl_erases] = addr == FLASH_SETTINGS_B_START ? 1u : 0u;
	fl_erases++;
	if (p) {
		memset(p, SLOG_ERASED, SLOG_SECTOR_BYTES);
		if (fl_erase_bad != 0u) {
			fl_erase_bad--;
			p[SLOG_SECTOR_BYTES / 2u] = 0u;
		}
	}
	fl_busy = fl_polls;
	return E_OK;
}

uint8_t flash_status(bool sr2)
{
	fl_status++;
	return sr2 ? FLASH_LOCK_SR2 : FLASH_LOCK_SR1;
}

bool flash_busy(void)
{
	if (fl_busy == 0u)
		return false;
	fl_busy--;
	return true;
}

uint8_t flash_verify(uint32_t addr, const uint8_t XDATA *src, uint8_t n)
{
	const uint8_t *p = fl_at(addr, n);
	uint8_t i;

	fl_in_piece = false; /* a read-back ends the piece */
	if (fl_busy != 0u)
		fl_bad++;
	if (fl_verify_fail != 0u) {
		fl_verify_fail--;
		return E_FLASH;
	}
	if (!p)
		return E_FLASH;
	for (i = 0u; i < n; i++)
		if (p[i] != (src ? src[i] : SLOG_ERASED))
			return E_FLASH;
	return E_OK;
}

/* ---- fake PWM, kernel and the other sides */
static uint16_t quiet = BL_PWM_QUIET_ALL;
static uint16_t now;
static bool step_due;
static bool tmr_due;
static uint16_t tmr_ms;
static unsigned int tmr_starts;
static unsigned int osd_posts;
static unsigned int other_posts;
static unsigned int wink_posts; /* EV_LED_WINK: the reset blink */
static unsigned int plug_posts; /* EV_REPLUG: a change of variable refresh */
static unsigned int card_posts; /* EV_OSD_RESET: the settings reset card */
static uint8_t bl_pct = 0xFFu;
static unsigned int bl_calls;
/* the last svc_led_values() arguments: picture, searching, no signal, swap */
static uint8_t led_v[4] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu };
static unsigned int led_calls;
static uint8_t cts_set = 0xFFu; /* Contrast of the last svc_disp_values(); 0xFF = never called */
static uint8_t shp_set = 0xFFu; /* Sharpness of the same call */
static uint8_t col_set = 0xFFu; /* the colour preset of the same call */
static unsigned int cts_calls, cts_syncs;
static uint8_t aspect_set = 0xFFu; /* last svc_disp_aspect_set() id; 0xFF = never called */

uint16_t bl_pwm_quiet(void)
{
	return quiet;
}

uint16_t k_now16(void)
{
	return now;
}

void k_post(uint8_t svc, uint8_t ev)
{
	if (svc == SVC_SET && ev == EV_SET_STEP)
		step_due = true;
	else if (svc == SVC_OSD && ev == EV_OSD_VALUES)
		osd_posts++;
	else if (svc == SVC_LED && ev == EV_LED_WINK)
		wink_posts++;
	else if (svc == SVC_OSD && ev == EV_OSD_RESET)
		card_posts++;
	else if (svc == SVC_HDMI && ev == EV_REPLUG)
		plug_posts++;
	else
		other_posts++;
}

void k_timer_start(uint8_t id, uint16_t ms)
{
	if (id != TMR_SET) {
		other_posts++;
		return;
	}
	tmr_due = true;
	tmr_ms = ms;
	tmr_starts++;
}

void k_timer_stop(uint8_t id)
{
	if (id == TMR_SET)
		tmr_due = false;
}

void svc_bl_brightness(uint8_t pct)
{
	bl_pct = pct;
	bl_calls++;
}

void svc_led_values(uint8_t pic, uint8_t search, uint8_t nosig, uint8_t swap)
{
	led_v[0] = pic;
	led_v[1] = search;
	led_v[2] = nosig;
	led_v[3] = swap;
	led_calls++;
}

uint8_t svc_disp_aspect_set(uint8_t id)
{
	aspect_set = id;
	return E_OK;
}

void svc_disp_values(const uint8_t *live)
{
	cts_set = live[SV_CONTRAST];
	shp_set = live[SV_SHARPNESS];
	col_set = live[SV_COLOUR];
	cts_calls++;
}

#if SILMA_AUDIO_OUT
/* Audio, Volume, Audio mute of the last svc_audio_values(); 0xFF = never called */
static uint8_t aud_v[3] = { 0xFFu, 0xFFu, 0xFFu };
static unsigned int aud_calls;

void svc_audio_values(const uint8_t *live)
{
	aud_v[0] = live[SV_AUDIO];
	aud_v[1] = live[SV_VOLUME];
	aud_v[2] = live[SV_AUDIO_MUTE];
	aud_calls++;
}
#endif

#if SVC_CEC_IMAGE
static uint8_t cec_set = 0xFFu; /* the last svc_cec_setting(); 0xFF = never called */
static bool cec_calm = true;    /* svc_cec_quiet() */

void svc_cec_setting(uint8_t on)
{
	cec_set = on;
}

bool svc_cec_quiet(void)
{
	return cec_calm;
}

#define CEC_GOT(v)   (cec_set == (v))
#define CEC_FORGET() ((void)(cec_set = 0xFFu))
#else
#define CEC_GOT(v)   ((void)(v), true)
#define CEC_FORGET() ((void)0)
#endif

void svc_disp_pic_sync(void)
{
	cts_syncs++;
}

/* the LED service holds the store's four LED values */
static bool led_live(void)
{
	return led_v[0] == set_svc.live[SV_LED_PICTURE] &&
	       led_v[1] == set_svc.live[SV_LED_SEARCH] &&
	       led_v[2] == set_svc.live[SV_LED_NOSIGNAL] && led_v[3] == set_svc.live[SV_LED_SWAP];
}

/* ---- drive */

/* the posted steps, 1 ms each, until none is posted, the power goes, or @max calls */
static unsigned int steps(unsigned int max)
{
	unsigned int n = 0u;

	while (step_due && !fl_cut && n < max) {
		step_due = false;
		now++;
		svc_set_run(EV_SET_STEP);
		n++;
	}
	return n;
}

/* the TMR_SET event after its time, then its steps; false when no timer runs */
static bool timer(void)
{
	if (!tmr_due || fl_cut)
		return false;
	tmr_due = false;
	now = (uint16_t)(now + tmr_ms);
	svc_set_run(EV_TIMER);
	(void)steps(STEPS_MAX);
	return true;
}

/*
 * the TMR_SET events one after the other, at most TIMERS_MAX (the SL.SPARE tidy look comes back
 * every SET_TIDY_MS while the PWM runs, so a timer may never stop)
 */
static void timers(void)
{
	unsigned int i;

	for (i = 0u; i < TIMERS_MAX && timer(); i++)
		;
}

static void counts_clear(void)
{
	fl_bad = 0u;
	fl_reads = 0u;
	fl_status = 0u;
	fl_opens = 0u;
	fl_erases = 0u;
	memset(fl_erased, 0xFF, sizeof(fl_erased));
	fl_progs = 0u;
	tmr_starts = 0u;
	osd_posts = 0u;
	other_posts = 0u;
	wink_posts = 0u;
	card_posts = 0u;
	bl_calls = 0u;
	led_calls = 0u;
}

/* a power-up: RAM cleared (crt0; not the DEBUG hook block), EV_START, then the posted steps */
static void boot_only(void)
{
	memset(&set_svc, 0, sizeof(set_svc));
	memset(&set_led, 0, sizeof(set_led)); /* power-on: no custom LED set */
	fl_in_piece = false;
	fl_cut = false;
	fl_cut_after = 0u;
	fl_busy = 0u;
	fl_open = false;
	step_due = false;
	tmr_due = false;
	counts_clear();
	svc_set_run(EV_START);
}

static void boot(void)
{
	boot_only();
	(void)steps(STEPS_MAX);
}

static void flash_fill(uint8_t v)
{
	memset(fl, v, sizeof(fl));
}

static void flash_factory(void)
{
	uint16_t i;

	for (i = 0u; i < SLOG_SECTOR_BYTES; i++) {
		fl[0][i] = (i & 1u) != 0u ? FACTORY_1 : FACTORY_0;
		fl[1][i] = (i & 1u) != 0u ? FACTORY_0 : FACTORY_1;
	}
}

static void put_header(uint8_t s, uint16_t erases)
{
	uint8_t b[SLOG_SLOT_BYTES];

	slog_header(b, erases);
	memcpy(&fl[s][0], b, SLOG_SLOT_BYTES);
}

/* a record of payload version 1: the firmware before the extension */
static void put_record(uint8_t s, uint8_t slot, uint16_t seq, const uint8_t *payload)
{
	uint8_t b[SLOG_SLOT_BYTES];
	uint16_t c;

	slog_record(b, SLOG_KIND_V, seq, payload, SLOG_PAYLOAD);
	b[SLOG_R_VERSION] = 1u;
	c = slog_crc16(b, SLOG_R_CRC);
	b[SLOG_R_CRC] = (uint8_t)(c >> 8);
	b[SLOG_R_CRC + 1u] = (uint8_t)c;
	memcpy(&fl[s][(uint16_t)slot * SLOG_SLOT_BYTES], b, SLOG_SLOT_BYTES);
}

/* one slot of a save of the store defaults with HDMI CEC @cec */
static void put_part(uint8_t s, uint8_t slot, uint8_t part, uint16_t seq, uint8_t cec)
{
	uint8_t v[SV_COUNT];

	memcpy(v, sv_default, sizeof(v));
	v[SV_CEC] = cec;
	slog_record(&fl[s][(uint16_t)slot * SLOG_SLOT_BYTES], part, seq, v, SV_COUNT);
}

static uint8_t kind(uint8_t s, uint8_t slot)
{
	return slog_slot_kind(&fl[s][(uint16_t)slot * SLOG_SLOT_BYTES], slot);
}

/* both sectors header-valid and empty: the state after SL.FIRST */
static void flash_fresh(void)
{
	flash_fill(SLOG_ERASED);
	put_header(0u, 1u);
	put_header(1u, 1u);
}

/* a save in slots @slot (its extension) and @slot + 1 */
static bool saved_at(uint8_t s, uint8_t slot)
{
	return kind(s, slot) == SLOG_SLOT_EXT && kind(s, (uint8_t)(slot + 1u)) == SLOG_SLOT_RECORD;
}

/* the store defaults as a record payload */
static void payload_defaults(uint8_t *p)
{
	memcpy(p, sv_default, SLOG_PAYLOAD);
}

static bool live_defaults(void)
{
	uint8_t i;

	for (i = 0u; i < SV_COUNT; i++)
		if (svc_set_get(i) != sv_default[i])
			return false;
	return true;
}

#if SILMA_DEBUG
/* the bench's read arm (DB65 = A3) taken one step per DDC/CI tick, then its steps */
static void arm_read(void)
{
	uint8_t i;

	set_cut[CUT_ARM_READ] = CUT_ARM_STEP_KEY | SET_ARM_STEPS;
	for (i = 0u; i < SET_ARM_STEPS; i++) {
		(void)svc_set_cut_poll();
		(void)steps(STEPS_MAX);
	}
}

static void arm_write(void)
{
	set_cut[CUT_ARM_WRITE] = CUT_ARM_KEY;
	(void)svc_set_cut_poll();
}

#endif

/* a power-up and the timers it starts; DEBUG: with both arms, as the bench does it */
static void boot_armed(void)
{
	boot();
#if SILMA_DEBUG
	arm_read();
	arm_write();
#endif
	timers();
}

/* ---- tests */

/* SL.LOAD + SL.FIRST: an empty log and the factory's own data both load the defaults; release
 * erases A and writes its header, then B, at boot (always dark here)
 */
static void test_first(void)
{
	uint8_t pass;
	uint8_t s;

	for (pass = 0u; pass < 2u; pass++) {
		if (pass == 0u)
			flash_fill(SLOG_ERASED);
		else
			flash_factory();
		boot_only();
		EXPECT(svc_set_put(SV_BRIGHTNESS, 50u, SV_SRC_KEY) == E_BUSY, "pass %u: %s", pass,
		       "a change before the load is refused (E_BUSY)");
		EXPECT(live_defaults() && led_calls == 1u && led_live() &&
			       led_v[0] == sv_default[SV_LED_PICTURE],
		       "pass %u: %s", pass, "EV_START: defaults live, LED values handed over");
		(void)steps(STEPS_MAX);
#if SILMA_DEBUG
		EXPECT(fl_reads == 0u && fl_opens == 0u && fl_status == 0u && !set_svc.loaded,
		       "pass %u: %s", pass, "DEBUG boot: no flash access before the arms (SL.ARM)");
		arm_read();
		EXPECT(fl_erases == 0u && fl_opens == 0u && set_svc.loaded && tmr_due &&
			       tmr_ms == SET_RETRY_MS,
		       "pass %u: %s", pass, "read arm: loaded, the erase waits for the write arm");
		arm_write();
		timers();
#endif
		EXPECT(set_svc.loaded && live_defaults() && bl_pct == sv_default[SV_BRIGHTNESS] &&
			       aspect_set == sv_default[SV_ASPECT] && cts_set == 50u &&
			       osd_posts == 1u,
		       "pass %u: %s", pass, "load: defaults, backlight and OSD told");
		EXPECT(fl_erases == 2u && fl_erased[0] == 0u && fl_erased[1] == 1u, "pass %u: %s",
		       pass, "SL.FIRST: A erased first, then B");
		for (s = 0u; s < SLOG_SECTORS; s++)
			EXPECT(kind(s, 0u) == SLOG_SLOT_HEADER && kind(s, 1u) == SLOG_SLOT_FREE,
			       "pass %u sector %u: %s", pass, s, "header written, no record");
		EXPECT(fl_bad == 0u && !fl_open && set_svc.phase == SET_PH_IDLE && !tmr_due,
		       "pass %u: %s", pass, "only the two sectors, window closed, idle");
	}
}

/* SL.SOURCE / SL.DEBOUNCE / SL.ORDER: a key change waits SET_DEBOUNCE_MS from the newest one, then
 * goes in pieces in address order, the commit byte last and alone; the next boot loads it
 */
static void test_key_save(void)
{
	uint8_t slot_at;
	unsigned int i;

	flash_fresh();
	boot_armed();
	counts_clear();
	EXPECT(svc_set_put(SV_BRIGHTNESS, 40u, SV_SRC_KEY) == E_OK && bl_pct == 40u &&
		       svc_set_get(SV_BRIGHTNESS) == 40u && osd_posts == 0u,
	       "%s", "key change: live at once, backlight follows, the OSD made it (no post)");
	EXPECT(tmr_due && tmr_ms == SET_DEBOUNCE_MS && fl_progs == 0u, "%s",
	       "SL.DEBOUNCE: the timer runs, nothing written yet");
	(void)svc_set_put(SV_BRIGHTNESS, 41u, SV_SRC_KEY);
	(void)svc_set_put(SV_OSD_POSITION, 3u, SV_SRC_KEY);
	(void)svc_set_put(SV_ASPECT, 5u, SV_SRC_KEY);
	EXPECT(tmr_starts == 4u && fl_progs == 0u, "%s", "every change starts the debounce again");
	(void)timer();
	EXPECT(fl_progs == PIECES && saved_at(0u, 1u) && set_svc.saves == 1u &&
		       set_svc.err == E_OK && !set_svc.want,
	       "%s", "one save in A slots 1 and 2 after the debounce");
	slot_at = 0u;
	for (i = 0u; i < PIECES; i++) {
		if (i > 0u && fl_log_at[i] <= fl_log_at[i - 1u])
			slot_at = 1u;
	}
	EXPECT(slot_at == 0u, "%s", "SL.ORDER: pieces in address order");
	EXPECT(fl_log_at[PIECES - 1u] ==
			       FLASH_SETTINGS_A_START + 2u * SLOG_SLOT_BYTES + SLOG_R_COMMIT &&
		       fl_log_n[PIECES - 1u] == 1u,
	       "%s", "SL.ORDER: the commit byte last, alone");
	EXPECT(fl_bad == 0u && fl_erases == 0u && !fl_open, "%s", "no erase, window closed");
	aspect_set = 0xFFu;
	boot_armed();
	EXPECT(svc_set_get(SV_ASPECT) == 5u && aspect_set == 5u, "aspect at the next boot: %u",
	       aspect_set);
	EXPECT(svc_set_get(SV_BRIGHTNESS) == 41u && svc_set_get(SV_OSD_POSITION) == 3u &&
		       bl_pct == 41u && svc_set_get(SV_CONTRAST) == sv_default[SV_CONTRAST],
	       "%s", "next boot loads the saved values");
}

/* BLD.DDC / SL.SOURCE: a DDC/CI change is live only and tells the OSD; argument and range checks */
static void test_ddc_and_args(void)
{
	uint8_t live[SV_COUNT];
	uint8_t img[SV_COUNT];
	uint16_t gen;

	flash_fresh();
	boot_armed();
	counts_clear();
	EXPECT(svc_set_put(SV_CONTRAST, 70u, SV_SRC_DDC) == E_OK &&
		       svc_set_get(SV_CONTRAST) == 70u && osd_posts == 1u && !tmr_due,
	       "%s", "DDC change: live, OSD told, no save timer");
	EXPECT(cts_set == 70u, "DDC contrast: handed to the display service, got %u", cts_set);
	cts_calls = 0u;
	EXPECT(svc_set_put(SV_CONTRAST, 101u, SV_SRC_DDC) == E_ARG && cts_calls == 0u, "%s",
	       "contrast above 100: refused, nothing handed over");
	EXPECT(col_set == sv_default[SV_COLOUR] && svc_set_put(SV_COLOUR, 3u, SV_SRC_DDC) == E_OK &&
		       col_set == 3u,
	       "%s", "colour preset: the default at the load, a DDC change handed over");
	EXPECT(svc_set_put(SV_COLOUR, 6u + SILMA_CALIB, SV_SRC_DDC) == E_ARG && col_set == 3u &&
		       !tmr_due,
	       "%s", "colour preset above the last: refused");
	EXPECT(svc_set_put(SV_COLOUR, 5u, SV_SRC_DDC) == E_OK && col_set == 5u &&
		       svc_set_get(SV_COLOUR) == 5u &&
		       set_svc.img[SV_COLOUR] == sv_default[SV_COLOUR] && !tmr_due,
	       "%s", "the user colours from DDC/CI: live, not in the saved image");
	(void)svc_set_put(SV_COLOUR, sv_default[SV_COLOUR], SV_SRC_DDC);
	osd_posts = 1u;
	cts_calls = 0u;
	cts_syncs = 0u;
	svc_set_run(EV_SET_PICTURE);
	EXPECT(cts_syncs == 1u && fl_progs == 0u, "%s",
	       "EV_SET_PICTURE: one seek pass, no store work");
	EXPECT(svc_set_put(SV_SHARPNESS, 5u, SV_SRC_KEY) == E_ARG && cts_calls == 0u, "%s",
	       "sharpness above 4: refused, nothing handed over");
	EXPECT(svc_set_put(SV_BRIGHTNESS, 20u, SV_SRC_DDC) == E_OK && bl_pct == 20u &&
		       osd_posts == 2u,
	       "%s", "DDC brightness: the backlight follows");
	memcpy(live, set_svc.live, sizeof(live));
	memcpy(img, set_svc.img, sizeof(img));
	gen = set_svc.gen;
	EXPECT(svc_set_put(SV_LED_MENU + LED_MF_COUNT, 0u, SV_SRC_KEY) == E_ARG &&
		       svc_set_put(SV_BRIGHTNESS, (uint8_t)(sv_max[SV_BRIGHTNESS] + 1u),
				   SV_SRC_KEY) == E_ARG &&
		       svc_set_put(SV_BRIGHTNESS, 30u, (uint8_t)(SV_SRC_DDC + 1u)) == E_ARG,
	       "%s", "E_ARG: id, value above its maximum, source");
	EXPECT(memcmp(live, set_svc.live, sizeof(live)) == 0 &&
		       memcmp(img, set_svc.img, sizeof(img)) == 0 && gen == set_svc.gen &&
		       !tmr_due && osd_posts == 2u && bl_pct == 20u,
	       "%s", "E_ARG: store, image, timers and sides unchanged");
	counts_clear();
	EXPECT(svc_set_put(SV_CONTRAST, 70u, SV_SRC_DDC) == E_OK && osd_posts == 0u, "%s",
	       "the same value: no post");
	EXPECT(svc_set_put(SV_LED_PICTURE, LED_V_MAX, SV_SRC_KEY) == E_OK && led_calls == 1u &&
		       led_v[0] == LED_V_MAX && led_v[2] == sv_default[SV_LED_NOSIGNAL] &&
		       bl_calls == 0u,
	       "%s", "LED change: svc_led_values at once with all values");
	(void)svc_set_put(SV_LED_NOSIGNAL, 0u, SV_SRC_KEY);
	(void)svc_set_put(SV_LED_SEARCH, LED_V(LED_LV_25, LED_COL_BOTH, LED_STY_BLINK), SV_SRC_KEY);
	(void)svc_set_put(SV_LED_SWAP, 1u, SV_SRC_KEY);
	EXPECT(led_calls == 4u && led_live() && led_v[3] == 1u && tmr_due, "%s",
	       "LED search / no-signal / swap changes: all values again, debounce runs");
	EXPECT(svc_set_put(SV_LED_PICTURE, (uint8_t)(LED_V_MAX + 1u), SV_SRC_KEY) == E_ARG &&
		       svc_set_put(SV_LED_SWAP, 2u, SV_SRC_KEY) == E_ARG && led_calls == 4u,
	       "%s", "LED values above their range: E_ARG, nothing handed over");
	(void)timer();
	boot_armed();
	EXPECT(svc_set_get(SV_CONTRAST) == sv_default[SV_CONTRAST] &&
		       svc_set_get(SV_BRIGHTNESS) == sv_default[SV_BRIGHTNESS] &&
		       svc_set_get(SV_LED_PICTURE) == LED_V_MAX &&
		       svc_set_get(SV_LED_NOSIGNAL) == 0u && svc_set_get(SV_LED_SWAP) == 1u &&
		       led_live(),
	       "%s", "next boot: DDC values gone, key values (LED) loaded and handed over");
}

/* the user colours of the store are @gr, @gg, @gb with green's black level @kg */
static bool user_is(const uint8_t *v, uint8_t gr, uint8_t gg, uint8_t gb, uint8_t kg)
{
	return v[SV_COLOUR] == COLOUR_PRESET_USER && v[SV_GAIN_RED] == gr &&
	       v[SV_GAIN_GREEN] == gg && v[SV_GAIN_BLUE] == gb && v[SV_BLACK_RED] == 128u &&
	       v[SV_BLACK_GREEN] == kg && v[SV_BLACK_BLUE] == 128u;
}

/*
 * spec/settings/README.md "Colour values": the user colours start from the preset in use, a key
 * change of one or their choice by a key saves them all, DDC/CI saves nothing, a preset keeps them
 */
static void test_user_colours(void)
{
	uint8_t i;

	flash_fresh();
	boot_armed();
	counts_clear();
	cts_calls = 0u;
	EXPECT(svc_set_put(SV_COLOUR, COLOUR_PRESET_WARM, SV_SRC_DDC) == E_OK &&
		       svc_set_put(SV_BLACK_GREEN, 140u, SV_SRC_DDC) == E_OK &&
		       user_is(set_svc.live, 255u, 228u, 186u, 140u) &&
		       svc_set_get(SV_COLOUR_TEMP) == 20u && cts_calls == 2u && osd_posts == 2u &&
		       !tmr_due && set_svc.gen == set_svc.gen_flash,
	       "%s", "DDC/CI: from Warm, one value moved, handed over, nothing to save");
	EXPECT(svc_set_put(SV_BLACK_GREEN, 255u, SV_SRC_DDC) == E_ARG &&
		       svc_set_put(SV_COLOUR_TEMP, 9u, SV_SRC_KEY) == E_ARG && cts_calls == 2u,
	       "%s", "out of range: refused");
	/* saturation by a key: that value alone is saved */
	EXPECT(svc_set_put(SV_SATURATION, 60u, SV_SRC_KEY) == E_OK && tmr_due &&
		       set_svc.img[SV_SATURATION] == 60u &&
		       set_svc.img[SV_COLOUR] == sv_default[SV_COLOUR] &&
		       set_svc.img[SV_BLACK_GREEN] == 128u,
	       "%s", "saturation alone");
	(void)timer();
	boot_armed();
	EXPECT(svc_set_get(SV_SATURATION) == 60u &&
		       svc_set_get(SV_COLOUR) == sv_default[SV_COLOUR] &&
		       svc_set_get(SV_BLACK_GREEN) == 128u,
	       "%s", "next boot: what DDC/CI set is gone");
	/* DDC/CI values, then their choice by a key: all of them are saved */
	(void)svc_set_put(SV_COLOUR, COLOUR_PRESET_COOL, SV_SRC_DDC);
	(void)svc_set_put(SV_GAIN_RED, 200u, SV_SRC_DDC);
	EXPECT(!tmr_due, "%s", "nothing to save yet");
	EXPECT(svc_set_put(SV_COLOUR, COLOUR_PRESET_USER, SV_SRC_KEY) == E_OK && tmr_due &&
		       user_is(set_svc.img, 200u, 240u, 255u, 128u) &&
		       set_svc.img[SV_COLOUR_TEMP] == 63u,
	       "%s", "the choice by a key takes all");
	(void)timer();
	boot_armed();
	EXPECT(user_is(set_svc.live, 200u, 240u, 255u, 128u) && col_set == COLOUR_PRESET_USER, "%s",
	       "next boot: the user colours");
#if SILMA_CALIB
	/* the calibration table saves itself alone, whatever DDC/CI set of the user colours */
	(void)svc_set_put(SV_GAIN_RED, 90u, SV_SRC_DDC);
	EXPECT(svc_set_put(SV_COLOUR, COLOUR_PRESET_CALIBRATED, SV_SRC_KEY) == E_OK && tmr_due &&
		       set_svc.img[SV_COLOUR] == COLOUR_PRESET_CALIBRATED &&
		       set_svc.img[SV_GAIN_RED] == 200u,
	       "%s", "calibrated: saved alone");
	(void)timer();
	boot_armed();
	EXPECT(svc_set_get(SV_COLOUR) == COLOUR_PRESET_CALIBRATED &&
		       col_set == COLOUR_PRESET_CALIBRATED,
	       "%s", "next boot: calibrated");
	(void)svc_set_put(SV_COLOUR, COLOUR_PRESET_USER, SV_SRC_KEY);
	(void)timer();
#endif
	/* again without a change: no save */
	(void)svc_set_put(SV_COLOUR, COLOUR_PRESET_USER, SV_SRC_KEY);
	EXPECT(!tmr_due, "%s", "the same colours: no save");
	/* a preset and back: kept */
	(void)svc_set_put(SV_COLOUR, COLOUR_PRESET_NATIVE, SV_SRC_KEY);
	(void)svc_set_put(SV_COLOUR, COLOUR_PRESET_USER, SV_SRC_KEY);
	EXPECT(user_is(set_svc.live, 200u, 240u, 255u, 128u), "%s", "a preset and back");
	/* a key change of one value under a preset, to the value it has already */
	(void)svc_set_put(SV_COLOUR, COLOUR_PRESET_NATIVE, SV_SRC_KEY);
	EXPECT(svc_set_put(SV_GAIN_RED, 200u, SV_SRC_KEY) == E_OK &&
		       user_is(set_svc.img, 200u, 255u, 255u, 128u) &&
		       user_is(set_svc.live, 200u, 255u, 255u, 128u),
	       "%s", "from Native, although the store still had 200");
	/* a temperature sets the gains */
	(void)svc_set_put(SV_COLOUR_TEMP, 20u, SV_SRC_KEY);
	EXPECT(user_is(set_svc.img, 255u, 228u, 186u, 128u) && set_svc.img[SV_COLOUR_TEMP] == 20u,
	       "%s", "5000 K");
	/* a group of them alone (the reset rows of the menu pages) */
	EXPECT(svc_set_defaults(SV_COLOUR_TEMP, SV_BLACK_BLUE) == E_OK, "%s", "a group reset");
	for (i = SV_COLOUR_TEMP; i <= SV_BLACK_BLUE; i++)
		EXPECT(svc_set_get(i) == sv_default[i], "value %u: %u", i, svc_set_get(i));
	(void)svc_set_put(SV_COLOUR_TEMP, 20u, SV_SRC_KEY);
	EXPECT(svc_set_reset() == E_OK && live_defaults(), "%s", "a reset takes them too");
	/* every value of the extension comes back; a record from before these values: defaults */
	(void)svc_set_put(SV_INPUT_RANGE, 2u, SV_SRC_KEY);
	(void)svc_set_put(SV_HUE, 100u, SV_SRC_KEY);
	(void)svc_set_put(SV_GAMMA, 4u, SV_SRC_KEY);
	(void)svc_set_put(SV_BLACK_BLUE, 254u, SV_SRC_KEY);
	timers();
	(void)timer();
	boot_armed();
	EXPECT(svc_set_get(SV_INPUT_RANGE) == 2u && svc_set_get(SV_HUE) == 100u &&
		       svc_set_get(SV_GAMMA) == 4u && svc_set_get(SV_BLACK_BLUE) == 254u,
	       "%s", "next boot: range, hue, gamma, black level");
	flash_fresh();
	put_part(0u, 1u, SLOG_KIND_EXT_V, 3u, 0u);
	put_part(0u, 2u, SLOG_KIND_V, 3u, 0u);
	memset(&fl[0][SLOG_SLOT_BYTES + SLOG_R_PAYLOAD + 1u], SLOG_ERASED, SLOG_PAYLOAD - 1u);
	{
		uint8_t *b = &fl[0][SLOG_SLOT_BYTES];
		uint16_t c = slog_crc16(b, SLOG_R_CRC);

		b[SLOG_R_CRC] = (uint8_t)(c >> 8);
		b[SLOG_R_CRC + 1u] = (uint8_t)c;
	}
	boot_armed();
	EXPECT(svc_set_get(SV_CEC) == 0u, "%s", "the extension of the older form loads");
	for (i = SV_INPUT_RANGE; i < SV_COUNT; i++)
		EXPECT(svc_set_get(i) == sv_default[i], "value %u never saved: %u", i,
		       svc_set_get(i));
}

/* SL.LOAD: an old record (10 values, the rest 0xFF) and a value out of range give defaults */
static void test_old_record(void)
{
	uint8_t p[SLOG_PAYLOAD];

	flash_fresh();
	memset(p, SLOG_ERASED, sizeof(p));
	p[SV_BRIGHTNESS] = 33u;
	p[SV_CONTRAST] = 44u;
	p[SV_ORIENTATION] = (uint8_t)(sv_max[SV_ORIENTATION] + 4u); /* out of range */
	p[SV_COLOUR] = 2u;
	p[SV_INPUT] = 0u;
	p[SV_POWER_SAVING] = 0u;
	p[SV_OSD_POSITION] = 8u;
	p[SV_START_CARDS] = 1u;
	p[SV_OSD_BLEND] = 0u;
	p[SV_FIELDS_WAY] = 0u;
	aspect_set = SLOG_ERASED; /* never called */
	put_record(0u, 1u, 5u, p);
	boot_armed();
	EXPECT(svc_set_get(SV_SHARPNESS) == 0u && shp_set == 0u, "%s",
	       "a record from before the Sharpness row (0xFF): off");
	/* a key change of it: handed over, saved in the last byte of the record, loaded again */
	EXPECT(svc_set_put(SV_SHARPNESS, 3u, SV_SRC_KEY) == E_OK && shp_set == 3u, "%s",
	       "sharpness key change: handed over");
	(void)timer();
	EXPECT(fl[0][3u * SLOG_SLOT_BYTES + SLOG_R_PAYLOAD + SV_SHARPNESS] == 3u, "%s",
	       "sharpness saved");
	shp_set = 0xFFu;
	boot_armed();
	EXPECT(svc_set_get(SV_SHARPNESS) == 3u && shp_set == 3u, "%s", "sharpness loaded");
	EXPECT(svc_set_get(SV_BRIGHTNESS) == 33u && svc_set_get(SV_CONTRAST) == 44u &&
		       cts_set == 44u && svc_set_get(SV_COLOUR) == 2u && col_set == 2u &&
		       svc_set_get(SV_OSD_POSITION) == 8u && svc_set_get(SV_START_CARDS) == 1u &&
		       svc_set_get(SV_OSD_BLEND) == 0u,
	       "%s", "old record: its 10 values load");
	EXPECT(svc_set_get(SV_ORIENTATION) == sv_default[SV_ORIENTATION], "%s",
	       "out of range: default");
	EXPECT(svc_set_get(SV_SIGNAL_INFO) == sv_default[SV_SIGNAL_INFO] &&
		       svc_set_get(SV_SIGNAL_DELAY) == sv_default[SV_SIGNAL_DELAY] &&
		       svc_set_get(SV_LED_PICTURE) == sv_default[SV_LED_PICTURE] &&
		       svc_set_get(SV_LED_SEARCH) == sv_default[SV_LED_SEARCH] &&
		       svc_set_get(SV_LED_NOSIGNAL) == sv_default[SV_LED_NOSIGNAL] &&
		       svc_set_get(SV_LED_SWAP) == sv_default[SV_LED_SWAP] && led_live(),
	       "%s", "rows 10-22 (0xFF > max, no old LED byte): defaults, LED values handed over");
	EXPECT(svc_set_get(SV_ASPECT) == sv_default[SV_ASPECT] &&
		       aspect_set == sv_default[SV_ASPECT],
	       "%s", "a record older than the aspect row: the default, handed over");
	EXPECT(fl_progs == 0u && fl_erases == 0u && fl_bad == 0u, "%s",
	       "a load writes nothing (header-valid sectors)");
}

/*
 * spec/led_menu.md "Migration of the old rows": a record of the old LED rows (led_active 0..2,
 * led_save 0..2, the new bytes 0xFF) loads as the new values; a record of the new form keeps its
 * values. The old bytes are Volume and Audio mute now (spec/settings/README.md "A retired byte used
 * again"): an old record gives their defaults, never the LED choice, a new one what they hold
 */
static void test_led_migrate(void)
{
	static const uint8_t pic[3] = { LED_V_FACTORY_PICTURE,
					LED_V(LED_LV_100, LED_COL_OFF, LED_STY_STEADY),
					LED_V(LED_LV_50, LED_COL_GREEN, LED_STY_STEADY) };
	static const uint8_t nosig[3] = { LED_V(LED_LV_100, LED_COL_OFF, LED_STY_STEADY),
					  LED_V(LED_LV_100, LED_COL_RED, LED_STY_BREATH),
					  LED_V_FACTORY_NOSIGNAL };
	uint8_t p[SLOG_PAYLOAD];
	uint8_t a;
	uint8_t v;

	for (a = 0u; a <= 3u; a++) {
		for (v = 0u; v <= 3u; v++) {
			flash_fresh();
			memset(p, SLOG_ERASED, sizeof(p));
			p[SV_BRIGHTNESS] = 40u;
			p[SV_RETIRED_LED_ACTIVE] = a; /* 3: above the old range */
			p[SV_RETIRED_LED_SAVE] = v;
			put_record(0u, 1u, 5u, p);
			boot_armed();
			EXPECT(svc_set_get(SV_LED_PICTURE) ==
					       (a < 3u ? pic[a] : sv_default[SV_LED_PICTURE]) &&
				       svc_set_get(SV_LED_NOSIGNAL) ==
					       (v < 3u ? nosig[v] : sv_default[SV_LED_NOSIGNAL]) &&
				       svc_set_get(SV_LED_SEARCH) == sv_default[SV_LED_SEARCH] &&
				       svc_set_get(SV_LED_SWAP) == 0u && led_live() &&
				       svc_set_get(SV_BRIGHTNESS) == 40u,
			       "old active %u save %u: new LED values, the rest loads", a, v);
			EXPECT(set_svc.img[SV_VOLUME] == sv_default[SV_VOLUME] &&
				       set_svc.img[SV_AUDIO_MUTE] == sv_default[SV_AUDIO_MUTE] &&
				       svc_set_get(SV_VOLUME) == sv_default[SV_VOLUME] &&
				       set_svc.img[SV_LED_PICTURE] == svc_set_get(SV_LED_PICTURE),
			       "old active %u save %u: the image of the next save", a, v);
		}
	}
	/* the new form: the bytes are Volume (0..2 too, the old range) and Audio mute */
	flash_fresh();
	memset(p, SLOG_ERASED, sizeof(p));
	p[SV_RETIRED_LED_ACTIVE] = 1u;
	p[SV_RETIRED_LED_SAVE] = 1u;
	p[SV_LED_PICTURE] = LED_V(LED_LV_20, LED_COL_BOTH, LED_STY_BREATH);
	p[SV_LED_SEARCH] = LED_V_MAX;
	p[SV_LED_NOSIGNAL] = 0u;
	p[SV_LED_SWAP] = 1u;
	put_record(0u, 1u, 5u, p);
	boot_armed();
	EXPECT(svc_set_get(SV_LED_PICTURE) == LED_V(LED_LV_20, LED_COL_BOTH, LED_STY_BREATH) &&
		       svc_set_get(SV_LED_SEARCH) == LED_V_MAX &&
		       svc_set_get(SV_LED_NOSIGNAL) == 0u && svc_set_get(SV_LED_SWAP) == 1u &&
		       led_live(),
	       "%s", "new form: its LED values");
	EXPECT(svc_set_get(SV_VOLUME) == 1u && svc_set_get(SV_AUDIO_MUTE) == 1u, "%s",
	       "new form: Volume and Audio mute from the record");
	/* the next save writes the new form */
	counts_clear();
	(void)svc_set_put(SV_BRIGHTNESS, 41u, SV_SRC_KEY);
	(void)timer();
	timers();
	EXPECT(fl_progs != 0u && fl_bad == 0u, "%s", "a save after the load");
	boot_armed();
	EXPECT(svc_set_get(SV_LED_PICTURE) == LED_V(LED_LV_20, LED_COL_BOTH, LED_STY_BREATH) &&
		       svc_set_get(SV_BRIGHTNESS) == 41u && set_svc.img[SV_VOLUME] == 1u &&
		       set_svc.img[SV_AUDIO_MUTE] == 1u,
	       "%s", "the saved record holds them");
	/* a record of the firmware between the two uses: 0xFF in both bytes */
	flash_fresh();
	p[SV_VOLUME] = SLOG_ERASED;
	p[SV_AUDIO_MUTE] = SLOG_ERASED;
	put_record(0u, 1u, 5u, p);
	boot_armed();
	EXPECT(svc_set_get(SV_VOLUME) == sv_default[SV_VOLUME] &&
		       svc_set_get(SV_AUDIO_MUTE) == 0u && svc_set_get(SV_LED_SEARCH) == LED_V_MAX,
	       "%s", "0xFF in both: their defaults, the LED values stay");
}

/*
 * spec/settings/values.tsv audio: default Off; the 1 of old records loads as it is (never chosen,
 * works as Off); On is a key change, saved and handed over again at the next load. The three values
 * reach svc_audio_values() at a load and at every change from either side
 */
static void test_audio(void)
{
	uint8_t p[SLOG_PAYLOAD];

	EXPECT(sv_default[SV_AUDIO] == 0u && sv_max[SV_AUDIO] == 2u, "%s", "Audio: default Off");
	flash_fresh();
	memset(p, SLOG_ERASED, sizeof(p));
	p[SV_AUDIO] = 1u;
	put_record(0u, 1u, 5u, p);
	boot_armed();
	EXPECT(svc_set_get(SV_AUDIO) == 1u, "%s", "an old record's 1 stays");
	EXPECT(svc_set_put(SV_AUDIO, 2u, SV_SRC_KEY) == E_OK &&
		       svc_set_put(SV_VOLUME, 35u, SV_SRC_KEY) == E_OK && tmr_due,
	       "%s", "Audio On and a volume by key");
	(void)timer();
	timers();
	EXPECT(svc_set_put(SV_VOLUME, 60u, SV_SRC_DDC) == E_OK &&
		       svc_set_put(SV_AUDIO_MUTE, 1u, SV_SRC_DDC) == E_OK && !tmr_due &&
		       set_svc.img[SV_VOLUME] == 35u,
	       "%s", "a volume and a mute by DDC/CI: live only");
	EXPECT(svc_set_put(SV_VOLUME, 101u, SV_SRC_DDC) == E_ARG &&
		       svc_set_put(SV_AUDIO, 3u, SV_SRC_KEY) == E_ARG &&
		       svc_set_put(SV_AUDIO_MUTE, 2u, SV_SRC_DDC) == E_ARG,
	       "%s", "values out of range refused");
#if SILMA_AUDIO_OUT
	EXPECT(aud_v[0] == 2u && aud_v[1] == 60u && aud_v[2] == 1u, "audio got %u %u %u", aud_v[0],
	       aud_v[1], aud_v[2]);
	aud_calls = 0u;
	(void)svc_set_put(SV_VOLUME, 60u, SV_SRC_DDC);
	(void)svc_set_put(SV_CONTRAST, 61u, SV_SRC_DDC);
	EXPECT(aud_calls == 0u, "%s", "no change of an audio value: no call");
	EXPECT(svc_set_writing() == 0u, "%s", "idle after the save");
	(void)svc_set_put(SV_VOLUME, 36u, SV_SRC_KEY);
	set_svc.want = true;
	plan_next();
	EXPECT(svc_set_writing() == 1u, "%s", "a record is being written");
	timers();
	(void)svc_set_put(SV_VOLUME, 35u, SV_SRC_KEY);
	(void)timer();
	timers();
#endif
	boot_armed();
	EXPECT(svc_set_get(SV_AUDIO) == 2u && svc_set_get(SV_VOLUME) == 35u &&
		       svc_set_get(SV_AUDIO_MUTE) == 0u,
	       "next boot: audio %u, volume %u", svc_set_get(SV_AUDIO), svc_set_get(SV_VOLUME));
#if SILMA_AUDIO_OUT
	EXPECT(aud_v[0] == 2u && aud_v[1] == 35u && aud_v[2] == 0u, "load handed %u %u %u",
	       aud_v[0], aud_v[1], aud_v[2]);
#endif
	(void)svc_set_reset();
	timers();
	EXPECT(svc_set_get(SV_AUDIO) == 0u && svc_set_get(SV_VOLUME) == 50u, "%s",
	       "the reset gives Off");
}

/*
 * VRR, AMD VRR and Turn picture in an image without the audio service (SVC_RX_REPLUG): each change
 * asks the receiver for a hot-plug pulse, by key, by a load and by the reset; the same value again,
 * another value and a load with all as they were do not
 */
static void test_replug(void)
{
	static const uint8_t id[] = { SV_VRR, SV_FREESYNC, SV_PICTURE_TURN };
	const unsigned int one = SVC_RX_REPLUG ? 1u : 0u;
	uint8_t i;

	flash_fresh();
	plug_posts = 0u;
	boot_armed();
	EXPECT(plug_posts == 0u, "%s", "all Off at the start: no pulse");
	for (i = 0u; i < sizeof(id); i++) {
		plug_posts = 0u;
		EXPECT(svc_set_put(id[i], 1u, SV_SRC_KEY) == E_OK && plug_posts == one,
		       "value %u On: %u pulses", id[i], plug_posts);
		(void)svc_set_put(id[i], 1u, SV_SRC_KEY);
		(void)svc_set_put(SV_CONTRAST, (uint8_t)(61u + i), SV_SRC_KEY);
		EXPECT(plug_posts == one, "value %u again: %u pulses", id[i], plug_posts);
		(void)timer();
		timers();
		plug_posts = 0u;
		boot_armed();
		EXPECT(svc_set_get(id[i]) == 1u && plug_posts == one,
		       "value %u loaded On: %u pulses", id[i], plug_posts);
		plug_posts = 0u;
		(void)svc_set_reset();
		timers();
		EXPECT(svc_set_get(id[i]) == 0u && plug_posts == one, "value %u reset: %u pulses",
		       id[i], plug_posts);
	}
}

/* the preset of three state values, from the spec table (spec/led_menu.md "Row Lit") */
/* LED menu row @f through the store's API (svc/svc.h SV_LED_MENU), as svc/svc_menu.c calls it */
static uint8_t led_menu_get(uint8_t f)
{
	return svc_set_get((uint8_t)(SV_LED_MENU + f));
}

static uint8_t led_menu_put(uint8_t f, uint8_t v)
{
	return svc_set_put((uint8_t)(SV_LED_MENU + f), v, SV_SRC_KEY);
}

static uint8_t model_preset(uint8_t pic, uint8_t search, uint8_t nosig)
{
	static const uint8_t col[LED_PRE_CUSTOM][3] = {
		{ LED_COL_GREEN, LED_COL_RED, LED_COL_RED }, /* Factory */
		{ LED_COL_OFF, LED_COL_RED, LED_COL_RED },   /* No signal */
		{ LED_COL_GREEN, LED_COL_OFF, LED_COL_OFF }, /* Picture */
		{ LED_COL_OFF, LED_COL_OFF, LED_COL_OFF },   /* Off */
	};
	const uint8_t v[3] = { pic, search, nosig };
	uint8_t p;
	uint8_t st;
	bool ok;

	for (p = 0u; p < LED_PRE_CUSTOM; p++) {
		ok = true;
		for (st = 0u; st < 3u; st++) {
			if (col[p][st] == LED_COL_OFF)
				ok = ok && v[st] / 4u % 4u == LED_COL_OFF;
			else
				ok = ok && v[st] == col[p][st] * 4u; /* 100 %, Steady */
		}
		if (ok)
			return p;
	}
	return LED_PRE_CUSTOM;
}

/* the three state values are @a, @b, @c and the LED service and the next save have them */
static bool led_states(uint8_t a, uint8_t b, uint8_t c)
{
	return svc_set_get(SV_LED_PICTURE) == a && svc_set_get(SV_LED_SEARCH) == b &&
	       svc_set_get(SV_LED_NOSIGNAL) == c && led_live() &&
	       set_svc.img[SV_LED_PICTURE] == a && set_svc.img[SV_LED_SEARCH] == b &&
	       set_svc.img[SV_LED_NOSIGNAL] == c;
}

/*
 * the LED fields (spec/led_menu.md "Page and rows", store ids SV_LED_MENU + field): every part
 * of every state and every choice, Swap, the derived Preset of every value triple against the spec
 * table, the presets from a custom set, Custom brings that set back (also a loaded one) and is
 * refused with none
 */
static void test_led_menu(void)
{
	static const uint8_t field_state[LED_MF_COUNT] = { 2u, 2u, 2u, 0u, 0u, 0u,
							   9u, 1u, 1u, 1u, 9u };
	static const uint8_t field_part[LED_MF_COUNT] = {
		0u, 1u, 2u, 0u, 1u, 2u, 9u, 0u, 1u, 2u, 9u
	};
	static const uint8_t nchoice[3] = { 4u, 4u, 3u }; /* colour, level, style */
	const uint8_t cst[3] = { LED_V(LED_LV_20, LED_COL_BOTH, LED_STY_BLINK),
				 LED_V(LED_LV_50, LED_COL_OFF, LED_STY_BREATH),
				 LED_V(LED_LV_25, LED_COL_RED, LED_STY_STEADY) };
	uint8_t p[SLOG_PAYLOAD];
	uint8_t f;
	uint8_t c;
	uint8_t v;
	uint8_t before;
	unsigned int a, b, d, bad = 0u;

	flash_fresh();
	boot_armed();
	EXPECT(led_menu_get(LED_MF_PIC_COLOUR) == LED_COL_GREEN &&
		       led_menu_get(LED_MF_SEARCH_COLOUR) == LED_COL_RED &&
		       led_menu_get(LED_MF_NOSIG_COLOUR) == LED_COL_RED &&
		       led_menu_get(LED_MF_PIC_LEVEL) == LED_LV_100 &&
		       led_menu_get(LED_MF_NOSIG_STYLE) == LED_STY_STEADY &&
		       led_menu_get(LED_MF_SWAP) == 0u &&
		       led_menu_get(LED_MF_PRESET) == LED_PRE_FACTORY,
	       "%s", "defaults: the factory look, Preset Factory");
	EXPECT(svc_set_put(SV_LED_PICTURE, 0u, SV_SRC_KEY) == E_OK, "%s", "loaded");
	EXPECT(led_menu_put(LED_MF_PRESET, LED_PRE_CUSTOM) == E_ARG &&
		       led_states(LED_V_FACTORY_PICTURE, LED_V_FACTORY_SEARCH,
				  LED_V_FACTORY_NOSIGNAL),
	       "%s", "Custom with no custom set yet: refused, nothing changes");
	/* every part of every state, every choice; the other parts and states stay */
	for (f = 0u; f < LED_MF_COUNT; f++) {
		if (f == LED_MF_PRESET || f == LED_MF_SWAP)
			continue;
		for (c = 0u; c <= nchoice[field_part[f]]; c++) {
			before = svc_set_get(SV_LED_PICTURE + field_state[f]);
			if (c == nchoice[field_part[f]]) {
				EXPECT(led_menu_put(f, c) == E_ARG &&
					       svc_set_get(SV_LED_PICTURE + field_state[f]) ==
						       before,
				       "field %u choice %u out of range refused", f, c);
				continue;
			}
			EXPECT(led_menu_put(f, c) == E_OK && led_menu_get(f) == c && led_live(),
			       "field %u choice %u", f, c);
			v = svc_set_get(SV_LED_PICTURE + field_state[f]);
			EXPECT((field_part[f] == 0u || LED_V_COLOUR(v) == LED_V_COLOUR(before)) &&
				       (field_part[f] == 1u ||
					LED_V_LEVEL(v) == LED_V_LEVEL(before)) &&
				       (field_part[f] == 2u ||
					LED_V_STYLE(v) == LED_V_STYLE(before)),
			       "field %u choice %u: the other parts stay", f, c);
		}
	}
	EXPECT(led_menu_put(LED_MF_SWAP, 1u) == E_OK && led_menu_get(LED_MF_SWAP) == 1u &&
		       led_live() && led_menu_put(LED_MF_SWAP, 2u) == E_ARG &&
		       led_menu_put(LED_MF_COUNT, 0u) == E_ARG && led_menu_get(LED_MF_COUNT) == 0u,
	       "%s", "Swap, unknown field");
	/* the derived Preset of every value triple */
	for (a = 0u; a <= LED_V_MAX; a++)
		for (b = 0u; b <= LED_V_MAX; b++)
			for (d = 0u; d <= LED_V_MAX; d++) {
				set_svc.live[SV_LED_PICTURE] = (uint8_t)a;
				set_svc.live[SV_LED_SEARCH] = (uint8_t)b;
				set_svc.live[SV_LED_NOSIGNAL] = (uint8_t)d;
				if (led_menu_get(LED_MF_PRESET) !=
				    model_preset((uint8_t)a, (uint8_t)b, (uint8_t)d))
					bad++;
			}
	EXPECT(bad == 0u, "Preset of every triple against the spec table: %u wrong", bad);
	/* the presets from a custom set, then Custom brings it back */
	flash_fresh();
	boot_armed();
	for (f = 0u; f < 3u; f++)
		(void)svc_set_put(SV_LED_PICTURE + f, cst[f], SV_SRC_KEY);
	EXPECT(led_menu_get(LED_MF_PRESET) == LED_PRE_CUSTOM, "%s", "a custom set");
	EXPECT(led_menu_put(LED_MF_PRESET, LED_PRE_FACTORY) == E_OK &&
		       led_states(LED_V_FACTORY_PICTURE, LED_V_FACTORY_SEARCH,
				  LED_V_FACTORY_NOSIGNAL) &&
		       led_menu_get(LED_MF_PRESET) == LED_PRE_FACTORY,
	       "%s", "Factory");
	EXPECT(led_menu_put(LED_MF_PRESET, LED_PRE_OFF) == E_OK &&
		       led_states(LED_V(LED_LV_100, LED_COL_OFF, LED_STY_STEADY),
				  LED_V(LED_LV_100, LED_COL_OFF, LED_STY_STEADY),
				  LED_V(LED_LV_100, LED_COL_OFF, LED_STY_STEADY)) &&
		       led_menu_get(LED_MF_PRESET) == LED_PRE_OFF,
	       "%s", "Off (each state keeps its style and level)");
	EXPECT(led_menu_put(LED_MF_PRESET, LED_PRE_CUSTOM) == E_OK &&
		       led_states(cst[0], cst[1], cst[2]),
	       "%s", "Custom: the custom set back, not a set in between");
	EXPECT(led_menu_put(LED_MF_PRESET, LED_PRE_PICTURE) == E_OK &&
		       led_states(LED_V_FACTORY_PICTURE, cst[1],
				  LED_V(LED_LV_25, LED_COL_OFF, LED_STY_STEADY)) &&
		       led_menu_get(LED_MF_PRESET) == LED_PRE_PICTURE,
	       "%s", "Picture: the Off states keep style and level");
	EXPECT(led_menu_put(LED_MF_PRESET, LED_PRE_NOSIGNAL) == E_OK &&
		       led_states(LED_V(LED_LV_100, LED_COL_OFF, LED_STY_STEADY),
				  LED_V_FACTORY_SEARCH, LED_V_FACTORY_NOSIGNAL) &&
		       led_menu_get(LED_MF_PRESET) == LED_PRE_NOSIGNAL,
	       "%s", "No signal");
	EXPECT(led_menu_put(LED_MF_PRESET, LED_PRE_COUNT) == E_ARG, "%s", "unknown preset");
	/* a loaded custom set is the custom set of this power-on */
	flash_fresh();
	memset(p, SLOG_ERASED, sizeof(p));
	p[SV_LED_PICTURE] = cst[0];
	p[SV_LED_SEARCH] = cst[1];
	p[SV_LED_NOSIGNAL] = cst[2];
	put_record(0u, 1u, 5u, p);
	boot_armed();
	EXPECT(led_menu_put(LED_MF_PRESET, LED_PRE_FACTORY) == E_OK &&
		       led_menu_put(LED_MF_PRESET, LED_PRE_CUSTOM) == E_OK &&
		       led_states(cst[0], cst[1], cst[2]),
	       "%s", "Custom brings the loaded set back");
}

/*
 * SL.EXT (HDMI CEC is the first value of the extension): a version 1 record gives the default, also
 * with an extension of its number in front of it; the value is saved and handed over; an extension
 * that is missing or not the record's gives the default, the record's own values stay
 */
static void test_ext(void)
{
	uint8_t p[SLOG_PAYLOAD];
	uint8_t k;

	EXPECT(sv_default[SV_CEC] == 1u && SV_CEC == SLOG_PAYLOAD, "%s", "CEC: value 24, On");
	flash_fresh();
	payload_defaults(p);
	p[SV_BRIGHTNESS] = 35u;
	put_part(0u, 1u, SLOG_KIND_EXT_V, 5u, 0u);
	put_record(0u, 2u, 5u, p);
	boot_armed();
	EXPECT(svc_set_get(SV_CEC) == 1u && svc_set_get(SV_BRIGHTNESS) == 35u && fl_progs == 0u,
	       "%s", "version 1: the default, the slot before it is not looked at");
	EXPECT(svc_set_put(SV_CEC, 2u, SV_SRC_KEY) == E_ARG && !tmr_due, "%s", "2 refused");
	counts_clear();
	EXPECT(svc_set_put(SV_CEC, 0u, SV_SRC_KEY) == E_OK && CEC_GOT(0u), "%s",
	       "Off by key: handed over");
	(void)timer();
	EXPECT(saved_at(0u, 3u) && fl[0][3u * SLOG_SLOT_BYTES + SLOG_R_PAYLOAD] == 0u &&
		       fl[0][3u * SLOG_SLOT_BYTES + SLOG_R_PAYLOAD + SV_COUNT - SLOG_PAYLOAD] ==
			       SLOG_ERASED &&
		       fl[0][4u * SLOG_SLOT_BYTES + SLOG_R_VERSION] == SLOG_VERSION_V,
	       "%s", "saved: the extension, then a version 2 record");
	CEC_FORGET();
	boot_armed();
	EXPECT(svc_set_get(SV_CEC) == 0u && CEC_GOT(0u) && svc_set_get(SV_BRIGHTNESS) == 35u, "%s",
	       "loaded and handed over");
	EXPECT(svc_set_reset() == E_OK && svc_set_get(SV_CEC) == 1u && CEC_GOT(1u), "%s",
	       "the reset gives On");
	for (k = 0u; k < 5u; k++) {
		flash_fresh();
		put_part(0u, 2u, SLOG_KIND_V, 9u, 0u);
		if (k == 0u)
			put_part(0u, 1u, SLOG_KIND_EXT_V, 9u, 0u); /* its own */
		else if (k == 1u)
			put_part(0u, 1u, SLOG_KIND_EXT_V, 8u, 0u); /* of another save */
		else if (k == 2u)
			put_part(0u, 1u, SLOG_KIND_V, 8u, 0u);
		else if (k == 3u)
			put_part(0u, 1u, SLOG_KIND_V, 10u, 0u); /* the newest, behind the header */
		boot_armed();
		EXPECT(svc_set_get(SV_CEC) == (k == 0u ? 0u : 1u) && set_svc.loaded && fl_bad == 0u,
		       "slot before the record, case %u: CEC %u", k, svc_set_get(SV_CEC));
	}
#if SVC_CEC_IMAGE
	/* an erase waits while a CEC frame runs */
	flash_factory();
	cec_calm = false;
	boot_armed();
	EXPECT(fl_erases == 0u && fl_opens == 0u && tmr_due && tmr_ms == SET_RETRY_MS, "%s",
	       "a frame on the line: no erase, asked again");
	cec_calm = true;
	timers();
	EXPECT(fl_erases == 2u && kind(1u, 0u) == SLOG_SLOT_HEADER, "%s", "the line quiet: erased");
#endif
}

/* SL.ORDER / SL.APPEND: a power cut after each program call of a save; the commit decides, and
 * the next save goes past the torn slot
 */
static void test_power_cut(void)
{
	uint8_t p[SLOG_PAYLOAD];
	unsigned int k;
	unsigned int i;
	uint8_t free_at;
	bool past;

	for (k = 1u; k <= PIECES; k++) {
		flash_fresh();
		payload_defaults(p);
		p[SV_BRIGHTNESS] = 30u;
		put_record(0u, 1u, 1u, p);
		boot_armed();
		(void)svc_set_put(SV_BRIGHTNESS, 60u, SV_SRC_KEY);
		(void)svc_set_put(SV_CEC, 0u, SV_SRC_KEY);
		fl_cut_after = k;
		(void)timer();
		EXPECT(fl_cut && fl_progs == k, "cut %u: %s", k,
		       "the power went after that program");
		boot_armed();
		EXPECT(svc_set_get(SV_BRIGHTNESS) == (k == PIECES ? 60u : 30u) &&
			       svc_set_get(SV_CEC) == (k == PIECES ? 0u : 1u),
		       "cut %u: %s", k, "only a committed record counts, its extension with it");
		EXPECT(kind(0u, 2u) == (k >= SLOG_PIECES ? SLOG_SLOT_EXT : SLOG_SLOT_USED) &&
			       kind(0u, 3u) == (k == PIECES     ? SLOG_SLOT_RECORD :
						k > SLOG_PIECES ? SLOG_SLOT_USED :
								  SLOG_SLOT_FREE),
		       "cut %u: %s", k, "slots 2 and 3: complete, or torn = used");
		(void)svc_set_put(SV_BRIGHTNESS, 70u, SV_SRC_KEY);
		(void)timer();
		past = true;
		free_at = k > SLOG_PIECES ? 4u : 3u;
		for (i = 0u; i < fl_progs && i < FL_LOG_MAX; i++)
			if (fl_log_at[i] <
			    FLASH_SETTINGS_A_START + (uint32_t)free_at * SLOG_SLOT_BYTES)
				past = false;
		EXPECT(past && saved_at(0u, free_at), "cut %u: %s", k,
		       "SL.APPEND: the next save past the used slots, none programmed again");
		boot_armed();
		EXPECT(svc_set_get(SV_BRIGHTNESS) == 70u && fl_bad == 0u, "cut %u: %s", k,
		       "the newer record loads");
	}
}

/* BLD.FLASH: a piece waits for a quiet window of SET_PIECE_QUIET_US; SL.ERASE / SL.SPARE: with both
 * sectors full the save waits for a dark window, then erases the sector without the newest record
 */
static void test_dark_and_quiet(void)
{
	uint8_t p[SLOG_PAYLOAD];
	uint8_t slot;
	unsigned int n;

	flash_fresh();
	boot_armed();
	quiet = BL_PWM_US(SET_PIECE_QUIET_US) - 1u;
	(void)svc_set_put(SV_BRIGHTNESS, 55u, SV_SRC_KEY);
	tmr_due = false;
	now = (uint16_t)(now + SET_DEBOUNCE_MS);
	svc_set_run(EV_TIMER);
	n = steps(200u);
	EXPECT(n == 200u && fl_progs == 0u && step_due, "%s",
	       "short quiet window: the piece waits, nothing programmed");
	quiet = BL_PWM_US(SET_PIECE_QUIET_US);
	(void)steps(STEPS_MAX);
	EXPECT(fl_progs == PIECES && saved_at(0u, 1u), "%s",
	       "the window is long enough: the record is written");

	/* A: seq 1-127, B: seq 128-254 (the newest); both full */
	flash_fill(SLOG_ERASED);
	put_header(0u, 3u);
	put_header(1u, 3u);
	payload_defaults(p);
	for (slot = 1u; slot < SLOG_SLOTS; slot++) {
		put_record(0u, slot, slot, p);
		if (slot == SLOG_SLOTS - 1u)
			p[SV_BRIGHTNESS] = 77u;
		put_record(1u, slot, (uint16_t)(slot + SLOG_SLOTS - 1u), p);
	}
	quiet = BL_PWM_US(SET_PIECE_QUIET_US) * 2u; /* the PWM runs: no dark window */
	boot_armed();
	EXPECT(svc_set_get(SV_BRIGHTNESS) == 77u && fl_erases == 0u, "%s",
	       "both full: the newest (B) loads, no erase while the PWM runs");
	(void)svc_set_put(SV_BRIGHTNESS, 78u, SV_SRC_KEY);
	(void)timer();
	EXPECT(set_svc.waits == 1u && fl_erases == 0u && fl_progs == 0u && tmr_due &&
		       tmr_ms == SET_RETRY_MS && svc_set_get(SV_BRIGHTNESS) == 78u,
	       "%s", "SL.SPARE: the save waits (counted), live value kept, retry in 1 s");
	(void)timer();
	EXPECT(set_svc.waits == 2u && fl_erases == 0u, "%s", "still no dark window: waits again");
	quiet = BL_PWM_QUIET_ALL;
	(void)timer();
	EXPECT(fl_erases == 2u && fl_erased[0] == 0u && kind(0u, 0u) == SLOG_SLOT_HEADER &&
		       saved_at(0u, 1u),
	       "%s",
	       "SL.ERASE: dark: A (not the newest's B) erased first, header, the record in A");
	EXPECT(fl_erased[1] == 1u && kind(1u, 0u) == SLOG_SLOT_HEADER &&
		       kind(1u, 1u) == SLOG_SLOT_FREE,
	       "%s",
	       "SL.SPARE: B (no longer the newest's) erased after it, in the same dark window");
	boot_armed();
	EXPECT(svc_set_get(SV_BRIGHTNESS) == 78u && fl_bad == 0u, "%s", "the new record loads");
}

/* the debounce timer's event after its time, without the steps it posts */
static void debounce_over(void)
{
	tmr_due = false;
	now = (uint16_t)(now + SET_DEBOUNCE_MS);
	svc_set_run(EV_TIMER);
}

/* the steps of a save up to the first byte of its record */
static void into_record(void)
{
	while (step_due && !(set_svc.part == SET_W_RECORD && set_svc.phase == SET_PH_PIECE_WAIT))
		(void)steps(1u);
}

/* a failed step: window closed, error kept, the log read again after SET_RETRY_MS; after
 * SET_FAILS_MAX in a row no more writes until the next change; a stuck flash fails E_BUSY
 */
static void test_fail_retry(void)
{
	unsigned int was;

	flash_fresh();
	boot_armed();
	(void)svc_set_put(SV_BRIGHTNESS, 61u, SV_SRC_KEY);
	fl_verify_fail = 1u;
	(void)timer();
	EXPECT(set_svc.err == E_FLASH && set_svc.rescan && !fl_open && tmr_due &&
		       tmr_ms == SET_RETRY_MS && set_svc.fails == 1u,
	       "%s", "verify fail: E_FLASH, window closed, rescan after the retry time");
	(void)timer();
	EXPECT(set_svc.err == E_OK && set_svc.fails == 0u && saved_at(0u, 2u) &&
		       kind(0u, 1u) == SLOG_SLOT_USED,
	       "%s", "retry: the record in the next slot (the failed one is used)");

	(void)svc_set_put(SV_BRIGHTNESS, 62u, SV_SRC_KEY);
	fl_verify_fail = SET_FAILS_MAX;
	(void)timer();
	(void)timer();
	(void)timer();
	EXPECT(set_svc.fails == SET_FAILS_MAX && !set_svc.want, "%s",
	       "SET_FAILS_MAX failed steps: saves stop");
	was = fl_progs;
	timers();
	EXPECT(fl_progs == was && set_svc.phase == SET_PH_IDLE, "%s",
	       "no more writes after the last retry");
	(void)svc_set_put(SV_BRIGHTNESS, 63u, SV_SRC_KEY);
	EXPECT(set_svc.fails == 0u && tmr_due && tmr_ms == SET_DEBOUNCE_MS, "%s",
	       "a new change: counted again from 0");
	timers();
	boot_armed();
	EXPECT(svc_set_get(SV_BRIGHTNESS) == 63u && fl_bad == 0u, "%s", "the new change is saved");

	/* the drive runs a step per ms: busy for SET_BUSY_MAX_MS polls ends at the limit itself */
	(void)svc_set_put(SV_BRIGHTNESS, 64u, SV_SRC_KEY);
	fl_polls = SET_BUSY_MAX_MS;
	(void)timer();
	fl_polls = FL_BUSY_POLLS;
	EXPECT(set_svc.err == E_OK && set_svc.fails == 0u && fl_progs == PIECES &&
		       set_svc.saves == 1u,
	       "%s", "busy for SET_BUSY_MAX_MS: still a good save");
	counts_clear();
	(void)svc_set_put(SV_BRIGHTNESS, 65u, SV_SRC_KEY);
	fl_polls = SET_BUSY_MAX_MS + 1u;
	(void)timer();
	fl_polls = FL_BUSY_POLLS;
	EXPECT(set_svc.err == E_BUSY && !fl_open && set_svc.phase == SET_PH_IDLE &&
		       (uint16_t)(now - fl_log_t[0]) == SET_BUSY_MAX_MS + 1u,
	       "%s", "stuck flash: E_BUSY at the first poll past SET_BUSY_MAX_MS");
	timers();
	boot_armed();
	EXPECT(svc_set_get(SV_BRIGHTNESS) == 65u && fl_bad == 0u, "%s",
	       "after the stuck flash ends: saved");
}

/*
 * SL.DEBOUNCE during a save: a change while the record is written is saved by its own debounce,
 * not by the write running; a debounce that ends during the write is picked up right after it.
 * SL.EXT: a change of a value of the record while the extension is written goes with this save; one
 * of the extension leaves it without a record
 */
static void test_change_mid_save(void)
{
	flash_fresh();
	boot_armed();
	(void)svc_set_put(SV_BRIGHTNESS, 50u, SV_SRC_KEY);
	tmr_due = false;
	now = (uint16_t)(now + SET_DEBOUNCE_MS);
	svc_set_run(EV_TIMER);
	into_record();
	EXPECT(set_svc.phase != SET_PH_IDLE && set_svc.part == SET_W_RECORD, "%s",
	       "a save of 50 runs");
	(void)svc_set_put(SV_BRIGHTNESS, 51u, SV_SRC_KEY);
	EXPECT(tmr_due && tmr_ms == SET_DEBOUNCE_MS && !set_svc.want, "%s",
	       "a change mid-save: its own debounce");
	(void)steps(STEPS_MAX);
	EXPECT(fl_progs == PIECES && saved_at(0u, 1u) && kind(0u, 3u) == SLOG_SLOT_FREE &&
		       !set_svc.want && set_svc.gen != set_svc.gen_flash,
	       "%s", "the running save ends with 50; 51 waits for its debounce");
	(void)timer();
	EXPECT(saved_at(0u, 3u) && set_svc.gen == set_svc.gen_flash, "%s",
	       "51 saved after its debounce");

	(void)svc_set_put(SV_BRIGHTNESS, 60u, SV_SRC_KEY);
	tmr_due = false;
	now = (uint16_t)(now + SET_DEBOUNCE_MS);
	svc_set_run(EV_TIMER);
	into_record();
	(void)svc_set_put(SV_BRIGHTNESS, 61u, SV_SRC_KEY);
	/*
	 * the debounce of 61 ends while 60 is written (the event only: a clock jump of 2 s here
	 * would be a program longer than SET_BUSY_MAX_MS, an E_BUSY of its own)
	 */
	tmr_due = false;
	svc_set_run(EV_TIMER);
	EXPECT(set_svc.want && set_svc.phase != SET_PH_IDLE, "%s",
	       "a timer mid-save: the save is due, the write goes on");
	(void)steps(STEPS_MAX);
	EXPECT(saved_at(0u, 5u) && saved_at(0u, 7u) && !set_svc.want &&
		       set_svc.gen == set_svc.gen_flash && !tmr_due,
	       "%s", "61 written right after 60, nothing left due");
	boot_armed();
	EXPECT(svc_set_get(SV_BRIGHTNESS) == 61u && fl_bad == 0u, "%s", "the newest (61) loads");

	/* a value of the record changes while the extension is written */
	(void)svc_set_put(SV_BRIGHTNESS, 62u, SV_SRC_KEY);
	debounce_over();
	(void)steps(2u);
	EXPECT(set_svc.part == SET_W_EXT, "%s", "the extension of 62 is written");
	(void)svc_set_put(SV_BRIGHTNESS, 63u, SV_SRC_KEY);
	(void)steps(STEPS_MAX);
	EXPECT(saved_at(0u, 9u) && fl[0][10u * SLOG_SLOT_BYTES + SLOG_R_PAYLOAD] == 63u &&
		       set_svc.gen == set_svc.gen_flash,
	       "%s", "63 goes with it");
	(void)timer();
	EXPECT(kind(0u, 11u) == SLOG_SLOT_FREE && !set_svc.want && !tmr_due, "%s",
	       "its debounce finds nothing to save");

	/* a value of the extension changes while the extension is written */
	(void)svc_set_put(SV_BRIGHTNESS, 64u, SV_SRC_KEY);
	debounce_over();
	(void)steps(2u);
	(void)svc_set_put(SV_CEC, 0u, SV_SRC_KEY);
	(void)steps(STEPS_MAX);
	EXPECT(kind(0u, 11u) == SLOG_SLOT_EXT && kind(0u, 12u) == SLOG_SLOT_FREE && tmr_due &&
		       !fl_open && set_svc.phase == SET_PH_IDLE && set_svc.gen != set_svc.gen_flash,
	       "%s", "no record behind the old extension, the change waits for its debounce");
	(void)timer();
	EXPECT(saved_at(0u, 12u) && set_svc.gen == set_svc.gen_flash, "%s", "then one save");
	boot_armed();
	EXPECT(svc_set_get(SV_BRIGHTNESS) == 64u && svc_set_get(SV_CEC) == 0u && fl_bad == 0u, "%s",
	       "both changes load");
}

/* FL.VERIFY of an erase: a sector that is not all 0xFF gets no header; the next try erases again */
static void test_erase_check(void)
{
	flash_fill(SLOG_ERASED);
	fl_erase_bad = 1u;
	boot_armed();
	EXPECT(kind(0u, 0u) == SLOG_SLOT_HEADER && kind(1u, 0u) == SLOG_SLOT_HEADER &&
		       fl_erases == 3u && fl_erased[0] == 0u && fl_erased[1] == 0u &&
		       fl_erased[2] == 1u && fl_bad == 0u,
	       "%s", "bad erase of A: no header, A erased again, then B");
}

/*
 * SL.RESET: refused before the load; the defaults go live and to every side and are saved at once
 * (no debounce) as an ordinary record; nothing written when the image already is the defaults; a
 * reset during a running save is written right after it
 */
static void test_reset(void)
{
	uint8_t p[SLOG_PAYLOAD];

	flash_fresh();
	boot_only();
	wink_posts = 0u;
	card_posts = 0u;
	EXPECT(!set_svc.loaded && svc_set_reset() == E_BUSY && fl_progs == 0u && wink_posts == 0u &&
		       card_posts == 0u,
	       "%s", "before the load: E_BUSY, nothing written, no blink, no card");
	(void)steps(STEPS_MAX);
	boot_armed();
	(void)svc_set_put(SV_BRIGHTNESS, 40u, SV_SRC_KEY);
	(void)svc_set_put(SV_ASPECT, 5u, SV_SRC_KEY);
	(void)svc_set_put(SV_LED_SWAP, 1u, SV_SRC_KEY);
	(void)svc_set_put(SV_ROCKER, 1u - sv_default[SV_ROCKER], SV_SRC_KEY);
	(void)timer();
	EXPECT(saved_at(0u, 1u) && !live_defaults(), "%s", "changes saved");
	counts_clear();
	aspect_set = 0xFFu;
	cts_set = 0xFFu;
	shp_set = 0xFFu;
	tmr_due = false;
	EXPECT(svc_set_reset() == E_OK, "%s", "reset taken");
	EXPECT(cts_set == 50u && shp_set == 0u, "the reset hands both defaults over, got %u %u",
	       cts_set, shp_set);
	EXPECT(live_defaults() && bl_pct == sv_default[SV_BRIGHTNESS] &&
		       aspect_set == sv_default[SV_ASPECT] && led_live() && osd_posts == 1u &&
		       wink_posts == 1u && card_posts == 1u,
	       "%s", "the defaults live and at every side, one blink, one card");
	(void)steps(STEPS_MAX);
	EXPECT(fl_progs == PIECES && saved_at(0u, 3u) && fl_erases == 0u && fl_bad == 0u &&
		       set_svc.gen == set_svc.gen_flash && !set_svc.want && !tmr_due,
	       "%s", "saved at once, no debounce, one ordinary record");
	payload_defaults(p);
	EXPECT(memcmp(&fl[0][4u * SLOG_SLOT_BYTES + SLOG_R_PAYLOAD], p, SLOG_PAYLOAD) == 0, "%s",
	       "the record holds the defaults");
	counts_clear();
	EXPECT(svc_set_put(SV_CONTRAST, 70u, SV_SRC_DDC) == E_OK && cts_set == 70u, "%s",
	       "DDC contrast, not saved");
	EXPECT(svc_set_put(SV_BRIGHTNESS, 21u, SV_SRC_DDC) == E_OK && bl_pct == 21u, "%s",
	       "DDC brightness, not saved");
	counts_clear();
	EXPECT(svc_set_reset() == E_OK && fl_progs == 0u && !set_svc.want && osd_posts == 1u &&
		       wink_posts == 1u && card_posts == 1u && kind(0u, 5u) == SLOG_SLOT_FREE,
	       "%s", "the image already is the defaults: no record, still the blink and the card");
	EXPECT(cts_set == 50u && bl_pct == sv_default[SV_BRIGHTNESS] && live_defaults(), "%s",
	       "the DDC changes go back too");
	boot_armed();
	EXPECT(live_defaults() && fl_bad == 0u, "%s", "the next boot loads the defaults");

	/* a reset while a save of a key change is written */
	(void)svc_set_put(SV_BRIGHTNESS, 30u, SV_SRC_KEY);
	tmr_due = false;
	now = (uint16_t)(now + SET_DEBOUNCE_MS);
	svc_set_run(EV_TIMER);
	into_record();
	EXPECT(set_svc.phase != SET_PH_IDLE, "%s", "a save of 30 runs");
	EXPECT(svc_set_reset() == E_OK && live_defaults(), "%s", "reset mid-save");
	(void)steps(STEPS_MAX);
	EXPECT(saved_at(0u, 5u) && saved_at(0u, 7u) && set_svc.gen == set_svc.gen_flash &&
		       !set_svc.want,
	       "%s", "30 written, then the defaults at once");
	boot_armed();
	EXPECT(live_defaults() && fl_bad == 0u, "%s", "the defaults (newest) load");
}

#if SILMA_DEBUG
/* SL.ARM: the boot touches nothing; DB65 steps one per tick, DB66 lets the log write */
static void test_arm(void)
{
	uint8_t i;
	uint8_t before[SLOG_SECTORS][SLOG_SECTOR_BYTES];

	flash_factory();
	memcpy(before, fl, sizeof(before));
	set_cut[CUT_ARM_READ] = CUT_ARM_KEY; /* RAM left from before a watchdog reset */
	set_cut[CUT_ARM_WRITE] = CUT_ARM_KEY;
	boot();
	for (i = 0u; i < CUT_SIZE; i++)
		EXPECT(set_cut[i] == 0u, "byte %u: %s", i, "EV_START clears the hook block");
	for (i = 0u; i < 10u; i++)
		EXPECT(svc_set_cut_poll() == 0u, "tick %u: %s", i, "not armed");
	set_cut[CUT_ARM_READ] = 0x55u;
	EXPECT(svc_set_cut_poll() == 0u && set_cut[CUT_ARM_READ] == 0x55u, "%s",
	       "a stray value does nothing");
	set_cut[CUT_ARM_READ] = (uint8_t)(CUT_ARM_STEP_KEY | (SET_ARM_STEPS + 1u));
	EXPECT(svc_set_cut_poll() == 0u, "%s", "a step past the last does nothing");
	EXPECT(fl_reads == 0u && fl_status == 0u && fl_opens == 0u && !step_due, "%s",
	       "no flash access before the read arm");
	set_cut[CUT_ARM_READ] = CUT_ARM_STEP_KEY | SET_ARM_STATUS;
	EXPECT(svc_set_cut_poll() == SET_ARM_STATUS && set_cut[CUT_ARM_READ] == SET_ARM_STATUS &&
		       set_cut[CUT_SR1] == FLASH_LOCK_SR1 && set_cut[CUT_SR2] == FLASH_LOCK_SR2 &&
		       fl_status == 2u && fl_reads == 0u && !step_due,
	       "%s", "A1: the status read only (FL.BP.READ), DB65 reads 1");
	EXPECT(svc_set_cut_poll() == SET_ARM_STATUS && fl_status == 2u, "%s",
	       "at its goal: no further step, no second status read");
	set_cut[CUT_ARM_READ] = CUT_ARM_STEP_KEY | SET_ARM_STEPS;
	EXPECT(svc_set_cut_poll() == SET_ARM_LOAD && step_due && fl_status == 2u, "%s",
	       "A3: the next tick takes step 2, the load");
	(void)steps(STEPS_MAX);
	EXPECT(set_svc.loaded && live_defaults() && fl_erases == 0u && fl_opens == 0u && tmr_due &&
		       set_cut[CUT_BLOCK + SV_BRIGHTNESS] == sv_default[SV_BRIGHTNESS],
	       "%s", "loaded (defaults exported), SL.FIRST erase held");
	for (i = SET_ARM_LOAD + 1u; i <= SET_ARM_STEPS; i++)
		EXPECT(svc_set_cut_poll() == i && set_cut[CUT_ARM_READ] == i, "step %u: %s", i,
		       "one step per tick, DB65 reads the count");
	set_cut[CUT_ARM_READ] = CUT_ARM_STEP_KEY | SET_ARM_STATUS;
	EXPECT(svc_set_cut_poll() == SET_ARM_STEPS && set_cut[CUT_ARM_READ] == SET_ARM_STEPS &&
		       fl_status == 2u,
	       "%s", "a lower key later: dropped");
	(void)svc_set_put(SV_BRIGHTNESS, 45u, SV_SRC_KEY);
	(void)timer();
	(void)timer();
	EXPECT(fl_erases == 0u && fl_progs == 0u && fl_opens == 0u &&
		       memcmp(before, fl, sizeof(before)) == 0,
	       "%s", "no write arm: the factory data stays byte-identical");
	arm_write();
	EXPECT(set_cut[CUT_ARM_WRITE] == CUT_ARM_TAKEN, "%s", "DB66 taken, reads 01");
	timers();
	EXPECT(fl_erases == 2u && saved_at(0u, 1u) && fl_bad == 0u, "%s",
	       "write arm: SL.FIRST erases, then the save");
	boot();
	EXPECT(!set_svc.loaded && set_cut[CUT_ARM_READ] == 0u && set_cut[CUT_ARM_WRITE] == 0u &&
		       svc_set_put(SV_BRIGHTNESS, 46u, SV_SRC_KEY) == E_BUSY && fl_reads == 0u,
	       "%s", "next boot: unarmed again");
	arm_read();
	EXPECT(svc_set_get(SV_BRIGHTNESS) == 45u, "%s", "read arm: the saved value loads");
}

/* the B3.2 hook (DB60): a known image saved at once, the busy byte over the record write, the
 * poked pause before each piece
 */
static void test_hook(void)
{
	uint8_t p[SLOG_PAYLOAD];
	uint8_t i;
	unsigned int n;
	bool busy_ok = true;
	bool gap_ok = true;

	flash_fresh();
	boot();
	set_cut[CUT_TRIGGER] = 3u;
	EXPECT(svc_set_cut_poll() == 0u && set_cut[CUT_TRIGGER] == 3u, "%s",
	       "trigger kept before the read arm");
	set_cut[CUT_TRIGGER] = 0u; /* else the read arm's next tick takes it */
	arm_read();
	arm_write();
	set_cut[CUT_GAP] = 1u; /* 50 ms */
	set_cut[CUT_TRIGGER] = (uint8_t)(sv_max[SV_OSD_POSITION] + 1u);
	(void)svc_set_cut_poll();
	EXPECT(set_cut[CUT_TRIGGER] == 0u && !step_due, "%s",
	       "a trigger above the maximum: cleared");
	set_cut[CUT_TRIGGER] = 3u;
	counts_clear();
	(void)svc_set_cut_poll();
	payload_defaults(p);
	p[SV_OSD_POSITION] = 3u;
	EXPECT(set_cut[CUT_TRIGGER] == 0u && svc_set_get(SV_OSD_POSITION) == 3u &&
		       memcmp((const uint8_t *)&set_cut[CUT_BLOCK], p, SLOG_PAYLOAD) == 0 &&
		       osd_posts == 1u && bl_calls == 1u,
	       "%s", "taken: the image exported, the sides told, no debounce");
	for (n = 0u; n < STEPS_MAX && step_due; n++) {
		(void)steps(1u);
		if (fl_progs < PIECES && set_cut[CUT_BUSY] != 1u)
			busy_ok = false;
	}
	EXPECT(busy_ok && set_cut[CUT_BUSY] == 0u && fl_progs == PIECES && saved_at(0u, 1u), "%s",
	       "busy 1 over the record write, 0 after the commit");
	for (i = 1u; i < PIECES; i++)
		if ((uint16_t)(fl_log_t[i] - fl_log_t[i - 1u]) < CUT_GAP_STEP_MS ||
		    (uint16_t)(fl_log_t[i] - fl_log_t[i - 1u]) >= CUT_GAP_MS)
			gap_ok = false;
	EXPECT(gap_ok, "%s", "the poked pause (50 ms) before each piece, not the 300 ms default");
	boot();
	arm_read();
	EXPECT(svc_set_get(SV_OSD_POSITION) == 3u && svc_set_get(SV_CEC) == 1u &&
		       memcmp((const uint8_t *)&set_cut[CUT_BLOCK], p, SLOG_PAYLOAD) == 0,
	       "%s", "next boot + read arm: the hook image loads and is exported");
	arm_write();
	set_cut[CUT_GAP] = 1u;
	set_cut[CUT_TRIGGER] = 4u;
	(void)svc_set_cut_poll();
	(void)steps(STEPS_MAX);
	boot();
	arm_read();
	EXPECT(svc_set_get(SV_OSD_POSITION) == 4u && svc_set_get(SV_CEC) == 0u, "%s",
	       "an even trigger: HDMI CEC Off in its extension");
}
#endif

#if SILMA_VGA_IN
/* the mode @n of this test: a line rate and the clocks of its line */
static void vga_put(unsigned int n)
{
	struct vga_meas m = { .hf = (uint16_t)(400u + 10u * n), .lines = 806u, .polarity = 1u };
	struct vga_tune t = { .h_total = (uint16_t)(1300u + n),
			      .h_start = 296u,
			      .v_start = 35u,
			      .phase = (uint8_t)n };

	vga_store_put(&m, &t);
	vga_store.level[0] = (uint8_t)n;
	vga_store.level_ok = VGA_STORE_LEVELS_OK;
	svc_set_vga();
}

static bool vga_has(unsigned int n)
{
	struct vga_meas m = { .hf = (uint16_t)(400u + 10u * n), .lines = 806u, .polarity = 1u };
	struct vga_tune t;

	return vga_store_find(&m, &t) == 1u && t.h_total == 1300u + n && t.phase == n;
}

/* a power-up with the store's RAM lost */
static void vga_boot(void)
{
	memset(&vga_store, 0, sizeof(vga_store));
	boot_armed();
}

/* SL.VGA: what the analog input keeps is in the three slots before the extension */
static void test_vga(void)
{
	unsigned int k;

	flash_fresh();
	vga_boot();
	EXPECT(!vga_has(1u), "an empty log: no mode");
	vga_put(1u);
	EXPECT(fl_progs == 0u && tmr_ms == SET_DEBOUNCE_MS, "it waits for the debounce");
	(void)timer();
	EXPECT(slog_vga_ok(&fl[0][1u * SLOG_SLOT_BYTES], 0u, 1u) &&
		       slog_vga_ok(&fl[0][2u * SLOG_SLOT_BYTES], 1u, 1u) &&
		       slog_vga_ok(&fl[0][3u * SLOG_SLOT_BYTES], 2u, 1u) && saved_at(0u, 4u),
	       "three slots, the extension, the record");
	vga_boot();
	EXPECT(vga_has(1u) && vga_store.level[0] == 1u && live_defaults(), "it loads");

	/* a change of the store while its slots are written: that save gets no record */
	vga_put(2u);
	tmr_due = false;
	svc_set_run(EV_TIMER);
	(void)steps(20u);
	vga_put(3u);
	(void)steps(STEPS_MAX);
	timers();
	EXPECT(set_svc.gen == set_svc.gen_flash, "the last state is saved");
	vga_boot();
	EXPECT(vga_has(1u) && vga_has(2u) && vga_has(3u) && vga_store.level[0] == 3u, "all three");

	/* the power goes at every piece of a save: the old state or the new one, never a mix */
	for (k = 1u; k <= SLOG_SAVE_SLOTS * SLOG_PIECES; k++) {
		flash_fresh();
		vga_boot();
		vga_put(4u);
		(void)timer();
		vga_put(5u);
		(void)svc_set_put(SV_BRIGHTNESS, 60u, SV_SRC_KEY);
		fl_cut_after = k;
		(void)timer();
		EXPECT(fl_cut, "cut %u", k);
		vga_boot();
		EXPECT(vga_has(4u) && vga_store.level[0] == (k == 25u ? 5u : 4u) &&
			       vga_has(5u) == (k == 25u) &&
			       svc_set_get(SV_BRIGHTNESS) == (k == 25u ? 60u : 100u),
		       "cut %u: one state", k);
	}

	/* a save of an image without the input: its values load, no mode is known */
	flash_fresh();
	put_part(0u, 1u, SLOG_KIND_EXT_V, 7u, 0u);
	put_part(0u, 2u, SLOG_KIND_V, 7u, 0u);
	vga_boot();
	EXPECT(!vga_has(5u) && svc_set_get(SV_CEC) == 0u, "no slots of the input");
	vga_put(6u);
	EXPECT(svc_set_reset() == E_OK, "a reset");
	timers();
	vga_boot();
	EXPECT(!vga_has(6u) && vga_store.level_ok != VGA_STORE_LEVELS_OK && live_defaults(),
	       "a reset forgets the modes too");
	/* before the load nothing is saved over it */
	set_svc.loaded = false;
	k = set_svc.gen;
	vga_put(6u);
	EXPECT(set_svc.gen == k, "not before the load");
}

#endif

/* svc_set_flush() asked every 5 ms with one step between, at most @max times: the calls it took */
static unsigned int flush(unsigned int max)
{
	unsigned int n = 0u;

	while (n < max && svc_set_flush() != 0u) {
		n++;
		(void)steps(5u);
	}
	return n;
}

/* more calls than any flush of the test needs (2 s of 5 ms ticks) */
#define FLUSH_MAX 400u

/* SL.FLUSH: the reset of an update waits for the save of a change, without its debounce */
static void test_flush(void)
{
	uint8_t p[SLOG_PAYLOAD];
	unsigned int n;
	uint8_t slot;

	flash_fresh();
	boot_armed();
	counts_clear();
	EXPECT(svc_set_flush() == 0u && fl_progs == 0u && !step_due, "%s",
	       "nothing changed: nothing to wait for, nothing written");
	(void)svc_set_put(SV_BRIGHTNESS, 33u, SV_SRC_DDC);
	EXPECT(svc_set_flush() == 0u && fl_progs == 0u, "%s",
	       "BLD.DDC: a DDC/CI change is not saved here either");

	(void)svc_set_put(SV_BRIGHTNESS, 34u, SV_SRC_KEY);
	n = flush(FLUSH_MAX);
	EXPECT(n > 0u && n < FLUSH_MAX && fl_progs == PIECES && saved_at(0u, 1u), "%s",
	       "a change still in its debounce: saved at once, then 0");

	/* a change during a save: both are in the flash before the answer is 0 */
	(void)svc_set_put(SV_BRIGHTNESS, 35u, SV_SRC_KEY);
	debounce_over();
	into_record();
	(void)svc_set_put(SV_OSD_POSITION, 7u, SV_SRC_KEY);
	n = flush(FLUSH_MAX);
	EXPECT(n < FLUSH_MAX && set_svc.phase == SET_PH_IDLE && !fl_open, "%s",
	       "the running save ends first");
	boot_armed();
	EXPECT(svc_set_get(SV_BRIGHTNESS) == 35u && svc_set_get(SV_OSD_POSITION) == 7u, "%s",
	       "the next boot has both changes");

	/* both sectors full: the save has its erase before it */
	flash_fill(SLOG_ERASED);
	put_header(0u, 3u);
	put_header(1u, 3u);
	payload_defaults(p);
	for (slot = 1u; slot < SLOG_SLOTS; slot++) {
		put_record(0u, slot, slot, p);
		put_record(1u, slot, (uint16_t)(slot + SLOG_SLOTS - 1u), p);
	}
	quiet = BL_PWM_US(SET_PIECE_QUIET_US) * 2u;
	boot_armed();
	(void)svc_set_put(SV_BRIGHTNESS, 36u, SV_SRC_KEY);
	EXPECT(flush(FLUSH_MAX) == FLUSH_MAX && fl_erases == 0u, "%s",
	       "full, no steady light: the caller's own limit ends the wait");
	quiet = BL_PWM_QUIET_ALL;
	EXPECT(flush(FLUSH_MAX) < FLUSH_MAX, "%s", "steady light: erased and saved");
	boot_armed();
	EXPECT(svc_set_get(SV_BRIGHTNESS) == 36u && fl_bad == 0u, "%s", "the next boot has it");

	/* a flash that takes nothing: no endless wait */
	(void)svc_set_put(SV_BRIGHTNESS, 37u, SV_SRC_KEY);
	fl_verify_fail = SET_FAILS_MAX;
	EXPECT(flush(FLUSH_MAX) < FLUSH_MAX && set_svc.fails == SET_FAILS_MAX, "%s",
	       "failed saves: given up, nothing left to wait for");
	fl_verify_fail = 0u;
}

int main(void)
{
#if SILMA_VGA_IN
	/* a save has other slots with it: the tests below count those of the other images */
	test_vga();
	if (SILMA_VGA_IN)
		return expect_summary("test_svc_set (analog input)");
#endif
	test_first();
	test_key_save();
	test_ddc_and_args();
	test_user_colours();
	test_old_record();
	test_led_migrate();
	test_audio();
	test_replug();
	test_led_menu();
	test_ext();
	test_power_cut();
	test_dark_and_quiet();
	test_fail_retry();
	test_change_mid_save();
	test_erase_check();
	test_reset();
	test_flush();
#if SILMA_DEBUG
	test_arm();
	test_hook();
	return expect_summary("test_svc_set (DEBUG)");
#else
	return expect_summary("test_svc_set");
#endif
}
