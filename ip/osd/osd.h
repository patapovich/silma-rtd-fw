/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * OSD block (spec/osd/: ports, SRAM map, formats, write sets). The only writer of the OSD_*
 * registers and of the overlay enable bit of COLOR_OVERLAY_CTRL; passive: the owner (svc/svc_osd.c)
 * decides when. The verbs play generated page programs (ip/osd/osd_tiles.h, tools/gen_osd_page.py):
 * cell size, tile format, maps and windows come from there, so another panel, style or font needs
 * no change here. Code bank 1 (BANK1_SRCS) with its only caller svc/svc_osd.c: the
 * verbs are called directly, not BANKED (docs/banking.md; a BANKED verb as the last call of the
 * BANKED owner would make SDCC tail-jump through the library's banked jump, which the build's own
 * trampoline does not provide).
 */
#ifndef SILMA_IP_OSD_OSD_H
#define SILMA_IP_OSD_OSD_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */
#include "ip/osd/osd_tables.h"

/**
 * osd_setup() - put the block into its known off state
 *
 * Overlay mix off, data port parked, engine off, plain font path (decoder off). Keeps SRAM.
 * Context: before the first page (svc_osd build()), main context.
 */
void osd_setup(void);

/**
 * osd_origin() - set the OSD origin and the fixed controls of spec/osd/driver.tsv
 * @h: horizontal position in 4-pixel units (12 bits)
 * @v: vertical position in lines (11 bits)
 */
void osd_origin(uint16_t h, uint16_t v);

/**
 * osd_shift() - the lines the display timing stands lower than in the free run
 * @lines: the plan's dv_shift (lib/disp_plan.h), 0 in the free run and without scaling
 *
 * The OSD follows at once, a shown page too: call it with the display timing, over black. It holds
 * for every page placed later. Context: main context, display power group up.
 */
void osd_shift(uint8_t lines);

/**
 * osd_double() - double width and height, set while hidden
 * @on: true = double size
 */
void osd_double(bool on);

/**
 * osd_blend() - mix the OSD with the video at one global level
 * @level: the video's weight in 256ths, 0 = opaque OSD and the blend off
 * @what: OSD_BLEND_CARD = only the windows with the record blend bit (the panel colour; text
 * opaque), OSD_BLEND_WHOLE = the whole OSD, text too (fades)
 *
 * Registers only (no SRAM): any time, also while shown.
 */
void osd_blend(uint8_t level, uint8_t what);
#define OSD_BLEND_CARD  0u /* osd_blend what, = OSD_WLEVEL w 0 */
#define OSD_BLEND_WHOLE 1u /* osd_blend what, = OSD_WLEVEL w 1 */

/**
 * osd_engine() - OSD engine on or off
 * @on: true = on; the owner waits OSD_ENGINE_WAIT_MS before osd_visible(true)
 */
void osd_engine(bool on);

/**
 * osd_engine_runs() - whether the engine is on
 *
 * Return: nonzero while it is.
 */
uint8_t osd_engine_runs(void);

/**
 * osd_visible() - overlay mix of the OSD plane on or off; off keeps SRAM and settings
 * @on: true = shown
 */
void osd_visible(bool on);

/* panel orientations of the page programs, in the order of the generator (tools/gen_osd_page.py) */
enum osd_orient {
	OSD_ORIENT_0,
	OSD_ORIENT_90,
	OSD_ORIENT_180,
	OSD_ORIENT_270,
	OSD_ORIENT_COUNT,
};

/* the bit of enum osd_orient set at 90 / 270 (the quarter turns of the font library) */
#define OSD_ORIENT_QUARTER 0x01u

/**
 * osd_page_open() - start the generated page program of a page and orientation (code bank 2)
 * @page: OSD_PG_PAGE_* of ip/osd/osd_tiles.h
 * @orient: enum osd_orient
 *
 * Reads the program's directory and starts its first section. Then call osd_page_step() until
 * it returns true, then osd_page_place(); nothing else may use the data port in between.
 * Return: E_OK, or E_ARG for a page or orientation the stream does not hold.
 */
