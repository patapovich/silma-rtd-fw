// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The image's updater in the DDC/CI service (spec/update/protocol.md UP.T.IMAGE), layout L1b builds
 * only: the flash primitives of lib/upd over the flash engine in its update scope (spec/flash/
 * README.md FL.UPD), the hand-off of the update messages from svc/svc_ddcci.c to lib/upd_ci.c, the
 * session's quiet time and steady backlight, the reset into the loader after COMMIT with install,
 * and the confirmation of the running image (spec/update/boot.md UP.B.CONF). code bank 6, with the
 * engine and the DDC/CI service.
 *
 * Internal RAM: none. Arguments go to the XDATA state before the first call, and the 32-bit address
 * steps add one variable to an XDATA object (SDCC spills a sum of two variables to internal RAM).
 */
#include "lib/records.h"
#include "lib/upd.h"
#include "lib/upd_ci.h"
#include "lib/mccs.h"
#include "lib/settings_values.h"
#include "ip/dbgslave/dbgslave_ci.h"
#include "ip/flash/flash.h"
#include "hal/bl_pwm.h"
#include "hal/led_soft.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "kernel/bootrec.h"
#include "flash_layout.h"
#include "svc/svc.h"
#include "svc/svc_upd.h"

#ifndef SILMA_UPD
#error "the image's updater is built with SILMA_UPD (set for its module table rows)"
#endif

/* the longest read of one engine call (its byte count is one byte) */
#define UPD_RD_MAX U8_MAX
/* a program or erase still busy after this long is a stuck flash (erase maximum 300 ms
 * plus margin; the MCU stands still while it erases, FL.STALL, so the poll only checks)
 */
#define UPD_BUSY_MS (FLASH_ERASE_MAX_MS + 50u)
/* the PWM stops at the end of its period after the 100 % set: 3.2 ms at the dark end */
#define UPD_STEADY_MS 4u
#define UPD_MS_PER_S  1000u
/* the backlight duty of a session: 100 % = steady on (hal/bl_pwm.h bl_pwm_set), no PWM
 * edge for a stall to delay (BLD.FLASH)
 */
#define UPD_STEADY_PCT 100u
/* a changed setting has this long to be saved before the reset of an install (UP.T.SAVE):
 * the save takes some 0.04 s, with a tidy erase behind it 0.15 s (emu2), and failed steps end it
 */
#define UPD_SAVE_MS 2000u

/* nothing of the flash read yet, before the first tick of the share */
#define UPD_PH_NONE 0u
/* the boot log being read, a piece a tick, then the running image's id */
#define UPD_PH_READ 1u
/* all of it read: update messages are served */
#define UPD_PH_READY 2u
/* an install is taken: the reset as soon as the settings are saved (UP.T.SAVE) */
#define UPD_PH_INSTALL 3u

STATIC_ASSERT(UPDL_SECTOR == FLASH_SECTOR_BYTES, "lib/upd and the engine share a sector size");

/**
 * struct svc_upd - the updater glue's state (nothing survives a reset, UP.T.RESUME)
 * @phase: UPD_PH_*: the boot log and the running image's id not read yet, being read, read; an
 *         install taken
 * @open: the session was armed at the last look (the backlight is held steady)
 * @done: the running image is confirmed this boot (or has no valid header)
 * @t_msg: k_now16() at the last update message
 * @t_conf: k_now16() at the last confirmation second
 * @conf_s: seconds counted towards UPD_CONF_S_S
 * @a: flash address of the primitive's next step
 * @p: XDATA pointer of the primitive's next step
 * @n: bytes left of the primitive
 * @k: bytes of this step
 * @e: result of the primitive
 * @t0: k_now16() at the start of a wait, or when an install was taken (UPD_PH_INSTALL)
 * @req: the parsed request (the framing check runs again here, on the service's error path only)
 */
struct svc_upd {
	uint8_t phase;
	uint8_t open;
	uint8_t done;
	uint16_t t_msg;
	uint16_t t_conf;
	uint8_t conf_s;
	uint32_t a;
	const uint8_t XDATA *p;
	uint16_t n;
	uint8_t k;
	uint8_t e;
	uint16_t t0;
	struct mccs_req req;
};

static struct svc_upd XDATA su;

#ifdef UPDL_STATE_AT
STATIC_ASSERT(sizeof(struct upd_log) <= UPD_ST_LEN && sizeof(struct upd_ci_state) <= UPD_ST_LEN,
	      "the state fits its places in kernel/upd_state_abs.s");
