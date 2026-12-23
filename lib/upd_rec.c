// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware update: the boot log records the image writes (spec/update/boot.md UP.B.WHO): CONFIRMED
 * after a good start (UP.B.CONF), STAGED and INSTALL after an upload, what a staging slot holds
 * (UP.T.HOLD) and the staging slot an upload may overwrite (UP.T.ALLOW). The image's updater links
 * this file and not the loader's decision (lib/upd_boot.c).
 */
#include "lib/upd.h"
#include "lib/upd_int.h"

/* The log entries the records read */
#define LG_INSTALLED (upd_lg.rec[UPD_LG_INSTALLED])
#define LG_CONFIRMED (upd_lg.rec[UPD_LG_CONFIRMED])

static uint32_t XDATA upd_rid;

uint8_t upd_confirm(uint32_t id)
{
	upd_rid = id;
	if (LG_CONFIRMED.kind && LG_CONFIRMED.id == upd_rid &&
	    !(LG_INSTALLED.kind && LG_INSTALLED.id == upd_rid &&
	      upd_newer(LG_INSTALLED.seq, LG_CONFIRMED.seq)))
		return E_OK;
	return upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_CONFIRMED, UPD_SLOT_NONE, upd_rid);
}

bool8_t upd_slot_holds(uint8_t slot)
{
	static uint8_t XDATA hs;

	hs = slot;
	if (!upd_lg.rec[hs].kind)
		return 0;
	if (upd_pkg_head(hs) != E_OK || upd_pk.id != upd_lg.rec[hs].id)
		return 0;
	return 1;
}

/* does staging slot @slot hold the newest CONFIRMED image's package (UP.T.HOLD) */
static bool8_t upd_holds_confirmed(uint8_t slot)
{
	static uint8_t XDATA cs;

	cs = slot;
	if (!LG_CONFIRMED.kind || !upd_lg.rec[cs].kind || upd_lg.rec[cs].id != LG_CONFIRMED.id)
		return 0;
	return upd_slot_holds(cs);
}

uint8_t upd_free_slot(void)
{
	static bool8_t XDATA held_a;

	held_a = upd_holds_confirmed(UPD_SLOT_A);
	if (!upd_holds_confirmed(UPD_SLOT_B))
		return held_a ? UPD_SLOT_B : UPD_SLOT_A;
	/* both: the newer STAGED record's copy stays (the last one a COMMIT checked whole) */
	if (held_a && upd_newer(upd_lg.rec[UPD_SLOT_A].seq, upd_lg.rec[UPD_SLOT_B].seq))
		return UPD_SLOT_B;
	return UPD_SLOT_A;
}

uint8_t upd_commit(uint8_t slot, uint32_t id, bool8_t install)
{
	static uint8_t XDATA s;
	static bool8_t XDATA inst;
	uint8_t r;

	s = slot;
	upd_rid = id;
	inst = install;
	r = upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_STAGED, s, upd_rid);
	if (r != E_OK || !inst)
		return r;
	return upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_INSTALL, s, upd_rid);
}