uint8_t osd_page_open(uint8_t page, uint8_t orient);

/**
 * osd_page_step() - play the next part of the page program (one handler budget)
 *
 * Unpacks the zero-run sections into their sinks (SRAM, window control, colour table, corner
 * profile registers), about OSD_PG_STEP_BYTES bytes per call.
 * Return: true when every section is written.
 */
bool osd_page_step(void);

/**
 * osd_page_place() - SRAM bases, cell mode, orientation, origin and size of the opened program
 */
void osd_page_place(void);

/**
 * osd_page_shut() - hide the text, the pill and the bars of the shown page, its card stays
 *
 * The first row command and the row total of the turned map become 0, the windows behind the card
 * off: under 0.3 ms, for the vertical blank. Until osd_page_unshut() the next page can load, take
 * its values and its row with the overlay on: no window record, no position and no first row
 * command reaches the chip.
 */
void osd_page_shut(void);

/**
 * osd_page_unhide() - osd_page_shut() holds no longer, for a page that opens with the overlay off
 *
 * Its program writes every window, the card too: it can be another card than the one that stayed.
 */
void osd_page_unhide(void);

/**
 * osd_page_is_shut() - whether only the card of the page is shown
 *
 * Return: 1 between osd_page_shut() and osd_page_unshut(), else 0.
 */
uint8_t osd_page_is_shut(void);

/**
 * osd_page_ready() - all of a page that comes but the writes that show it
 * @page: the page of the last osd_page_open(), all of its steps played
 *
 * At any time of a frame, nothing on the screen changes (spec/osd/driver.tsv ready_us): the pill
 * and the bars go to their places, still off, and what osd_page_unshut() writes is read. A value or
 * a list after it takes that back, the next call does it again. osd_page_move() must follow a call
 * that did something: the place is read with it.
 * Return: 1 when it did something, 0 when all was ready or the page is not shut.
 */
uint8_t osd_page_ready(uint8_t page);

/**
 * osd_page_unshut() - the loaded page whole, at its place: its card, pill, bars and text
 *
 * After osd_page_ready() and osd_page_move(), else nothing happens. For the vertical blank: writes
 * only (spec/osd/driver.tsv unshut_us).
 */
void osd_page_unshut(void);

/**
 * osd_page_press() - the pill of the opened page in the colour of a pressed row, or as at rest
 * @on: 1 = pressed
 *
 * One byte of its window record. Nothing without a pill (a page in a changed state, a hidden text)
 * or while the page program or a list plays.
 */
void osd_page_press(uint8_t on);

/**
 * osd_page_move() - move the opened, placed page to another preset of spec/osd/STYLE.md "Position"
 * @preset: 0..OSD_PG_PLACES - 1 (top-left, top, top-right, left, centre, right, bottom-left,
 *          bottom, bottom-right, viewer-relative)
 *
 * Position registers only (the page's place record: a 9-byte preset map + 3 h and 3 v origins):
 * any time after osd_page_place(), also while shown; tiles, map and windows stay.
 *
 * Return: E_OK, or E_ARG (preset out of range, no page opened).
 */
uint8_t osd_page_move(uint8_t preset);

/**
 * osd_cell_mode() - cell size of the whole OSD
 * @big: true = 24 x 36 cells, false = 12 x 18
 */
void osd_cell_mode(bool big);

/**
 * osd_orientation() - rotation registers for a page program of @orient
 * @orient: enum osd_orient; 90 / 270 walk the grid map turned by the chip's map remap (row
 *          total = the opened page's row commands), 0 and 180 draw unturned (the generator
 *          laid out the 180 page, the player turned its tiles); after osd_page_open()
 */
void osd_orientation(uint8_t orient);

/**
 * osd_font_turn() - start the turn of the whole font library
 * @back: 0 = to the orientation's direction: after the tile upload of the page (once per upload),
 *        or after a list with tile uploads following a turn back; nonzero = back upright: after
 *        such a turn ended, map turn and remap off (a list with tile uploads may follow)
 *
 * Only at 90 / 270 (the caller's check; at 0 / 180 it would turn the library too, and only the
 * next upload brings it back upright), with the engine on and the overlay off.
 * Poll osd_font_turn_busy() once per frame until 0.
 */