STATIC_ASSERT(UPD_EQ(UPDL_STATE_AT, X_UPD_LG) && UPD_EQ(X_UPD_LG + UPD_ST_LEN, X_UPD_CI),
	      "the places of kernel/upd_state_abs.s");
#endif

/* ---- platform primitives of lib/upd (lib/upd.h) over the flash engine, update scope (FL.UPD) */

void upd_fl_read(uint32_t a, uint8_t XDATA *buf, uint16_t n)
{
	su.a = a;
	su.p = buf;
	su.n = n;
	/* a walk of a package is bounded by its slot: the main loop counts as alive meanwhile */
	k_checkin = 1;
	flash_scope(true);
	while (su.n != 0u) {
		/* to the sector end, at most one engine read */
		su.k = UPD_RD_MAX;
		if ((uint16_t)(FLASH_SECTOR_BYTES - ((uint16_t)su.a & (FLASH_SECTOR_BYTES - 1u))) <
		    su.k)
			su.k = (uint8_t)(FLASH_SECTOR_BYTES -
					 ((uint16_t)su.a & (FLASH_SECTOR_BYTES - 1u)));
		if (su.n < su.k)
			su.k = (uint8_t)su.n;
		flash_read(su.a, (uint8_t XDATA *)su.p, su.k);
		su.a += su.k;
		su.p += su.k;
		su.n -= su.k;
	}
	flash_scope(false);
}

/* BLD.FLASH: no PWM edge may fall into a stall: wait a little for the steady backlight */
static bool upd_bl_steady(void)
{
	su.t0 = k_now16();
	/* cppcheck-suppress duplicateExpression ; bl_pwm_quiet() is constant without the PWM */
	while (bl_pwm_quiet() != BL_PWM_QUIET_ALL)
		if ((uint16_t)(k_now16() - su.t0) > UPD_STEADY_MS)
			return false;
	return true;
}

/* the started program or erase ends (the MCU stood still meanwhile: FL.STALL) */
static uint8_t upd_idle_wait(void)
{
	su.t0 = k_now16();
	while (flash_busy())
		if ((uint16_t)(k_now16() - su.t0) > UPD_BUSY_MS)
			return E_BUSY;
	return E_OK;
}

/* the window opened in the update scope; E_ORDER when the settings service holds it */
static uint8_t upd_win_open(void)
{
	if (!upd_bl_steady())
		return E_BUSY;
	flash_scope(true);
	su.e = flash_open();
	if (su.e != E_OK)
		flash_scope(false); /* a window the settings service holds stays its own */
	return su.e;
}

static void upd_win_close(void)
{
	flash_close();
	flash_scope(false);
}

uint8_t upd_fl_erase(uint32_t a)
{
	su.a = a;
	if (upd_win_open() != E_OK)
		return E_FLASH;
	k_checkin = 1; /* FL.DOG: the erase starts with a fresh check-in */
	/* a dimmed green LED dark over the erase stall (spec/led.md "Green LED") */
	led_soft_erase_begin();
	su.e = flash_erase(su.a);
	led_soft_erase_end();
	if (su.e == E_OK)
		su.e = upd_idle_wait();
	upd_win_close();
	if (su.e != E_OK)
		return E_FLASH;
	return E_OK;
}

uint8_t upd_fl_prog(uint32_t a, const uint8_t XDATA *buf, uint8_t n)
{
	su.a = a;
	su.p = buf;
	su.n = n;
	if (upd_win_open() != E_OK)
		return E_FLASH;
	/* FL.PIECE: pieces of the engine's length, each to its end; lib/upd reads the whole back */
	while (su.n != 0u && su.e == E_OK) {
		su.k = FLASH_PIECE_BYTES;
		if (su.n < su.k)
			su.k = (uint8_t)su.n;
		su.e = flash_program(su.a, su.p, su.k);
		if (su.e == E_OK)
			su.e = upd_idle_wait();
		su.a += su.k;
		su.p += su.k;
		su.n -= su.k;
	}
	upd_win_close();
	if (su.e != E_OK)
		return E_FLASH;
	return E_OK;
}

#ifdef UPDL_KEYS_START
/* the updater never reads a key place (UPD_W_UPDATER has no live slot sector to erase) */
uint8_t upd_fl_key_byte(uint32_t a)
{
	(void)a;
	return 0u;
}

/*
 * The image's key guard always refuses (spec/update/layout.md UP.L1B.GUARD): only the loader's
 * installer may erase the old key place, and the updater's allow list holds no live slot sector,
 * so upd_erase() never asks.
 */
uint8_t upd_keys_guard(void)
{
	return E_UPD_KEYS;
}
#endif

/* ---- the DDC/CI service's side */

