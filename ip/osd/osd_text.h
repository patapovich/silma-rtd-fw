/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef SILMA_IP_OSD_OSD_TEXT_H
#define SILMA_IP_OSD_OSD_TEXT_H

#include <stdbool.h>

#include "port/compiler.h"

/**
 * osd_text_tile() - put tile osd_rd.piece of text osd_rd.text together from its letters in
 * osd_rd.tile (overwritten) and write it to the OSD SRAM
 *
 * Writes OSD_TILE_BYTES bytes to the data port, which the caller has pointed at the tile's SRAM
 * word (all three bytes selected). A piece behind the text's last letter is a clear tile, so is a
 * text number the stream does not have (osd_text, below OSD_TEXT_COUNT). ip/osd/osd_text.c, code
 * bank 3, beside the letters and texts it reads (docs/banking.md "Bank 3"). Context: main context
 * only.
 */
void osd_text_tile(void) BANKED;

/**
 * osd_text_letters() - as osd_text_tile(), tile osd_rd.piece of the bottom line whose letters are
 * in osd_dir.s.line (its n, letters)
 *
 * At 90 / 270 the tile goes up as the font library has it after its turn (spec/osd/README.md
 * "Turned glyphs"): the page is on the screen and its library has turned already.
 */
void osd_text_letters(void) BANKED;

/*
 * The byte loops of osd_text_tile(), its own (ip/osd/osd_text_run.c: assembler in the image, C in
 * the host tests)
 */

/* what osd_text_col() takes and gives back; the assembler knows the offsets (OSD_TEXT_RUN_*) */
struct osd_text_run {
	const uint8_t CODE *at; /* the packed byte column of one plane; after the call the next one
				 */
	uint8_t XDATA *to;      /* the plane row it starts at; after the call the row behind it */
	uint8_t rows;           /* its rows */
	uint8_t mul;            /* its shift to the right as a factor (256 >> pixels), 1 = none */
	uint8_t see;            /* OSD_TEXT_SEE_*: what of it is in the tile, 0 = nothing */
};

extern struct osd_text_run XDATA osd_tr;

#define OSD_TEXT_SEE_HERE 1u /* the high bytes of the products, the column at osd_tr.to */
#define OSD_TEXT_SEE_LOW  2u /* the low bytes, the byte column to the right of it */

/**
 * osd_text_clear() - an empty tile
 * @tile: OSD_TILE_BYTES bytes, all 0 after the call
 */
void osd_text_clear(uint8_t XDATA *tile);

/**
 * osd_text_col() - one plane of a letter's byte column into the tile, as osd_tr says
 *
 * Its tokens (ip/osd/osd_tiles.h osd_glyph) until all rows are there. An inked byte times
 * osd_tr.mul: the high byte of the product are its pixels moved right, the low one those that go
 * over into the byte column to the right; a letter that is not moved is all low bytes, in its own
 * column. Both are ORed into the tile.
 */
void osd_text_col(void);

/**
 * osd_text_turn() - the plane of the tile at osd_tr.to turned by 180 degrees
 *
 * Its bytes in reverse order, each reversed (osd_font_rev).
 */
void osd_text_turn(void);

/**
 * osd_text_left() - one plane of a left sub-glyph to the data port, no two bytes less than 13
 * cycles apart: the engine may run (spec/osd/README.md "Lost writes")
 * @q: the first of its rows: a whole byte column and the high half of the next one
 *
 * A word holds two rows, a the upper one (row 0 of the two), b the lower one: a << 12 | b, low byte
 * first.
 */
void osd_text_left(const uint8_t XDATA *q);

/**
 * osd_text_right() - the same of a right sub-glyph
 * @q: the first of its rows: the low half of a byte column and the whole next one
 */
void osd_text_right(const uint8_t XDATA *q);

/**
 * osd_text_right_back() - the plane of a right sub-glyph as the left one of the tile turned by 180
 * degrees
 * @q: the first of its last two rows, else as osd_text_right()
 *
 * Its words from the last to the first, each with its bits reversed (osd_font_rev): a turned tile
 * goes to the port without a turn in its buffer. The pause between two bytes is osd_text_left()'s.
 */
void osd_text_right_back(const uint8_t XDATA *q);

/**
 * osd_text_left_back() - the plane of a left sub-glyph as the right one of the turned tile
 * @q: the first of its last two rows, else as osd_text_left()
 */
void osd_text_left_back(const uint8_t XDATA *q);

/**
 * osd_text_quarter() - one plane of a sub-glyph to the data port, turned to 90 degrees
 *
 * In: osd_tr.to = the byte column of its last pixel column, at its first row; osd_tr.mul = the bit
 * of that pixel column. A bitmap of 12 rows of 18 bits, a pixel column each, from the last one to
 * the first, each from its top; one bit after the other, the first in the highest bit of a word,
 * which is in the byte the port takes last.
 */
void osd_text_quarter(void);

#endif /* SILMA_IP_OSD_OSD_TEXT_H */
