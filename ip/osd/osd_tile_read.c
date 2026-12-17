// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The reader of the OSD tile stream in code bank 2, the OSD data bank (docs/banking.md "Bank 2"),
 * the 180 turn of a tile that uses its bit-reverse table, and the cells of a range item's value
 * (osd_value_cells: a number item's cells composed from its glyph words in the stream). MOVC
 * reads the mapped bank, so the bank 2 tile bytes can be read only by code running in bank 2:
 * callers reach this function through the bank trampoline, which maps bank 2 for the call and maps
 * the caller's bank back. It copies into XDATA, from where the bank 1 upload step unpacks the zero
 * runs into the OSD SRAM port.
 */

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

void osd_tile_turn(uint8_t XDATA *tile) BANKED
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
		lo = tile + (uint16_t)c * OSD_TILE_CHUNK_BYTES;
		hi = tile + (uint16_t)(c ^ OSD_TILE_TURN_XOR) * OSD_TILE_CHUNK_BYTES +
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
 * the fill position of value first + @k on a track of @steps fill steps: k x steps / span rounded
 * half up, (2 k steps + span) / (2 span) by subtraction (no library division)
 * [osd_design.py fill_pos; gen_osd_page.py value_rows keeps 2 span steps + span in 16 bits]
 */
static uint8_t fill_pos(uint8_t k, uint8_t steps, uint8_t span)
{
	uint16_t d = (uint16_t)span << 1;
	uint16_t x = (uint16_t)(((uint16_t)k * steps << 1) + span);
	uint8_t q = 0u;

	while (x >= d) {
		x -= d;
		q++;
	}
	return q;
}

/*
 * The leaf helpers below call nothing, so SDCC overlays their spill temporaries (OSEG) instead of
 * keeping them in internal RAM for good (the debug image has a few bytes of it left).
 */

/* the digits of a value are decimal [the glyph words hold the digits 0-9, GLYPH_DIGITS] */
#define DEC_BASE 10u

/* @n stream bytes from offset @at into @dst (inside the stream: the caller checked) */
static void stream_copy(uint8_t XDATA *dst, uint16_t at, uint8_t n)
{
	const uint8_t CODE *src = &osd_tile_stream[at];

	while (n != 0u) {
		*dst = *src;
		dst++;
		src++;
		n--;
	}
}

/*
 * @track cells of a track filled @q sub-steps, from the glyph words at @at: the left end, middles,
 * the right end (one cell: single), each with the fill left for it, at most SUB (= clamp(q - SUB
 * x i, 0, SUB))
 */
static void track_cells(uint8_t XDATA *w, uint16_t at, uint8_t track, uint8_t q)
{
	const uint8_t CODE *src;
	uint8_t p = OSD_PG_GLYPH_DIGITS + OSD_PG_SLIDER_L * (OSD_PG_SLIDER_SUB + 1u);
	uint8_t last = OSD_PG_GLYPH_DIGITS + OSD_PG_SLIDER_R * (OSD_PG_SLIDER_SUB + 1u);
	uint8_t v;

	if (track == 1u) {
		p = OSD_PG_GLYPH_DIGITS + OSD_PG_SLIDER_S * (OSD_PG_SLIDER_SUB + 1u);
		last = p;
	}
	while (track != 0u) {
		if (track == 1u)
			p = last;
		v = q;
		if (v > OSD_PG_SLIDER_SUB)
			v = OSD_PG_SLIDER_SUB;
		q -= v;
		src = &osd_tile_stream[at + (uint8_t)((uint8_t)(p + v) * OSD_WORD_BYTES)];
		w[0] = src[0];
		w[1] = src[1];
		w[2] = src[2];
		w += OSD_WORD_BYTES;
		p = OSD_PG_GLYPH_DIGITS + OSD_PG_SLIDER_M * (OSD_PG_SLIDER_SUB + 1u);
		track--;
	}
}

/*
 * @nd digit cells of value @v ending before @w, from the glyph words at @at: right-aligned, the
 * ones digit always, then the higher digits or blanks
 */
static void digit_cells(uint8_t XDATA *w, uint16_t at, uint8_t nd, uint8_t v)
{
	const uint8_t CODE *src;
	uint8_t c = (uint8_t)(v % DEC_BASE);

	while (nd != 0u) {
		w -= OSD_WORD_BYTES;
		src = &osd_tile_stream[at + (uint8_t)(c * OSD_WORD_BYTES)];
		w[0] = src[0];
		w[1] = src[1];
		w[2] = src[2];
		v /= DEC_BASE;
		c = OSD_PG_GLYPH_BLANK;
		if (v != 0u)
			c = (uint8_t)(v % DEC_BASE);
		nd--;
	}
}

/*
 * L12: the working values of one osd_value_cells() call, in XDATA: as register variables SDCC
 * spilled them into internal RAM for good (sdcc-iram rule of the debug image)
 */
static struct {
	uint16_t at;    /* stream offset of the record's data (glyph words / cells block) */
	uint16_t thumb; /* stream offset of the thumb table, then of the thumb position */
	uint8_t n;      /* cells of the record */
	uint8_t track;  /* track cells, 0 = an index record */
	uint8_t t;      /* thumb cells, 0 = list state */
	uint8_t g;      /* fill steps per track cell */
	uint8_t q;      /* fill position on that grid */
} XDATA vc;

void osd_value_cells(uint8_t XDATA *dst, const uint8_t XDATA *rec, uint16_t thumb,
		     uint8_t idx) BANKED
{
	uint8_t k = (uint8_t)(idx * rec[OSD_PG_VAL_AT_STEP]);

	vc.at = U16(rec[OSD_PG_VAL_AT_DATA], rec[OSD_PG_VAL_AT_DATA + 1u]);
	vc.n = rec[OSD_PG_VAL_AT_CELLS];
	vc.track = rec[OSD_PG_VAL_AT_TRACK];
	vc.thumb = thumb;
	vc.g = OSD_PG_SLIDER_SUB;
	vc.t = 0u;
	if (vc.track == 0u) {
		/* an index record: the cells of the value from its cells block */
		vc.n = (uint8_t)(vc.n * OSD_WORD_BYTES);
		vc.at += (uint16_t)idx * vc.n;
		if (vc.at <= OSD_TILE_PACKED_BYTES - vc.n)
			stream_copy(dst, vc.at, vc.n);
		return;
	}
	if (vc.at > OSD_TILE_PACKED_BYTES - OSD_PG_GLYPH_WORDS * OSD_WORD_BYTES || vc.n <= vc.track)
		return;
	if (vc.thumb != 0u && vc.thumb <= OSD_TILE_PACKED_BYTES - OSD_PG_THUMB_HEAD) {
		vc.t = osd_tile_stream[vc.thumb + OSD_PG_THUMB_AT_T];
		vc.g = osd_tile_stream[vc.thumb + OSD_PG_THUMB_AT_G];
		if (vc.g == 0u || vc.t > vc.track) {
			vc.t = 0u;
			vc.g = OSD_PG_SLIDER_SUB;
		}
	}
	vc.q = fill_pos(k, (uint8_t)(vc.track * vc.g), rec[OSD_PG_VAL_AT_SPAN]);
	if (vc.t != 0u)
		vc.thumb +=
			OSD_PG_THUMB_HEAD + (uint16_t)vc.q * (uint8_t)(1u + vc.t * OSD_WORD_BYTES);
	track_cells(dst, vc.at, vc.track, (uint8_t)(vc.q * (uint8_t)(OSD_PG_SLIDER_SUB / vc.g)));
	digit_cells(&dst[vc.n * OSD_WORD_BYTES], vc.at, (uint8_t)(vc.n - vc.track),
		    (uint8_t)(rec[OSD_PG_VAL_AT_FIRST] + k));
	/* value-edit state: the thumb position's cells over the track from its first cell */
	if (vc.t == 0u || vc.thumb > OSD_TILE_PACKED_BYTES - (uint8_t)(1u + vc.t * OSD_WORD_BYTES))
		return;
	vc.q = osd_tile_stream[vc.thumb];
	if (vc.q > (uint8_t)(vc.track - vc.t))
		return;
	stream_copy(&dst[vc.q * OSD_WORD_BYTES], vc.thumb + 1u, (uint8_t)(vc.t * OSD_WORD_BYTES));
}
