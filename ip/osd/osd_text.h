/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef SILMA_IP_OSD_OSD_TEXT_H
#define SILMA_IP_OSD_OSD_TEXT_H

#include <stdbool.h>

#include "port/compiler.h"

/**
 * osd_text_tile() - put tile osd_rd.piece of text osd_rd.text together from its letters in
 * osd_rd.tile (overwritten) and write it to the OSD SRAM
 * @turn: true = the tile turned by 180 degrees
 *
 * Writes OSD_TILE_BYTES bytes to the data port, which the caller has pointed at the tile's SRAM
 * word (all three bytes selected). A piece behind the text's last letter is a clear tile, so is a
 * text number the stream does not have (osd_text, below OSD_TEXT_COUNT). ip/osd/osd_text.c, code
 * bank 3, beside the letters and texts it reads (docs/banking.md "Bank 3"). Context: main context
 * only.
 */
void osd_text_tile(bool turn) BANKED;

#endif /* SILMA_IP_OSD_OSD_TEXT_H */
