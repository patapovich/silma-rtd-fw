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
#include "ip/osd/osd_tiles.h"
#include "hal/reg.h"
#include "chip_fields.h"

#define PX_PER_BYTE 8u    /* pixels of one plane byte */
#define PX_SHIFT    3u    /* PX_PER_BYTE = 1 << PX_SHIFT */
#define NIBBLE      4u    /* bits of half a byte */
#define HI_NIBBLE   0xF0u /* NIBBLE bits each */
#define LO_NIBBLE   0x0Fu
#define WORD_ROWS   2u /* rows of a sub-glyph in one word */
#define HALVES      2u /* sub-glyphs beside and below each other, byte pairs of a turn */
#define TILE_COLS   (OSD_TEXT_TILE_W / PX_PER_BYTE)
#define PLANE_BYTES (TILE_COLS * OSD_TEXT_TILE_H)
#define HALF_ROWS   (OSD_TEXT_TILE_H / HALVES)

STATIC_ASSERT(PX_PER_BYTE == 1u << PX_SHIFT, "the shift of a pixel column to its byte");
STATIC_ASSERT(PLANE_BYTES + PLANE_BYTES == OSD_TILE_BYTES, "two bit planes fill one tile");
STATIC_ASSERT((PX_PER_BYTE + NIBBLE) * HALVES == OSD_TEXT_TILE_W,
	      "a sub-glyph is a byte and a half wide");

/*
 * L12: the tile being put together. No pointer goes in as an argument and no local lives over a
 * call: SDCC gives each of those XDATA bytes of its own, and the DEBUG DP image has none left
 */
static struct {
	uint8_t XDATA *to; /* the plane row the letter starts at, the row being written */
	uint16_t at;       /* in osd_glyph: the byte column of one plane */
	int16_t x;         /* first column of the letter, from the tile's first one */
	uint8_t rows;      /* bytes of a column */
	uint8_t mul;       /* its shift to the right as a factor, 0 = none */
	uint8_t base;      /* baseline row of the text's cell */
	uint8_t row;       /* first row of the letter in the tile */
	uint8_t cols;      /* byte columns left */
	int8_t c;          /* byte column of the tile it goes to, may be left of it */
} XDATA tx;

/* the high bytes of the products of a letter column with tx.mul: its pixels moved right */
static void or_high(void)
{
	const uint8_t CODE *src = &osd_glyph[tx.at];
	uint8_t XDATA *d = tx.to;
	uint8_t n = tx.rows;
	uint8_t v;

	do {
		v = *src;
		if (v != 0u)
			*d |= HI8((uint16_t)v * tx.mul);
		src++;
		d++;
	} while (--n != 0u);
}

/* the low bytes: the pixels that go over into the byte column to the right */
static void or_low(void)
{
	const uint8_t CODE *src = &osd_glyph[tx.at];
	uint8_t XDATA *d = tx.to;
	uint8_t n = tx.rows;
	uint8_t v;

	do {
		v = *src;
		if (v != 0u)
			*d |= (uint8_t)(v * tx.mul);
		src++;
		d++;
	} while (--n != 0u);
}

/* a byte column moved by no pixel */
static void or_plain(void)
{
	const uint8_t CODE *src = &osd_glyph[tx.at];
	uint8_t XDATA *d = tx.to;
	uint8_t n = tx.rows;

	do {
		*d |= *src;
		src++;
		d++;
	} while (--n != 0u);
}

/* one plane of the letter's byte column to column tx.c of the tile, tx.to = its row in column 0 */
static void put_col(void)
{
	if (tx.c < 0) {
		if (tx.c == -1 && tx.mul != 0u)
			or_low();
		return;
	}
	tx.to += (uint8_t)((uint8_t)tx.c * OSD_TEXT_TILE_H);
	if (tx.mul == 0u) {
		or_plain();
		return;
	}
	or_high();
	if (tx.c != (int8_t)(TILE_COLS - 1u)) {
		tx.to += OSD_TEXT_TILE_H;
		or_low();
	}
}

/* the letter at tx.at into the buffer, its first column at pixel tx.x of the tile (or left of it)
 */
static void letter(void)
{
	tx.cols = osd_glyph[tx.at + OSD_GLYPH_AT_COLS];
	tx.rows = osd_glyph[tx.at + OSD_GLYPH_AT_ROWS];
	tx.row = tx.base - osd_glyph[tx.at + OSD_GLYPH_AT_TOP];
	tx.at += OSD_GLYPH_HEAD;
	/* at least -(31 x OSD_TEXT_TILE_W + OSD_TEXT_LEAD) / 8 = -94: fits tx.c */
	tx.c = (int8_t)(tx.x >> PX_SHIFT);
	tx.mul = (uint8_t)((uint16_t)(UINT8_MAX + 1u) >> (LO8(tx.x) & (PX_PER_BYTE - 1u)));
	for (; tx.cols != 0u && tx.c < (int8_t)TILE_COLS; tx.cols--) {
		tx.to = osd_rd.tile + tx.row;
		put_col();
		tx.at += tx.rows;
		tx.to = osd_rd.tile + tx.row + PLANE_BYTES;
		put_col();
		tx.at += tx.rows;
		tx.c++;
	}
}

