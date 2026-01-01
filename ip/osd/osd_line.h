/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef SILMA_IP_OSD_OSD_LINE_H
#define SILMA_IP_OSD_OSD_LINE_H

#include "ip/osd/osd_tiles.h"

/*
 * The bottom line of a menu page (spec/osd/STYLE.md "Bottom line"): a sentence about the row the
 * viewer rests on. A page comes without it: its cells draw nothing (tools/gen_osd_page.py
 * line_off). Then its text is put into the glyph slots of those cells while the page is on the
 * screen, and the cells take their colours in one vertical blank.
 */

/*
 * The state of the line, in the section entries of the page directory behind the first one: free
 * once the page program has played (a section list uses the first entry only). osd_page_move()
 * reads its place record over the letters: they are needed only while the tiles are made, and no
 * page moves then [the release DP image has no XDATA for it]
 */
struct osd_line {
	uint8_t letters[OSD_LINE_LETTERS]; /* of the text being made, as in osd_line_text */
	uint8_t n;                         /* their count */
	/* asked for by the player (osd_page_line) */
	uint8_t row;    /* menu row, with OSD_PG_ROW_COMPACT on its compact card */
	uint8_t choice; /* the choice it shows */
	uint8_t change; /* 1 = its value is being changed */
	/* the answer */
	uint8_t have;  /* the text in the glyph slots (LINE_CHANGE with the keys), 0 = none */
	uint8_t text;  /* the one being made */
	uint8_t tiles; /* cells of the line */
	uint8_t next;  /* the next one to make */
	uint8_t keys;  /* cells of the keys before the text */
	uint8_t i;     /* work: a place in letters */
	uint8_t work;  /* a byte of the cells in osd_line_put() */
	uint16_t word; /* SRAM word of the first cell */
};

union osd_dir {
	uint8_t b[OSD_PG_DIR_BYTES]; /* directory of the opened page program */
	struct {
		uint8_t used[OSD_PG_DIR_HEAD + OSD_PG_SEC_BYTES];
		struct osd_line line;
	} s;
};

/* ip/osd/osd.c */
extern union osd_dir XDATA osd_dir;

/* osd_line_pick() */
#define OSD_LINE_NONE 0u /* no text for the row, or no line on the page */
#define OSD_LINE_SAME 1u /* the glyph slots hold its text */
#define OSD_LINE_NEW  2u /* its text has to be made: osd_line_step */

/**
 * osd_line_pick() - the text for the row and state in osd_dir.s.line
 *
 * Return: OSD_LINE_*.
 */
uint8_t osd_line_pick(void) BANKED;

/**
 * osd_line_step() - make the next tile of the text osd_line_pick() called new
 *
 * On a shown page: the bytes go out slowly enough for the running engine (spec/osd/README.md "Lost
 * writes"). Overwrites osd_rd.
 *
 * Return: 1 when the whole text is there.
 */
uint8_t osd_line_step(void) BANKED;

/**
 * osd_line_put() - the cells of the line in their colours, or drawing nothing
 * @on: 1 = shown
 *
 * Three bytes a cell, for the vertical blank.
 */
void osd_line_put(uint8_t on) BANKED;

#endif /* SILMA_IP_OSD_OSD_LINE_H */
