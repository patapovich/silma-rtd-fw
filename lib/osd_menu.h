/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Menu state machine over logical key events (spec/keys/README.md "Menu states"). Pure: pages come
 * from data (spec/osd/menu.tsv, spec/menu/values.tsv), the output is what changed (page, selected
 * row, one value with its range, edit state) for the caller to redraw; no drawing, no hardware.
 * The page tables are generated (tools/gen_keys.py): tests/host/menu_pages.h for the host tests,
 * build/board/<board>/menu_cfg.c for the firmware menu svc/svc_menu.c (code bank 4).
 */
#ifndef SILMA_LIB_OSD_MENU_H
#define SILMA_LIB_OSD_MENU_H

#include "port/compiler.h"
#include "board_wiring.h"    /* BOARD_HDMI2 */
#include "lib/audio_image.h" /* SILMA_AUDIO_OUT */
#include "lib/input_image.h" /* SILMA_VGA_IN */
#include "lib/records.h"     /* bool, E_* */

/* row kinds (interface codes) */
#define MENU_ROW_LINE   0u /* read-only line, never selected */
#define MENU_ROW_NUMBER 1u /* number from min to max, changed by its step; stops at the ends */
#define MENU_ROW_ENUM \
	2u /* choice index 0 .. max (min 0, one choice per event); wraps but MENU_AMOUNT */
#define MENU_ROW_PAGE 3u /* opens the page of member page */
#define MENU_ROW_EXIT 4u /* no value: OK or RIGHT closes the menu */
/*
 * an action asked twice (spec/keys/README.md "Confirm row"): value 0 = idle, 1 = asked; OK
 * or RIGHT steps it 0 -> 1 (asks) and 1 -> 0 (the action: the consumer acts on the change to 0);
 * any other key on it, leaving it and every close put it back to 0 without a change record
 */
#define MENU_ROW_CONFIRM 5u
/*
 * no value: OK or RIGHT goes one page back, as KEV_BACK (on the first page: closes the
 * menu)
 */
#define MENU_ROW_BACK 6u
/*
 * an action that says what became of it (spec/keys/README.md "Action row"), in the images
 * with the analog input: value 0 = nothing, 1 = it runs, above = how it ended, set by the caller.
 * OK or RIGHT makes the value 1 unless it is, the consumer begins it; no key takes it back
 */
#define MENU_ROW_ACTION  7u
#define MENU_ACTION_RUNS 1u

/*
 * limits of the state. Value slots: one byte each; 33 = the 29 value rows of the menu
 * pages (Silma 3, Picture 6, White balance 8, Source 1, Menu 5, Status lights 3, System 3) and, on
 * a board with a frame memory, Motion start, Turn picture, VRR and AMD VRR (spec/osd/menu_mem.tsv);
 * the DP builds have the input select instead (spec/osd/menu_dp.tsv). 36 = those 29, the input
 * select, Volume, the rows HDR, VRR and AMD VRR and the two of the page Sound in the images that
 * have them (spec/osd/menu_audio.tsv). 34 = the 33 and the input select, on a board with a second
 * HDMI connector (spec/osd/menu_hdmi2.tsv). Back stack depth: 4 pages (the first page and three
 * levels below it); the host test refuses page links that go deeper (tests/host/osd_menu_check.h).
 * Pages: at most 16 (one bit each in that check). The images with the analog input have six more
 * for its page (spec/osd/menu_vga.tsv).
 */
#if SILMA_VGA_IN
#define MENU_SLOTS_VGA 6u
#else
#define MENU_SLOTS_VGA 0u
#endif
#if SILMA_AUDIO_OUT
#define MENU_SLOTS (36u + MENU_SLOTS_VGA)
#elif BOARD_HDMI2 || SILMA_VGA_IN
#define MENU_SLOTS (34u + MENU_SLOTS_VGA)
#else
#define MENU_SLOTS 33u
#endif
/* see above */
#define MENU_DEPTH_MAX 4u
#define MENU_PAGES_MAX 16u
/* no row selected (a page without selectable rows); a page has fewer rows than this */
#define MENU_NO_ROW U8_MAX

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
 * it or redraw its value, else hide it; in MENU_ST_QUICK old_val of struct menu_change always holds
 * the quick row's value before the step (MENU_CH_VALUE too when the value changed)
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
	uint8_t flags; /* MENU_PIC_ITEM, MENU_AT_PRESS, MENU_AMOUNT */
};

/* struct menu_row flags (interface codes) */
/* the value changes the picture: changed on the compact card */
#define MENU_PIC_ITEM (1u << 0u)
/* the new value is in force at the OK that ends the change, not at each step (osd_menu_pending())
 */
#define MENU_AT_PRESS (1u << 1u)
/* choices of an amount: UP = more and a stop at both ends, as a number */
#define MENU_AMOUNT (1u << 2u)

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
	uint8_t old_val; /* MENU_CH_VALUE / MENU_CH_QUICK: value before (now: osd_menu_value()) */
};

bool osd_menu_row_ok(const struct menu_row CODE *d, uint8_t count);
uint8_t osd_menu_begin(const struct menu_page CODE *pages, uint8_t count);
uint8_t osd_menu_set_quick(const struct menu_row CODE *row);
uint8_t osd_menu_set_value(uint8_t slot, uint8_t v);
uint8_t osd_menu_value(uint8_t slot);
uint8_t osd_menu_state(void);
bool osd_menu_compact(void);
uint8_t osd_menu_pending(void);
uint8_t osd_menu_open_page(void);
uint8_t osd_menu_page(void);
uint8_t osd_menu_row(void);
uint8_t osd_menu_depth(void);
uint8_t osd_menu_step(uint8_t ev);
uint8_t osd_menu_tick(uint16_t now_ms, uint16_t idle_ms);
void osd_menu_change(struct menu_change XDATA *out);
#if (defined(SILMA_FRAMEMEM) && SILMA_FRAMEMEM) || SILMA_VGA_IN
void osd_menu_stand_in(uint8_t page);
#endif

#endif /* SILMA_LIB_OSD_MENU_H */
