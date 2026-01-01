/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The slider bars of the opened page (spec/osd/STYLE.md "Sliders"): the fill of each range item's
 * track is a window over the characters, one pixel fine, and the item in value-edit state has a
 * handle window at its fill end. Used by ip/osd/osd.c only. Code bank 5 (DEBUG without DP: bank 6);
 * it reads the bar records of the page stream through osd_tile_read. Every function is BANKED. Main
 * context only.
 */
#ifndef SILMA_IP_OSD_OSD_BAR_H
#define SILMA_IP_OSD_OSD_BAR_H

#include "port/compiler.h"

/* the filled round ends of a track (osd_value_cells @how) [interface codes] */
#define OSD_BAR_CAP_L 0x01u
#define OSD_BAR_CAP_R 0x02u
/* osd_value_cells @how: the row's look OSD_PG_LOOK_* times this [above the caps] */
#define OSD_BAR_LOOK 0x04u

/* osd_bars_step @n: every fill end at its value at once [above any step count] */
#define OSD_BARS_JUMP 0xFFu
/* osd_bars_draw @edit: no row is edited [above every row, without OSD_PG_ROW_COMPACT] */
#define OSD_BARS_LIST 0x7Fu

/**
 * osd_bars_open() - the bars of an opened page program, at the menu values it draws
 * @values: stream offset of its value table, 0 = none
 * @sel: menu row it draws selected
 *
 * Writes nothing: the program holds the bar windows of its own menu values.
 */
void osd_bars_open(uint16_t values, uint8_t sel) BANKED;

/**
 * osd_bar_to() - a new value of a range item: its fill end moves there from the next step on
 * @row: menu row number; a row without a bar does nothing
 * @idx: value index
 */
void osd_bar_to(uint8_t row, uint8_t idx) BANKED;

/**
 * osd_bar_caps() - which round ends of a row's track are filled at the fill end shown now
 * @row: menu row number
 *
 * Return: OSD_BAR_CAP_* bits, 0 for a row without a bar.
 */
uint8_t osd_bar_caps(uint8_t row) BANKED;

/**
 * osd_bars_step() - move every fill end towards its value and draw it there
 * @n: ease steps, each 1 / OSD_PG_GLIDE_DIV of the way left and at least a pixel; OSD_BARS_JUMP;
 *     0 = only ask
 *
 * Writes two window words per moved bar (and handle) and, when a round end fills or empties, its
 * two map cells: call it right after a display enable stop while the page is shown.
 * Return: nonzero while a fill end is not at its value.
 */
uint8_t osd_bars_step(uint8_t n) BANKED;

/**
 * osd_bars_draw() - draw every bar whole, as the page state shows it
 * @sel: menu row shown selected
 * @edit: row in value-edit state (its bar has the handle), row | OSD_PG_ROW_COMPACT (only that
 *        row's bar shows, in the card's own box K0 / K1), or OSD_BARS_LIST: the list state
 */
void osd_bars_draw(uint8_t sel, uint8_t edit) BANKED;

/**
 * osd_bars_select_prep() - make the bar colours of a cursor move ready, no port write
 * @sel: menu row selected after the move
 */
void osd_bars_select_prep(uint8_t sel) BANKED;

/**
 * osd_bars_select_put() - write them: the last word of the window of each bar whose look changes
 *
 * Right after a display enable stop, with the cells of the move. Boxes and round ends stay: no bar
 * moves between the two calls (osd_page_bars()).
 */
void osd_bars_select_put(void) BANKED;

/**
 * osd_bar_shows() - the window of bar @i, for osd_page_unshut()
 * @i: the bar, 0 .. OSD_PG_BARS - 1
 *
 * Return: the window of its fill, 0 when the page has no such bar or no fill shows.
 */
uint8_t osd_bar_shows(uint8_t i) BANKED;

/**
 * osd_windows_blend() - the last byte of the records of the pill, bar and handle windows
 * @on: OSD_PG_WIN_ON, OSD_PG_WIN_ON_BLEND while the whole OSD fades (a window without the blend bit
 *      stays opaque under every level), or 0: these windows stay off until the next call
 * @pill: nonzero when the page state shows the pill; else its window is left as the page program or
 *        the state list wrote it, off: the byte holds the enable bit too (spec/osd/README.md
 *        "Window corners and blending")
 */
void osd_windows_blend(uint8_t on, uint8_t pill) BANKED;

#endif /* SILMA_IP_OSD_OSD_BAR_H */
