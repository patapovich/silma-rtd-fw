// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware update: the boot log records the image writes (spec/update/boot.md UP.B.WHO): CONFIRMED
 * after a good start (UP.B.CONF), STAGED and INSTALL after an upload, and the staging slot an
 * upload may overwrite (UP.T.ALLOW). The image's updater links this file and not the loader's
 * decision (lib/upd_boot.c).
 */
#include "lib/upd.h"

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
	upd_rid = id;
	inst = install;
	r = upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_STAGED, s, upd_rid);
	if (r != E_OK || !inst)
		return r;
	return upd_log_append(UPD_W_UPDATER, UPD_BL_KIND_INSTALL, s, upd_rid);
}
