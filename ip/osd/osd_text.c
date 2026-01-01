// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Text of the OSD pages from single letters (ip/osd/osd_text.h): the flash holds each letter once
 * per text size and each text as letter numbers with their columns (ip/osd/osd_tiles.h osd_glyph,
 * osd_text; generated ip/osd/osd_letters.c); a tile of a text is put together when a page program
 * or a state change list uploads it. Code bank 3, the bank of the letters: MOVC reads the mapped
 * bank.
 *
 * The work buffer osd_rd.tile holds the tile as two bit planes, each TILE_COLS byte columns of
 * OSD_TEXT_TILE_H rows (leftmost pixel = bit 7), the order of the letter records, so a letter's
 * byte column goes in with one shift per byte. No two letters of a text ink one pixel
 * (tools/gen_osd_page.py text_tile), so OR puts them together. The port order of a 24 x 36 tile is
 * four 12 x 18 sub-glyphs, each plane 0 then plane 1, two rows to a word [from
 * pack_tile_2bit order].
 */

#include "ip/osd/osd_text.h"
#include "ip/osd/osd.h"
#include "ip/osd/osd_line.h"
#include "ip/osd/osd_tiles.h"
#include "hal/reg.h"
#include "chip_fields.h"

#define PX_PER_BYTE 8u /* pixels of one plane byte */
#define PX_SHIFT    3u /* PX_PER_BYTE = 1 << PX_SHIFT */
#define NIBBLE      4u /* bits of half a byte */
#define WORD_ROWS   2u /* rows of a sub-glyph in one word */
#define HALVES      2u /* sub-glyphs beside and below each other, byte pairs of a turn */
#define TILE_COLS   (OSD_TEXT_TILE_W / PX_PER_BYTE)
#define PLANE_BYTES (TILE_COLS * OSD_TEXT_TILE_H)
#define HALF_ROWS   (OSD_TEXT_TILE_H / HALVES)
/* the sub-glyphs times the planes, and the bits of one's number: its plane, right half, lower half
 */
#define UNITS      8u
#define UNIT_PLANE 1u
#define UNIT_RIGHT 2u
#define UNIT_BELOW 4u

STATIC_ASSERT(PX_PER_BYTE == 1u << PX_SHIFT, "the shift of a pixel column to its byte");
STATIC_ASSERT(PLANE_BYTES + PLANE_BYTES == OSD_TILE_BYTES, "two bit planes fill one tile");
STATIC_ASSERT((PX_PER_BYTE + NIBBLE) * HALVES == OSD_TEXT_TILE_W,
	      "a sub-glyph is a byte and a half wide");
/* the bits the assembler of ip/osd/osd_text_run.c tests: 6 and 7 of a token, 0 and 1 of see */
STATIC_ASSERT(OSD_GLYPH_LEN + 1u == OSD_GLYPH_LITERAL &&
		      OSD_GLYPH_LITERAL + OSD_GLYPH_LITERAL == OSD_GLYPH_RUN &&
		      OSD_TEXT_SEE_HERE == 1u &&
		      OSD_TEXT_SEE_HERE + OSD_TEXT_SEE_HERE == OSD_TEXT_SEE_LOW,
	      "the assembler loops know the bits");

/*
 * L12: the tile being put together. No pointer goes in as an argument and no local lives over a
 * call: SDCC gives each of those XDATA bytes of its own, and the DEBUG DP image has none left
 */
static struct {
	int16_t x;    /* the pen, from the tile's first column: letter() moves it over its letter */
	uint8_t cols; /* byte columns left; osd_text_tile(): the pen step of a letter passed over */
	int8_t c;     /* byte column of the tile its high bytes go to, may be left of it */
} XDATA tx;

/* L12: what the byte loops take and give back (ip/osd/osd_text.h) */
struct osd_text_run XDATA osd_tr;

/* the letter at osd_tr.at into the buffer, the pen before it at pixel tx.x of the tile (or left of
 * it)
 */