void osd_font_turn(uint8_t back);

/**
 * osd_font_turn_busy() - the font library turn of osd_font_turn() still runs
 *
 * Return: nonzero while the hardware has not cleared the turn bit.
 */
uint8_t osd_font_turn_busy(void);

#define OSD_SRAM_RD_WORDS 4u /* 12 bytes + sequence = one 13-byte debug burst */
#define OSD_SRAM_RD_SEQ   (OSD_SRAM_RD_WORDS * OSD_WORD_BYTES)
/* the read mode in bits 15:14 of the word argument of osd_sram_read() */
#define OSD_SRAM_RD_MODE_SHIFT   6u      /* bits 7:6 of the high byte */
#define OSD_SRAM_RD_WORD_MASK    0x3FFFu /* SRAM words 0..10239 fit 14 bits */
#define OSD_SRAM_RD_MODE_T1      0u
#define OSD_SRAM_RD_MODE_T3      1u
#define OSD_SRAM_RD_MODE_STOPPED 2u
/* debug read-back of OSD SRAM words (OF-OSD-READBACK): bytes 0-11, then a sequence byte */
extern uint8_t XDATA osd_sram_rd[OSD_SRAM_RD_SEQ + 1u];

/**
 * osd_sram_read() - debug: read OSD_SRAM_RD_WORDS SRAM words from @word into osd_sram_rd
 * @word: first SRAM word
 */
void osd_sram_read(uint16_t word);

#define OSD_WPTR_WINCTRL   0x8000u /* pointer bit 15 = window-control space */
#define OSD_DBG_POKE_PTR   0u
#define OSD_DBG_POKE_STAGE 1u
#define OSD_DBG_POKE_REG   3u /* OSD_WREG - OSD_WPTR */
#define OSD_DBG_POKE_LUT   4u /* OSD_WLUT - OSD_WPTR */
#define OSD_DBG_POKE_LEVEL 5u /* OSD_WLEVEL - OSD_WPTR */

/**
 * osd_dbg_poke() - debug: OSD SRAM / window-control pokes of the bench format tests
 * @op: 0 = pointer @a:@b, 1 = stage bytes 0 and 1 = @a, @b, 2 = write the word (staged, @a) @b
 * times, 3 = register 0x3A00 + @a = @b (rotation 0x3A0B, 0x3A3E-0x3A41, window offset 0x3A32,
 * corner profiles, blend 0x3A08-0x3A0A only), 4 = colour entry @a = the staged bytes and @b, 5 =
 * osd_blend() at level @a, @b = 0 the blend-bit windows, 1 the whole OSD (level sweep)
 * @a: first argument byte
 * @b: second argument byte
 */
void osd_dbg_poke(uint8_t op, uint8_t a, uint8_t b);

/**
 * osd_cells_write() - rewrite map cells at run time (slider fill, numbers)
 * @map_word: SRAM word of the first cell (from the generated page)
 * @cells: generated cell words, OSD_WORD_BYTES bytes each, in XDATA
 * @n: number of cells
 */
void osd_cells_write(uint16_t map_word, const uint8_t XDATA *cells, uint8_t n);

/**
 * osd_page_value() - show another value of a range item of the opened page (slider + number)
 * @row: menu row number of the item (title = 0, spec/osd/menu.tsv order)
 * @value: the value in the item's unit, on its step grid (spec/menu/values.tsv)
 *
 * Writes through osd_cells_write() only the map cells whose words differ between the value shown
 * and @value (the digit cells of tools/osd_design.py value_change()); no tile upload. The slider's
 * fill end moves there in the next osd_page_bars() calls. Uses the upload
 * buffers: call it only after osd_page_place(), never during the upload steps.
 * Return: E_OK, E_ORDER while a page program still plays, or E_ARG for a row without a value table
 * entry or a value off the grid.
 */
