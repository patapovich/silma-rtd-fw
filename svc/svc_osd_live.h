/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The live values of the OSD info pages (spec/osd/STYLE.md "Info values"): the input values of a
 * refresh pass and the digit codes of each live row, for the OSD service (svc/svc_osd.c, bank 1),
 * which writes the rows through ip/osd. Code bank 2 (BANK2_SRCS) next to lib/info_calc and the
 * panel facts it reads; every entry BANKED; main context only.
 */
#ifndef SILMA_SVC_OSD_LIVE_H
#define SILMA_SVC_OSD_LIVE_H

#include "port/compiler.h"
#include "ip/osd/osd_tiles.h" /* OSD_PG_DIGIT_CELLS */

/* the value parts of a live pass, in pass order (svc_osd_live_part) */
enum osd_live_value_part {
	OSD_LV_VALUES, /* the refresh */
	OSD_LV_RATES,  /* line frequency and pixel clock; refused card: the range the image takes */
	OSD_LV_DELAY,  /* the scaler delay of the written frame-sync delay */
};

/*
 * the opened stream has row @row (an OSD_PG_ROW_* of an input variant): a constant, so the code of
 * a row the stream lacks (OSD_PG_ROW_ABSENT, tools/gen_osd_page.py input_name_defs) compiles to
 * nothing
 */
#define OSD_ROW_HAS(row) ((row) != OSD_PG_ROW_ABSENT)

/**
 * struct osd_live_row - one composed live row
 * @row: OSD_PG_ROW_* of the row
 * @blk: the row's block of last-written codes in the OSD service (one per live row of a page)
 * @choice: non-zero: a choice row (polarity, panel id, card delay, input, the refused card's
 *          range label), its value in @codes[0]
 * @n: digit codes in @codes; 0 when none differs from the codes last written (nothing to write)
 * @codes: the row's codes, one per span cell (osd_page_digits): the runs composed right-aligned
 */
struct osd_live_row {
	uint8_t row;
	uint8_t blk;
	uint8_t choice;
	uint8_t n;
	uint8_t codes[OSD_PG_DIGIT_CELLS];
};

/**
 * svc_osd_live_reset() - forget the codes last written: the next pass writes every digit cell (a
 * new page build)
 */
void svc_osd_live_reset(void) BANKED;

/**
 * svc_osd_live_begin() - start the live rows of a pass
 * @page: OSD_PG_PAGE_* of the shown page
 * @card_dly: non-zero: the signal card's delay row shows its digits (setting "Signal info: delay")
 * @bright: the Backlight value of the "Panel & system" page
 */
void svc_osd_live_begin(uint8_t page, uint8_t card_dly, uint16_t bright) BANKED;

/**
 * svc_osd_live_part() - one value part of the pass (enum osd_live_value_part, one 32-bit division
 * set per handler call)
 * @part: OSD_LV_*
 */
void svc_osd_live_part(uint8_t part) BANKED;

/**
 * svc_osd_live_row() - the next live row of the page: its digit rows, then its choice row(s)
 *
 * Return: the composed row, valid until the next call; NULL when the page has no further live row.
 */
const struct osd_live_row XDATA *svc_osd_live_row(void) BANKED;

#endif
