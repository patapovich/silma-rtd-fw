// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The one reader of the bank 4 part of the OSD tile pool, code bank 4 (docs/banking.md "Bank 4"):
 * MOVC reads the mapped bank, so only bank 4 code can read osd_tile_pool4; the player in bank 1
 * reaches it through the bank trampoline.
 */

#include "ip/osd/osd_tiles.h"

uint8_t osd_pool4_read(uint16_t off, uint8_t XDATA *dst, uint8_t n) BANKED
{
	uint8_t k;

	if (off >= OSD_TILE_POOL4_BYTES)
		return 0;
	if (n > OSD_TILE_POOL4_BYTES - off)
		n = (uint8_t)(OSD_TILE_POOL4_BYTES - off);
	for (k = 0; k < n; k++)
		dst[k] = osd_tile_pool4[off + k];
	return n;
}