uint8_t osd_page_value(uint8_t row, uint8_t value);

/**
 * osd_page_line() - the text of the bottom line for the state the page is in
 *
 * The row the page shows selected, or the one whose value is changed at the choice it shows
 * (ip/osd/osd_line.h). No OSD write; overwrites the tile buffer.
 * Return: OSD_LINE_NONE (no line; also while something plays), OSD_LINE_SAME (its text is in the
 * glyph slots) or OSD_LINE_NEW: osd_line_step() makes it, call after call.
 */
uint8_t osd_page_line(void);

/**
 * osd_page_choice() - the choice of the loaded row the pages show from now on
 * @choice: index of its name (menu.tsv order), OSD_PG_LOAD_COUNT and up = no change
 *
 * The list page has glyph slots for one name of the row OSD_PG_LOAD_ROW (spec/osd/README.md
 * "Loaded names"): every page program, and the list that ends a value-edit state or a compact card,
 * loads the name of this choice in its last steps. The choice is kept over osd_page_open(). The
 * row's compact card has every name: osd_page_value() of the row draws the choice there, and does
 * nothing on the list page. No OSD write here.
 * Return: 1 when the opened page shows another name and nothing that plays loads the new one: the
 * owner builds the page again; else 0.
 */
uint8_t osd_page_choice(uint8_t choice);

/**
 * osd_page_bars() - move the slider fill ends of the opened page towards their values
 * @n: ease steps (the owner: one per OSD_PG_GLIDE_MS since the last call), OSD_PAGE_BARS_JUMP =
 *     all the way, 0 = only ask
 *
 * osd_page_value() shows the number at once and leaves the fill end (and the value-edit handle)
 * where it is; the owner calls this after each display enable stop while the page is shown, and
 * with OSD_PAGE_BARS_JUMP while it is hidden. Window words and at most two map cells per bar, so
 * the frame after the write shows one whole step. Nothing while a page program plays (its end
 * draws the bars at their values).
 * Return: nonzero while a fill end is not at its value.
 */
uint8_t osd_page_bars(uint8_t n);
#define OSD_PAGE_BARS_JUMP 0xFFu /* = OSD_BARS_JUMP of ip/osd/osd_bar.h */

/**
 * osd_page_digits() - show the digit codes of a live row of the opened page (info refresh)
 * @row: menu row number of the live row (OSD_PG_ROW_*)
 * @codes: one code per span cell of the row, OSD_PG_SPAN_* of them (lib/info_calc info_digits:
 *         0..9, INFO_DIGIT_BLANK, INFO_DIGIT_DASH; + OSD_PG_DIGIT_DOT: the same with a dot; from
 *         OSD_PG_DIGIT_STRIP: the row's text strip cells, OSD_PG_STRIP_*)
 *
 * Writes the map word of every span cell of the row from the page's digit table (map writes
 * only, no tile upload; at 180 the table lists the turned page's words). Context: main context.
 *
 * Return: E_OK; E_ORDER while a program plays; E_ARG when the page has no such live row, too
 * many cells or a code above the table.
 */
uint8_t osd_page_digits(uint8_t row, const uint8_t XDATA *codes);

/**
 * osd_page_edit() - put a row of the opened page into its change state or back
 * @row: menu row number of the item (as osd_page_value)
 * @on: true = change state (the other rows step back, no pill, the hint line of a change, the
 *      handle of the row's slider), false = the list page again with the row selected before
 * Any row with a value record, whichever row is selected; row | OSD_PG_ROW_COMPACT = its compact
 * card. Starts the generated section list of the state change (tiles and cells of the hint line; a
 * card: its cells and windows), after it the rows draw themselves in their looks, one per step;
 * call osd_page_step() until it returns true, no osd_page_place(). The hidden row of a two-height
 * card has a record too: @on = the short card (its windows; its place record, so call
 * osd_page_move() after the list played), false = the card as built. A request for the state shown
 * does nothing, also off for a row that is not in value-edit state. osd_page_value() works in both
 * states once the state change has played (E_ORDER while it plays). A section list that does not
 * read whole leaves the page as it was and refuses every later state change (E_ORDER) until
 * osd_page_open(). Return: E_OK, E_ORDER while a page program still plays, another row is in
 * value-edit state or after a broken list, E_ARG for a row without a change state or a list that
 * does not read whole.
 */
