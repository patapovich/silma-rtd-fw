// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Firmware update: the installer's key guard (spec/update/layout.md UP.L1B.GUARD), which decides
 * whether the layout L0 key sector in the live slot may be erased. The loader and the host tests
 * link it; the image's updater never erases a live slot sector and links a guard that always
 * refuses (svc/svc_upd.c). Empty for a board without a key in its flash (UP.L.NOKEY).
 */
#include "lib/upd.h"

#ifdef UPDL_KEYS_START

/*
 * The key guard (UP.L1B.GUARD): a byte of the L1b key place and of the old one, the KSV's one bits,
 * and what the walk found. Fixed XDATA like the rest; both bytes are cleared before the guard
 * returns (keys.md: no key byte is kept).
 */
static uint32_t XDATA upd_ka;
static uint32_t XDATA upd_kb;
static uint8_t XDATA upd_kn;
static uint8_t XDATA upd_ko;
static uint8_t XDATA upd_kones;
static bool8_t XDATA upd_kdiff;
static bool8_t XDATA upd_kblank;

uint8_t upd_keys_guard(void)
{
	static uint16_t XDATA i;
	uint8_t b;

	upd_kones = 0;
	upd_ka = UPDL_KEYS_START + UPDL_KSV_AT;
	for (i = 0; i < (uint16_t)UPDL_KSV_LEN; i++) {
		upd_kn = upd_fl_key_byte(upd_ka);
		for (b = upd_kn; b; b &= (uint8_t)(b - 1u))
			upd_kones++;
		upd_ka++;
	}
	upd_kdiff = 0;
	upd_kblank = 1;
	upd_ka = UPDL_KEYS_START;
	upd_kb = UPDL_OLD_KEYS_START;
	for (i = 0; i < (uint16_t)UPDL_SECTOR; i++) {
		upd_kn = upd_fl_key_byte(upd_ka);
		upd_ko = upd_fl_key_byte(upd_kb);
		if (upd_ko != U8_MAX)
			upd_kblank = 0;
		if (upd_kn != upd_ko)
			upd_kdiff = 1;
		/* the old place holds data that differs: the KSV count decides */
		if (upd_kdiff && !upd_kblank)
			break;
		upd_ka++;
		upd_kb++;
	}
	upd_kn = 0;
	upd_ko = 0;
	if (upd_kblank || (upd_kones == (uint8_t)UPDL_KSV_ONES && upd_kdiff))
		return E_OK;
	return E_UPD_KEYS;
}
#endif