static void letter(void)
{
	int16_t x = tx.x + (int8_t)osd_tr.at[OSD_GLYPH_AT_LEFT];

	tx.x += osd_tr.at[OSD_GLYPH_AT_ADV];
	tx.cols = osd_tr.at[OSD_GLYPH_AT_COLS] & (uint8_t)~OSD_GLYPH_HALF;
	/* at least -(31 x OSD_TEXT_TILE_W) / 8 - 1 = -94: fits tx.c */
	tx.c = (int8_t)(x >> PX_SHIFT);
	if ((int8_t)(tx.c + (int8_t)tx.cols) < 0)
		return; /* all of it left of the tile */
	osd_tr.rows = osd_tr.at[OSD_GLYPH_AT_ROWS];
	osd_tr.mul = (uint8_t)((uint16_t)(UINT8_MAX + 1u) >> (LO8(x) & (PX_PER_BYTE - 1u)));
	if (osd_tr.mul == 0u) {
		osd_tr.mul = 1u;
		tx.c--; /* not moved: the low bytes alone, for the column to the right of tx.c */
	}
	osd_tr.to = osd_rd.tile + (int16_t)tx.c * (int16_t)OSD_TEXT_TILE_H;
	osd_tr.to += osd_tr.at[OSD_GLYPH_AT_TOP];
	osd_tr.at += OSD_GLYPH_HEAD;
	for (; tx.cols != 0u && tx.c < (int8_t)TILE_COLS; tx.cols--) {
		osd_tr.see = 0u;
		if (tx.c >= 0 && osd_tr.mul != 1u)
			osd_tr.see = OSD_TEXT_SEE_HERE;
		if (tx.c >= -1 && tx.c != (int8_t)(TILE_COLS - 1u))
			osd_tr.see |= OSD_TEXT_SEE_LOW;
		osd_text_col();
		osd_tr.to += PLANE_BYTES - osd_tr.rows;
		osd_text_col();
		osd_tr.to -= PLANE_BYTES - OSD_TEXT_TILE_H + osd_tr.rows;
		tx.c++;
	}
}

/* a row of two sub-glyphs, osd_tr.to = the buffer's first row of it */
static void put_cells(void)
{
	osd_text_left(osd_tr.to);
	osd_tr.to += PLANE_BYTES;
	osd_text_left(osd_tr.to);
	osd_tr.to -= PLANE_BYTES - OSD_TEXT_TILE_H;
	osd_text_right(osd_tr.to);
	osd_tr.to += PLANE_BYTES;
	osd_text_right(osd_tr.to);
}

/* the tile in osd_rd.tile turned by 180 degrees */
static void turn_tile(void)
{
	osd_tr.to = osd_rd.tile;
	osd_text_turn();
	osd_tr.to += PLANE_BYTES;
	osd_text_turn();
}

/* the same of the tile turned by 180 degrees, osd_tr.to = the first of the row's last two rows */
static void put_cells_back(void)
{
	osd_tr.to += OSD_TEXT_TILE_H;
	osd_text_right_back(osd_tr.to);
	osd_tr.to += PLANE_BYTES;
	osd_text_right_back(osd_tr.to);
	osd_tr.to -= PLANE_BYTES + OSD_TEXT_TILE_H;
	osd_text_left_back(osd_tr.to);
	osd_tr.to += PLANE_BYTES;
	osd_text_left_back(osd_tr.to);
}

/* the tile in osd_rd.tile to the data port, on a page at 180 degrees turned by as much */
static void put_tile(void)
{
	if (osd_rd.orient == OSD_ORIENT_180) {
		osd_tr.to = osd_rd.tile + (OSD_TEXT_TILE_H - WORD_ROWS);
		put_cells_back();
		osd_tr.to = osd_rd.tile + (HALF_ROWS - WORD_ROWS);
		put_cells_back();
		return;
	}
	osd_tr.to = osd_rd.tile;
	put_cells();
	osd_tr.to = osd_rd.tile + HALF_ROWS;
	put_cells();
}