/* the backlight held steady while a session is armed, the user's value back after it */
static void upd_session_look(void)
{
	if (upd_ci_open() == su.open)
		return;
	su.open = upd_ci_open();
	if (su.open)
		svc_bl_now(UPD_STEADY_PCT); /* no ramp: the flash work may come next */
	else
		svc_bl_brightness(svc_set_get(SV_BRIGHTNESS));
}

/* COMMIT with install is taken: the reset comes from the ticks, no message is served any more */
static void upd_leave(void)
{
	su.phase = UPD_PH_INSTALL;
	su.t0 = k_now16();
	/* a key may have dimmed the light meanwhile: an erase of the store needs it steady */
	svc_bl_now(UPD_STEADY_PCT);
}

/* UP.T.SAVE: a setting changed just before is saved, then the loader installs (boot.md) */
static void upd_leave_tick(void)
{
	if (svc_set_flush() == 0u || (uint16_t)(k_now16() - su.t0) >= UPD_SAVE_MS)
		k_reset_deliberate();
}

void svc_upd_start(void) BANKED
{
	/* no flash access at boot: the first tick of the share reads (DEBUG: after the read arm) */
	su.phase = UPD_PH_NONE;
	su.open = 0u;
	su.done = 0u;
	su.conf_s = 0u;
	upd_ci_abort(); /* no session: svc_upd_hold() asks before the first tick */
}

/*
 * the first ticks: the session closed, then the boot log and the running image's id read, a step a
 * tick (the whole log at once held the main loop for 0.7 s)
 */
static void upd_start_tick(void)
{
	if (su.phase == UPD_PH_NONE) {
		su.phase = UPD_PH_READ;
		su.t_conf = k_now16();
		su.t_msg = su.t_conf;
		upd_ci_start();
		return;
	}
	if (!upd_ci_ready())
		return;
	su.phase = UPD_PH_READY;
	/* no valid live header (not an image the loader started): nothing to confirm */
	if (upd_ci.id == 0u)
		su.done = 1u;
}

bool svc_upd_serve(uint8_t n) BANKED
{
	if (su.phase != UPD_PH_READY || n > DBGSLAVE_CI_DEPTH ||
	    mccs_parse(dbgslave_ci_sub, dbgslave_ci_buf, n, &su.req) != E_OPCODE)
		return false;
	/*
	 * UP.T.STALE: the slave's memory keeps the last reply until a new one is loaded, and a
	 * sector CRC takes tens of ms: for a status request the null message goes in first, so a
	 * host read meanwhile never meets an old reply of the same offset. Not for the other
	 * messages: a buffer reset would also empty a host write already in it (UP.T.GAP)
	 */
	if (dbgslave_ci_buf[1] == UPP_OP_TABLE_READ)
		dbgslave_ci_reply(upd_ci.out, mccs_reply_null(upd_ci.out));
	su.k = upd_ci_serve(dbgslave_ci_buf + 1u, (uint8_t)(dbgslave_ci_buf[0] & MCCS_LEN_MASK));
	if (su.k == UPD_CI_NOT_MINE)
		return false;
	su.t_msg = k_now16();
	if (su.k == UPD_CI_REPLY)
		dbgslave_ci_reply(upd_ci.out, upd_ci.out_n);
	if (su.k == UPD_CI_INSTALL)
		upd_leave();
	else
		upd_session_look();
	return true;
}

bool svc_upd_hold(void) BANKED
{
	if (upd_ci_open())
		return true;
	return false;
}

void svc_upd_tick(void) BANKED
{
	if (su.phase == UPD_PH_INSTALL) {
		upd_leave_tick();
		return;
	}
	if (su.phase != UPD_PH_READY) {
		upd_start_tick();
		return;
	}
	/* UPP_SESSION_S_S without an update message: the session closes, nothing appended */
	if (upd_ci_open() && (uint16_t)(k_now16() - su.t_msg) >= UPP_SESSION_S_S * UPD_MS_PER_S)
		upd_ci_abort();
	upd_session_look();
	if (su.done != 0u || (uint16_t)(k_now16() - su.t_conf) < UPD_MS_PER_S)
		return;
	su.t_conf += UPD_MS_PER_S;
	if (++su.conf_s < UPD_CONF_S_S)
		return;
	/*
	 * UP.B.CONF: one try per boot, none without usable data of the panel (the loader then takes
	 * the last good image). The log is not read again: upd_lg has every record this image wrote
	 */
	su.done = 1u;
	if (svc_panel_none() != 0u)
		return;
	(void)upd_confirm(upd_ci.id);
}
