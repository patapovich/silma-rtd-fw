// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware update: the loader's boot decision (spec/update/boot.md "Boot flow of the loader",
 * "Confirmation and fallback") and the records the image writes (CONFIRMED; STAGED and INSTALL
 * after an upload). Every decision is taken again from the log after each step, so a power cut
 * anywhere resumes from the flash alone.
 */
#include "lib/upd.h"

/* Rounds of the decision per boot: install, fall back, install the fallback, start */
#define UPD_BOOT_STEPS 4u

/* The log entries the decision reads */
#define LG_INSTALL   (upd_lg.rec[UPD_LG_INSTALL])
#define LG_INSTALLED (upd_lg.rec[UPD_LG_INSTALLED])
#define LG_CONFIRMED (upd_lg.rec[UPD_LG_CONFIRMED])
#define LG_BAD       (upd_lg.rec[UPD_LG_BAD])

static uint32_t XDATA upd_id;

/* is image upd_id marked BAD after the record of entry @k */
static bool8_t upd_bad_after(uint8_t k)
{
	if (!LG_BAD.kind || LG_BAD.id != upd_id || !upd_newer(LG_BAD.seq, upd_lg.rec[k].seq))
		return 0;
	return 1;
}

/* an INSTALL newer than the last INSTALLED and not marked BAD since */
static bool8_t upd_pending(void)
{
	if (!LG_INSTALL.kind)
		return 0;
	upd_id = LG_INSTALL.id;
	if (upd_bad_after(UPD_LG_INSTALL))
		return 0;
	if (!LG_INSTALLED.kind || upd_newer(LG_INSTALL.seq, LG_INSTALLED.seq))
		return 1;
	return 0;
}

/* the newest INSTALLED image has not confirmed since its install and is not BAD */
static bool8_t upd_trying(void)
{
	if (!LG_INSTALLED.kind)
		return 0;
	upd_id = LG_INSTALLED.id;
	if (upd_bad_after(UPD_LG_INSTALLED))
		return 0;
	if (LG_CONFIRMED.kind && LG_CONFIRMED.id == LG_INSTALLED.id &&
	    upd_newer(LG_CONFIRMED.seq, LG_INSTALLED.seq))
		return 0;
	return 1;
}

/* the live image upd_id is marked BAD after its install */
static bool8_t upd_live_bad(void)
{
	if (!LG_BAD.kind || LG_BAD.id != upd_id)
		return 0;
	if (LG_INSTALLED.kind && !upd_newer(LG_BAD.seq, LG_INSTALLED.seq))
		return 0;
	return 1;
}

/* is the package of staging slot @s the last CONFIRMED image's (a STAGED record, then the check) */
static bool8_t upd_fallback_in(uint8_t s)
{
	static uint8_t XDATA slot;

	slot = s;
	if (!upd_lg.rec[slot].kind || upd_lg.rec[slot].id != LG_CONFIRMED.id)
		return 0;
	if (upd_pkg_check(slot) != E_OK || upd_pk.id != LG_CONFIRMED.id)
		return 0;
	return 1;
}

/* UP.B.FALL: ask for an install of the last CONFIRMED image's package; 0 when there is none */
static bool8_t upd_fallback(void)
{
	static uint8_t XDATA s;

	if (!LG_CONFIRMED.kind)
		return 0;
	upd_id = LG_CONFIRMED.id;
	if (upd_bad_after(UPD_LG_CONFIRMED))
		return 0;
	for (s = UPD_SLOT_A; s <= UPD_SLOT_B; s++) {
		if (!upd_fallback_in(s))
			continue;
		if (upd_log_append(UPD_W_INSTALLER, UPD_BL_KIND_INSTALL, s, LG_CONFIRMED.id) !=
		    E_OK)
			return 0;
		return 1;
	}
	return 0;
}

/* a pending INSTALL: check and install it; INSTALLED, or BAD and the fallback */
static void upd_do_install(void)
{
	uint8_t r = upd_pkg_check(LG_INSTALL.slot);

	if (r == E_OK && upd_pk.id != LG_INSTALL.id)
		r = E_UPD_PKG;
	if (r == E_OK)
		r = upd_install();
	if (r == E_OK) {
		upd_log_append(UPD_W_INSTALLER, UPD_BL_KIND_INSTALLED, LG_INSTALL.slot,
			       LG_INSTALL.id);
		return;
	}
	upd_log_append(UPD_W_INSTALLER, UPD_BL_KIND_BAD, UPD_SLOT_NONE, LG_INSTALL.id);
	upd_fallback();
}

/* UP.B.TRIES: a boot of an image not confirmed yet; nonzero when it may start */
static bool8_t upd_do_try(void)
{
	/* a crash, watchdog reset or power cut before CONFIRMED counted */
	if (upd_tries_used(LG_INSTALLED.tries) < UPD_TRIES && upd_log_try() == E_OK &&
	    upd_live_check(1, &upd_id) == E_OK && upd_id == LG_INSTALLED.id)
		return 1;
	upd_log_append(UPD_W_INSTALLER, UPD_BL_KIND_BAD, UPD_SLOT_NONE, LG_INSTALLED.id);
	upd_fallback();
	return 0;
}

uint8_t upd_boot(void)
{
	static uint8_t XDATA step;
	uint8_t r;

	upd_log_scan();
	for (step = 0; step < UPD_BOOT_STEPS; step++) {
		if (upd_pending()) {
			upd_do_install();
			continue;
		}
		if (upd_trying()) {
			if (upd_do_try())
				return UPD_ACT_START;
			continue;
		}
		r = upd_live_check(0, &upd_id);
		if (r == E_OK && !upd_live_bad())
			return UPD_ACT_START;
		/*
		 * no valid header, or the live image is BAD (a cut between BAD and the fallback's
		 * INSTALL): the last confirmed image, if there is one
		 */
		if (!upd_fallback()) {
			if (r == E_OK)
				return UPD_ACT_START;
			return UPD_ACT_RECOVER;
		}
	}
	/* UP.B.REC (until the recovery receiver exists): a slot with a valid header starts */
	if (upd_live_check(0, &upd_id) == E_OK)
		return UPD_ACT_START;
	return UPD_ACT_RECOVER;
}

uint8_t upd_confirm(uint32_t id)
{
	upd_id = id;
	if (LG_CONFIRMED.kind && LG_CONFIRMED.id == upd_id &&
	    !(LG_INSTALLED.kind && LG_INSTALLED.id == upd_id &&
	      upd_newer(LG_INSTALLED.seq, LG_CONFIRMED.seq)))
		return E_OK;
	return upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_CONFIRMED, UPD_SLOT_NONE, upd_id);
}

uint8_t upd_free_slot(void)
{
	if (LG_CONFIRMED.kind && upd_lg.rec[UPD_SLOT_A].kind &&
	    upd_lg.rec[UPD_SLOT_A].id == LG_CONFIRMED.id)
		return UPD_SLOT_B;
	return UPD_SLOT_A;
}

uint8_t upd_commit(uint8_t slot, uint32_t id, bool8_t install)
{
	static uint8_t XDATA s;
	static bool8_t XDATA inst;
	uint8_t r;

	s = slot;
	upd_id = id;
	inst = install;
	r = upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_STAGED, s, upd_id);
	if (r != E_OK || !inst)
		return r;
	return upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_INSTALL, s, upd_id);
}