void osd_text_tile(void) BANKED
{
	const uint8_t CODE *t;
	uint8_t n;

	osd_text_clear(osd_rd.tile);
	if (osd_rd.text < OSD_TEXT_COUNT) {
		t = &osd_text[osd_text_at[osd_rd.text]];
		n = t[OSD_TEXT_AT_COUNT];
		tx.x = (int16_t)t[OSD_TEXT_AT_PEN] -
		       (int16_t)((uint16_t)osd_rd.piece * OSD_TEXT_TILE_W);
		t += OSD_TEXT_HEAD;
		/*
		 * the letters whose pen ends left of the tile ink nothing in it: over them without
		 * a call (every tile of a text starts at its first letter)
		 */
		for (; n != 0u; n--) {
			if ((*t & OSD_TEXT_WIDER) != 0u)
				tx.x++; /* the letter before: its width was rounded up */
			tx.cols = osd_glyph[osd_glyph_at[*t & (uint8_t)~OSD_TEXT_WIDER] +
					    OSD_GLYPH_AT_ADV];
			if ((int16_t)(tx.x + tx.cols) >= -(int16_t)OSD_GLYPH_OVER)
				break;
			tx.x += tx.cols;
			t++;
		}
		/* the pen goes to the right only, no letter reaches so far left of it */
		while (n != 0u && tx.x < (int16_t)(OSD_TEXT_TILE_W + PX_PER_BYTE)) {
			osd_tr.at = osd_glyph + osd_glyph_at[*t & (uint8_t)~OSD_TEXT_WIDER];
			letter();
			t++;
			n--;
			if (n != 0u && (*t & OSD_TEXT_WIDER) != 0u)
				tx.x++;
		}
	}
	put_tile();
}

/*
 * the tile in osd_rd.tile to the data port as the font library has it after its turn to 90 or 270
 * degrees (osd_text_quarter). 270 is the tile turned by 180 degrees, then to 90: its sub-glyphs
 * come from the last to the first then
 */
static void put_turned(void)
{
	uint8_t u;

	if (osd_rd.orient == OSD_ORIENT_270)
		turn_tile();
	/* counted in tx.cols: no local lives over a call */
	for (tx.cols = 0u; tx.cols != UNITS; tx.cols++) {
		u = tx.cols;
		if (osd_rd.orient == OSD_ORIENT_270)
			u ^= UNIT_RIGHT | UNIT_BELOW;
		osd_rd.piece = u;
		/* the last pixel column of a left sub-glyph, in the byte column in the middle */
		osd_tr.to = osd_rd.tile + OSD_TEXT_TILE_H;
		osd_tr.mul = 1u << NIBBLE;
		if ((u & UNIT_RIGHT) != 0u) {
			osd_tr.to += OSD_TEXT_TILE_H;
			osd_tr.mul = 1u;
		}
		if ((osd_rd.piece & UNIT_PLANE) != 0u)
			osd_tr.to += PLANE_BYTES;
		if ((osd_rd.piece & UNIT_BELOW) != 0u)
			osd_tr.to += HALF_ROWS;
		osd_text_quarter();
	}
}

void osd_text_letters(void) BANKED
{
	/* the numbers of the loop are in osd_dir.s.line: no local lives over a call (XDATA) */
	osd_text_clear(osd_rd.tile);
	tx.x = -(int16_t)((uint16_t)osd_rd.piece * OSD_TEXT_TILE_W);
	/* the pen goes to the right only */
	for (osd_dir.s.line.i = 0u;
	     osd_dir.s.line.i < osd_dir.s.line.n && tx.x < (int16_t)(OSD_TEXT_TILE_W + PX_PER_BYTE);
	     osd_dir.s.line.i++) {
		osd_tr.at = osd_glyph + osd_glyph_at[osd_dir.s.line.letters[osd_dir.s.line.i]];
		osd_rd.text = osd_tr.at[OSD_GLYPH_AT_COLS];
		letter();
		if ((osd_rd.text & OSD_GLYPH_HALF) != 0u)
			tx.x++;
	}
	if ((osd_rd.orient & OSD_ORIENT_QUARTER) != 0u) {
		put_turned();
		return;
	}
	put_tile();
}