/* a plane of the buffer (at tx.to) turned by 180 degrees: its bytes in reverse order, each reversed
 */
static void turn_plane(void)
{
	uint8_t XDATA *lo = tx.to;
	uint8_t XDATA *hi = lo + (PLANE_BYTES - 1u);
	uint8_t n = PLANE_BYTES / HALVES; /* two bytes trade places */
	uint8_t v;

	do {
		v = osd_font_rev[*lo];
		*lo = osd_font_rev[*hi];
		*hi = v;
		lo++;
		hi--;
	} while (--n != 0u);
}

/*
 * one plane of a sub-glyph to the data port. A word holds two rows, a the upper one (row 0 of the
 * two), b the lower one: a << 12 | b, low byte first. The left sub-glyph is the whole byte column
 * at tx.to and the high half of the next one
 */
static void put_left(void)
{
	const uint8_t XDATA *q = tx.to;
	uint8_t n = HALF_ROWS / WORD_ROWS;
	uint8_t v;
	uint8_t w;

	do {
		v = q[1];
		w = q[OSD_TEXT_TILE_H + 1u];
		w = (uint8_t)(v << NIBBLE) | (uint8_t)(w >> NIBBLE);
		reg_fwr_rt(OSD_PORT_DATA_DATA, w);
		w = (q[OSD_TEXT_TILE_H] & HI_NIBBLE) | (uint8_t)(v >> NIBBLE);
		reg_fwr_rt(OSD_PORT_DATA_DATA, w);
		reg_fwr_rt(OSD_PORT_DATA_DATA, *q);
		q += WORD_ROWS;
	} while (--n != 0u);
}

/* the right sub-glyph: the low half of the byte column at tx.to and the whole next one */
static void put_right(void)
{
	const uint8_t XDATA *q = tx.to;
	uint8_t n = HALF_ROWS / WORD_ROWS;
	uint8_t v;
	uint8_t w;

	do {
		w = q[OSD_TEXT_TILE_H + 1u];
		reg_fwr_rt(OSD_PORT_DATA_DATA, w);
		v = q[OSD_TEXT_TILE_H];
		w = (uint8_t)(v << NIBBLE) | (q[1] & LO_NIBBLE);
		reg_fwr_rt(OSD_PORT_DATA_DATA, w);
		w = *q;
		w = (uint8_t)(w << NIBBLE) | (uint8_t)(v >> NIBBLE);
		reg_fwr_rt(OSD_PORT_DATA_DATA, w);
		q += WORD_ROWS;
	} while (--n != 0u);
}

/* a row of two sub-glyphs, tx.to = the buffer's first row of it */
static void put_cells(void)
{
	put_left();
	tx.to += PLANE_BYTES;
	put_left();
	tx.to -= PLANE_BYTES - OSD_TEXT_TILE_H;
	put_right();
	tx.to += PLANE_BYTES;
	put_right();
}

void osd_text_tile(bool turn) BANKED
{
	const uint8_t CODE *t;
	uint8_t XDATA *d = osd_rd.tile;
	uint8_t n = OSD_TILE_BYTES;

	do {
		*d = 0u;
		d++;
	} while (--n != 0u);
	if (osd_rd.text < OSD_TEXT_COUNT) {
		t = &osd_text[osd_text_at[osd_rd.text]];
		tx.base = t[OSD_TEXT_AT_BASE];
		n = t[OSD_TEXT_AT_COUNT];
		t += OSD_TEXT_HEAD;
		tx.x = -(int16_t)((uint16_t)osd_rd.piece * OSD_TEXT_TILE_W + OSD_TEXT_LEAD);
		for (; n != 0u; n--) {
			tx.x += t[OSD_TEXT_AT_DX];
			if (tx.x >= (int16_t)OSD_TEXT_TILE_W)
				break; /* the letters stand from left to right */
			tx.at = osd_glyph_at[t[OSD_TEXT_AT_GLYPH]];
			t += OSD_TEXT_REC;
			letter();
		}
	}
	tx.to = osd_rd.tile;
	if (turn) {
		turn_plane();
		tx.to += PLANE_BYTES;
		turn_plane();
		tx.to -= PLANE_BYTES;
	}
	put_cells();
	tx.to = osd_rd.tile + HALF_ROWS;
	put_cells();
}
