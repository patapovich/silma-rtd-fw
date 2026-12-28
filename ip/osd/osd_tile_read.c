// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The reader of the OSD tile stream in code bank 2, the OSD data bank (docs/banking.md "Bank 2"),
 * the 180 turn of a tile that uses its bit-reverse table, and the cells of a range item's value
 * (osd_value_cells: a number item's cells composed from its glyphs in the stream)
 * and the colours of a row's look. MOVC
 * reads the mapped bank, so the bank 2 tile bytes can be read only by code running in bank 2:
 * callers reach this function through the bank trampoline, which maps bank 2 for the call and maps
 * the caller's bank back. It copies into XDATA, from where the bank 1 upload step unpacks the zero
 * runs into the OSD SRAM port.
 */

#include "ip/osd/osd_bar.h"
#include "ip/osd/osd_tables.h"
#include "ip/osd/osd_tiles.h"

uint8_t osd_tile_read(uint16_t off, uint8_t XDATA *dst, uint8_t n) BANKED
{
	uint8_t k;

	if (off >= OSD_TILE_PACKED_BYTES)
		return 0;
	if (n > OSD_TILE_PACKED_BYTES - off)
		n = (uint8_t)(OSD_TILE_PACKED_BYTES - off);
	for (k = 0; k < n; k++)
		dst[k] = osd_tile_stream[off + k];
	return n;
}

void osd_tile_turn(void) BANKED
{
	uint8_t XDATA *lo;
	uint8_t XDATA *hi;
	uint8_t c;
	uint8_t n;
	uint8_t b;

	/*
	 * 180 degrees: plane chunk c (sub-glyph q, plane k) and chunk c ^ OSD_TILE_TURN_XOR
	 * (sub-glyph 3 - q, plane k) trade places, each with its bytes in reverse order and each
	 * byte bit-reversed (the chunk's pixel string reversed) [from pack_tile_2bit order,
	 *]
	 */
	for (c = 0u; c < OSD_TILE_CHUNKS; c++) {
		if ((uint8_t)(c ^ OSD_TILE_TURN_XOR) < c)
			continue;
		lo = osd_rd.tile + (uint16_t)c * OSD_TILE_CHUNK_BYTES;
		hi = osd_rd.tile + (uint16_t)(c ^ OSD_TILE_TURN_XOR) * OSD_TILE_CHUNK_BYTES +
		     OSD_TILE_CHUNK_BYTES - 1u;
		for (n = 0u; n < OSD_TILE_CHUNK_BYTES; n++) {
			b = osd_bit_rev[*lo];
			*lo = osd_bit_rev[*hi];
			*hi = b;
			lo++;
			hi--;
		}
	}
}

/*
 * The leaf helpers below call nothing, so SDCC overlays their spill temporaries (OSEG) instead of
 * keeping them in internal RAM for good (the debug image has a few bytes of it left).
 */

/* the digits of a value are decimal [the glyphs begin with the digits 0-9, GLYPH_DIGITS] */
#define DEC_BASE 10u

/* codes of the value cells, each with the bit that tells which role of two it has */
#define TWO_ROLES (OSD_PG_ROLE_TWO - OSD_PG_ROLE_VALUE) /* from its ink to the values' */

/*
 * L12: the working values of one call, in XDATA: as register variables SDCC spilled them into
 * internal RAM for good (sdcc-iram rule of the debug image)
 */
static struct {
	uint16_t at;   /* stream offset of the record's data (glyphs / cells block) */
	uint8_t n;     /* cells of the record */
	uint8_t track; /* track cells, 0 = digits alone (or an index record) */
	uint8_t ink;   /* ink number of the cells (osd_ink) */
} XDATA vc;

/* the cell word of cell byte @c in ink vc.ink at @w [gen_osd_page.py code_cell] */
static void cell_put(uint8_t XDATA *w, uint8_t c)
{
	const uint8_t CODE *p = osd_ink[vc.ink];

	if (c == OSD_PG_CELL_BLANK) {
		w[0] = 0u;
		w[1] = OSD_TEXT_TILE_W;
		w[2] = 0u;
		return;
	}
	if ((vc.ink & OSD_PG_ROLE_TWO) == OSD_PG_ROLE_TWO && (c & OSD_PG_CELL_VALUE) != 0u) {
		p = osd_ink[(uint8_t)(vc.ink - TWO_ROLES)];
		c &= (uint8_t)~OSD_PG_CELL_VALUE;
	}
	w[0] = p[0];
	w[1] = c;
	w[2] = p[1];
}

STATIC_ASSERT((OSD_PG_LOOK_INKS & OSD_PG_ROLE_TWO) == 0u && OSD_PG_ROLE_TWO < OSD_PG_LOOK_INKS,
	      "the low bits of an ink number are its role");

/*
 * @n cells in ink vc.ink from the cell bytes at vc.at to @dst; static: a BANKED function must not
 * end with a BANKED call (docs/banking.md, sdcc_banked_jump)
 */
static void codes_put(uint8_t XDATA *dst, uint8_t n)
{
	const uint8_t CODE *src = &osd_tile_stream[vc.at];

	while (n != 0u) {
		cell_put(dst, *src);
		dst += OSD_WORD_BYTES;
		src++;
		n--;
	}
}

void osd_cells(uint8_t XDATA *dst, uint16_t at, uint8_t n, uint8_t ink) BANKED
{
	vc.at = at;
	vc.ink = ink;
	codes_put(dst, n);
}

/*
 * vc.track cells of a track (two at least), from the glyphs at vc.at: the round ends filled by
 * @caps, the middles empty (the bar window covers them: ip/osd/osd_bar.c)
 */
static void track_cells(uint8_t XDATA *w, uint8_t caps)
{
	uint8_t n = vc.track;
	uint8_t g = (caps & OSD_BAR_CAP_L) != 0u ? OSD_PG_GLYPH_L1 : OSD_PG_GLYPH_L0;

	while (n != 0u) {
		if (n == 1u)
			g = (caps & OSD_BAR_CAP_R) != 0u ? OSD_PG_GLYPH_R1 : OSD_PG_GLYPH_R0;
		cell_put(w, osd_tile_stream[vc.at + g]);
		w += OSD_WORD_BYTES;
		g = OSD_PG_GLYPH_M0;
		n--;
	}
}

/*
 * @nd digit cells of value @v ending before @w, from the glyphs at vc.at: right-aligned, the
 * ones digit always, then the higher digits or blanks
 */
static void digit_cells(uint8_t XDATA *w, uint8_t nd, uint8_t v)
{
	uint8_t c = (uint8_t)(v % DEC_BASE);

	while (nd != 0u) {
		w -= OSD_WORD_BYTES;
		cell_put(w, osd_tile_stream[vc.at + c]);
		v /= DEC_BASE;
		c = OSD_PG_GLYPH_BLANK;
		if (v != 0u)
			c = (uint8_t)(v % DEC_BASE);
		nd--;
	}
}

void osd_value_cells(uint8_t XDATA *dst, const uint8_t XDATA *rec, uint8_t how, uint8_t idx) BANKED
{
	uint8_t k = (uint8_t)(idx * rec[OSD_PG_VAL_AT_STEP]);

	vc.at = U16(rec[OSD_PG_VAL_AT_DATA], rec[OSD_PG_VAL_AT_DATA + 1u]);
	vc.n = rec[OSD_PG_VAL_AT_CELLS];
	vc.track = rec[OSD_PG_VAL_AT_TRACK];
	vc.ink = (uint8_t)(how / OSD_BAR_LOOK * OSD_PG_LOOK_INKS + OSD_PG_ROLE_SLIDER);
	if (rec[OSD_PG_VAL_AT_SPAN] == 0u) {
		/* an index record: the cells of the value from its cells block */
		vc.at += (uint16_t)idx * vc.n;
		vc.ink += (uint8_t)(rec[OSD_PG_VAL_AT_ROLE] - OSD_PG_ROLE_SLIDER);
		if (vc.at <= OSD_TILE_PACKED_BYTES - vc.n)
			codes_put(dst, vc.n);
		return;
	}
	if (vc.at > OSD_TILE_PACKED_BYTES - OSD_PG_GLYPH_WORDS || vc.n <= vc.track)
		return;
	if (vc.track != 0u) /* else a number without a slider: digits alone */
		track_cells(dst, how);
	vc.ink -= OSD_PG_ROLE_SLIDER - OSD_PG_ROLE_VALUE;
	digit_cells(&dst[vc.n * OSD_WORD_BYTES], (uint8_t)(vc.n - vc.track),
		    (uint8_t)(rec[OSD_PG_VAL_AT_FIRST] + k));
}

void osd_row_runs(uint8_t XDATA *dst, uint16_t at, uint8_t n, uint8_t look) BANKED
{
	const uint8_t CODE *src = &osd_tile_stream[at];
	const uint8_t CODE *p;

	while (n != 0u) {
		p = osd_ink[(uint8_t)(look * OSD_PG_LOOK_INKS + src[OSD_PG_RUN_AT_ROLE])];
		dst[0] = src[OSD_PG_RUN_AT_WORD];
		dst[1] = src[OSD_PG_RUN_AT_WORD + 1u];
		dst[2] = src[OSD_PG_RUN_AT_COUNT];
		dst[3] = p[0];
		dst[4] = p[1];
		dst += OSD_RUN_OUT;
		src += OSD_PG_RUN_REC;
		n--;
	}
}
