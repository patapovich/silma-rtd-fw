// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The one reader of the bank 7 part of the OSD tile pool, code bank 7 (docs/banking.md "Bank 7"):
 * the tiles past banks 3 / 4 and the large map images of both input variants of the page stream, so
 * every build links this file. MOVC reads the mapped bank, so only bank 7 code can read
 * osd_tile_pool7; the player in bank 1 reaches it through the bank trampoline.
 */

#include "ip/osd/osd_tiles.h"

uint8_t osd_pool7_read(void) BANKED
{
	const uint8_t CODE *src = &osd_tile_pool7[osd_rd.off];
	uint8_t n = osd_rd.n;
	uint8_t k;

	/* the array of a bank without stream bytes holds one 0xFF byte no section names */
	if (osd_rd.off >= OSD_TILE_POOL7_SIZE)
		return 0;
	if (n > OSD_TILE_POOL7_SIZE - osd_rd.off)
		n = (uint8_t)(OSD_TILE_POOL7_SIZE - osd_rd.off);
	for (k = 0; k < n; k++)
		osd_rd.buf[k] = src[k];
	return n;
}
