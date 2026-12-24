/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Menu state machine over logical key events (spec/keys/README.md "Menu states"). Pure: pages come
 * from data (spec/osd/menu.tsv, spec/menu/values.tsv), the output is what changed (page, selected
 * row, one value with its range, edit state) for the caller to redraw; no drawing, no hardware.
 * The page tables are generated (tools/gen_keys.py): tests/host/menu_pages.h for the host tests,
 * board/<board>/menu_cfg.c for the firmware menu svc/svc_menu.c (code bank 1).
 */
#ifndef SILMA_LIB_OSD_MENU_H
#define SILMA_LIB_OSD_MENU_H

#include "port/compiler.h"
#include "lib/audio_image.h" /* SILMA_AUDIO_PAGE */
#include "lib/records.h"     /* bool, E_* */

/* row kinds (interface codes) */
#define MENU_ROW_LINE   0u /* read-only line, never selected */
#define MENU_ROW_NUMBER 1u /* number from min to max, changed by its step; stops at the ends */
#define MENU_ROW_ENUM   2u /* choice index 0 .. max (min 0, one choice per event); wraps */
#define MENU_ROW_PAGE   3u /* opens the page of member page */
#define MENU_ROW_EXIT   4u /* no value: OK or RIGHT closes the menu */
/*
 * an action asked twice (spec/keys/README.md "Confirm row"): value 0 = idle, 1 = asked; OK or
 * RIGHT steps it 0 -> 1 (asks) and 1 -> 0 (the action: the consumer acts on the change to 0);
 * any other key on it, leaving it and every close put it back to 0 without a change record
 */
#define MENU_ROW_CONFIRM 5u
/* no value: OK or RIGHT goes one page back, as KEV_BACK (on the first page: closes the menu) */
#define MENU_ROW_BACK 6u

/*
 * limits of the state. Value slots: one byte each; 19 = the 18 value rows of the menu
 * pages (Picture 5, LED 6, Menu 4, Settings 3) and the input select of the DP builds
 * (spec/osd/menu_dp.tsv), 21 = those 18 and the three of the page Audio in the images that have it
 * (spec/osd/menu_audio.tsv). Back
 * stack depth: 4 pages (the list of pages, a page and two levels below it); the host
 * test refuses page links that go deeper (tests/host/osd_menu_check.h). Pages: at most 16 (one bit
 * each in that check).
 */
#if SILMA_AUDIO_PAGE
#define MENU_SLOTS 21u
#else
#define MENU_SLOTS 19u
#endif
#define MENU_DEPTH_MAX 4u
#define MENU_PAGES_MAX 16u
/*
 * (spec/keys/README.md rule 7): OK steps an enum row of at most this many choices; a longer
 * one opens its edit state, where UP / DOWN step both ways. tools/osd_design.py reads it.
 */
#define MENU_CYCLE_MAX 5u
/* no row selected (a page without selectable rows); a page has fewer rows than this */
#define MENU_NO_ROW U8_MAX
/* no value slot (osd_menu_set_compact: no "Picture edit" setting, edit in place) */
#define MENU_NO_SLOT U8_MAX

/* osd_menu_step change bits (interface codes); 0 = the event was not used */
#define MENU_CH_OPEN  (1u << 0u) /* the menu opened (draw the whole card) */
#define MENU_CH_CLOSE (1u << 1u) /* the menu closed */
#define MENU_CH_PAGE  (1u << 2u) /* another page (draw the whole page) */
#define MENU_CH_ROW   (1u << 3u) /* another selected row on the same page (old and new row) */
/* one value changed (that row's value only: struct menu_change) */
#define MENU_CH_VALUE (1u << 4u)
#define MENU_CH_EDIT  (1u << 5u) /* editing started or ended (the selected row's look) */
/*
 * the quick card (closed menu, UP / DOWN quick brightness): osd_menu_state() MENU_ST_QUICK = show
 * it or redraw its value, else hide it; in MENU_ST_QUICK the value fields of struct menu_change
 * always hold the quick row's value and range (MENU_CH_VALUE too when the value changed)
 */
#define MENU_CH_QUICK (1u << 6u)
/*
 * the compact card of a picture item (USER Amendment 15, spec/keys/README.md "Compact edit")
 * came or went: osd_menu_compact() true = show the selected row alone at the quick card place,
 * false = the full page again with the same row selected (or, with MENU_CH_CLOSE, nothing)
 */
#define MENU_CH_COMPACT (1u << 7u)

/* menu states (interface codes) */
#define MENU_ST_CLOSED 0u
#define MENU_ST_LIST   1u
#define MENU_ST_EDIT   2u
#define MENU_ST_QUICK \
	3u /* menu closed, the quick card shows (spec/keys/README.md "Quick adjust") */

struct menu_row {
	uint8_t kind; /* MENU_ROW_* */
	uint8_t slot; /* value slot of a number or enum row (osd_menu_value()) */
	uint8_t min;  /* number: lowest value */
	uint8_t max;  /* number: highest value; enum: last choice index */
	uint8_t step; /* number: change per event (enum: 1) */
	/*
	 * number: steps per repeat once its key is held KEY_ACCEL_AFTER_MS (spec/keys/README.md
	 * rule 6); 0 or 1 = one step per repeat
	 */
	uint8_t accel;
	uint8_t page;  /* page row: index of the page it opens */
	bool disabled; /* shown, never selected or changed */
	/* the value changes the picture: its edit is the compact card (osd_menu_set_compact()) */
	uint8_t pic_item; /* MENU_PIC_* */
};

/* struct menu_row pic_item (interface codes); 0 = the value does not change the picture */
#define MENU_PIC_ITEM 1u /* edited on the compact card while "Picture edit" is Compact */
#define MENU_PIC_CARD 2u /* always there: the page draws no value-edit state of the row */

struct menu_page {
	const struct menu_row CODE *rows;
	uint8_t count;
};

/* what the last osd_menu_step() changed, for a minimal redraw */
struct menu_change {
	uint8_t bits;    /* MENU_CH_* */
	uint8_t page;    /* page shown */
	uint8_t old_row; /* MENU_CH_ROW: row selected before */
	uint8_t row;     /* selected row (MENU_NO_ROW: none) */
	uint8_t old_val; /* MENU_CH_VALUE / MENU_CH_QUICK: value before */
	uint8_t val;     /* MENU_CH_VALUE / MENU_CH_QUICK: value now */
	uint8_t min;     /* MENU_CH_VALUE / MENU_CH_QUICK: range of the row (slider) */
	uint8_t max;
	uint8_t step;
};

bool osd_menu_row_ok(const struct menu_row CODE *d, uint8_t count);
uint8_t osd_menu_begin(const struct menu_page CODE *pages, uint8_t count);
uint8_t osd_menu_set_quick(const struct menu_row CODE *row);
uint8_t osd_menu_set_compact(uint8_t slot);
uint8_t osd_menu_set_value(uint8_t slot, uint8_t v);
uint8_t osd_menu_value(uint8_t slot);
uint8_t osd_menu_state(void);
bool osd_menu_compact(void);
uint8_t osd_menu_page(void);
uint8_t osd_menu_row(void);
uint8_t osd_menu_depth(void);
uint8_t osd_menu_step(uint8_t ev);
uint8_t osd_menu_tick(uint16_t now_ms);
void osd_menu_change(struct menu_change XDATA *out);

#endif /* SILMA_LIB_OSD_MENU_H */