uint8_t osd_page_edit(uint8_t row, bool on);

/**
 * osd_page_edit_ask() - would osd_page_edit() take this request now
 * @row: as osd_page_edit()
 * @on: as osd_page_edit()
 *
 * The checks of osd_page_edit() without its writes: the owner asks first and plays the state
 * change later, at a time of its choosing (svc_osd's fade-through: the list plays while the
 * overlay is off). Reads the row's edit record (the shared buffer), writes no OSD memory.
 * Return: E_OK when osd_page_edit() would take it (a state change, or the state shown, which
 * plays nothing), else the E_ORDER / E_ARG it would return before its list read.
 */
uint8_t osd_page_edit_ask(uint8_t row, bool on);

/**
 * osd_page_select() - show another menu row of the opened page selected (the menu cursor)
 * @row: menu row number of the item (as osd_page_value)
 *
 * Draws the row left and the row entered in their new looks: the colour bytes of their glyph cells,
 * the cells of their value records, the bars, and the pill (spec/osd/README.md "Select records").
 * The page opens with the row its program builds selected. Only in the list state, after
 * osd_page_place(). Return: E_OK (also for the row shown), E_ORDER while a page program plays or an
 * edit state is up, E_ARG for a row or page without a select record.
 */
uint8_t osd_page_select(uint8_t row);

/**
 * osd_page_select_prep() - make a cursor move ready, first part: nothing written to the OSD
 * @row: menu row number of the item (as osd_page_select)
 *
 * osd_page_select() in three calls, so the owner can write the move in one go after a display
 * enable stop (spec/osd/README.md "Cursor move"): this one finds both select records and makes
 * the value cells of the old and the new row in their look after the move, in the tile buffer;
 * osd_page_select_lists() adds their other cells and the pill; osd_page_select_put() writes
 * it all. From this call to the put, the page counts the new row as selected and every other verb
 * that uses the tile buffer (osd_page_value, osd_page_digits, osd_page_edit, osd_page_edit_ask,
 * osd_page_select, osd_page_select_prep) answers E_ORDER; osd_page_open() drops the move.
 * Return: E_OK with a move made ready, or E_OK with none for the row shown
 * (osd_page_selected() == @row); E_ORDER and E_ARG as osd_page_select(), E_ORDER also while a
 * move is made ready.
 */
uint8_t osd_page_select_prep(uint8_t row);

/**
 * osd_page_select_lists() - make a cursor move ready, second part: nothing written to the OSD
 *
 * Reads the lists of glyph cells of both rows outside their value records, and the pill's corners,
 * into the tile buffer.
 * Return: E_OK; E_ORDER without osd_page_select_prep() before.
 */
uint8_t osd_page_select_lists(void);

/**
 * osd_page_select_put() - write the cursor move made ready: the pill, then both rows
 *
 * Port writes only from the tile buffer and one stream read of each row's word addresses, so it
 * takes a small part of a frame (spec/osd/driver.tsv select_put_us). Nothing without a move whose
 * lists were read.
 */
void osd_page_select_put(void);

/**
 * osd_page_selected() - the menu row the page counts as selected (a move made ready included)
 *
 * Return: the row, OSD_PG_SELECT_NONE for a page without a select table.
 */
uint8_t osd_page_selected(void);

/**
 * osd_page_err() - did the program played last (osd_page_open or osd_page_edit) write all of it
 *
 * Return: E_OK, or E_ARG when the player refused a section (unknown sink, colour table start past
 * the last entry, register target outside OSD_PG_REGS_FIRST .. + OSD_PG_REGS_BYTES): a corrupt
 * stream, that section wrote nothing. Read it after osd_page_step() returned true.
 */
uint8_t osd_page_err(void);

#endif /* SILMA_IP_OSD_OSD_H */
