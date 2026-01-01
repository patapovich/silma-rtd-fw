// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The one reader of the bank 5 part of the OSD tile pool, code bank 5 (docs/banking.md "Bank 5"):
 * both input variants of the page stream have that part (the DP variant since its input rows,
 * spec/osd/README.md "Input rows in DP builds"; the one-input stream since the no signal card's
 * unsupported form), so every build links this file. MOVC reads the mapped bank, so only bank 5
 * code can read osd_tile_pool5; the player in bank 1 reaches it through the bank trampoline.
 */

#include "ip/osd/osd_tiles.h"

uint8_t osd_pool5_read(uint16_t off, uint8_t XDATA *dst, uint8_t n) BANKED
{
	uint8_t k;

	if (off >= OSD_TILE_POOL5_BYTES)
		return 0;
	if (n > OSD_TILE_POOL5_BYTES - off)
		n = (uint8_t)(OSD_TILE_POOL5_BYTES - off);
	for (k = 0; k < n; k++)
		dst[k] = osd_tile_pool5[off + k];
	return n;
}
