// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Menu state machine: the per-state rules of spec/keys/README.md "Menu states" over logical events.
 * Pure; host test tests/host/test_osd_menu.c (every page with every key set of
 * spec/keys/keysets.tsv).
 */
#include "lib/osd_menu.h"
#include "lib/key_event.h"
#include "lib/key_timing.h"

static struct {
	const struct menu_page CODE *pages;
	const struct menu_row CODE *quick; /* row of the quick adjust (0: none) */
	uint8_t count;
	uint8_t state;                     /* MENU_ST_* */
	uint8_t page;                      /* page shown */
	uint8_t row;                       /* selected row, MENU_NO_ROW: none */
	uint8_t depth;                     /* pages on the back stack */
	uint8_t back_page[MENU_DEPTH_MAX]; /* back stack: page under the shown one */
	uint8_t back_row[MENU_DEPTH_MAX];  /* and the row that was selected there */
	struct menu_change ch;             /* what the last step changed */
	bool compact_on;                   /* EDIT state shown as the compact card */
	bool held_steps;                   /* the last press moved the row or stepped a value */
	uint8_t reps;     /* repeats used since that press (stops at MENU_ACCEL_REPS) */
	bool ev_seen;     /* an event came since the last osd_menu_tick() */
	uint16_t last_ms; /* caller time of the last event seen by osd_menu_tick() */
	/* the change of a MENU_AT_PRESS row: the value in force, val is not; else PEND_NONE */
	uint8_t undo;
	/* nonzero: the menu closed by itself, at last_ms; page, row and back stack are as then */
	uint8_t resume;
} PDATA mn;

/* value per slot; not in mn: the PDATA page is full in DEBUG */
static uint8_t XDATA menu_val[MENU_SLOTS];

#define PEND_NONE 0xFFu /* above every choice (a row with MENU_AT_PRESS is an enum) */

/*
 * the repeat of a held key that reaches KEY_ACCEL_AFTER_MS since its press: repeats come at
 * KEY_REPEAT_DELAY_MS, then every KEY_REPEAT_PERIOD_MS (lib/key_event), so repeat n (from 1) is
 * at DELAY + (n - 1) x PERIOD and the first at or past AFTER is ceil((AFTER - DELAY) / PERIOD) + 1
 * [accel_after, repeat_delay, repeat_period of spec/keys/timing.tsv]; a stalled sampler
 * only delays it
 */
#define MENU_ACCEL_REPS                                                                \
	((KEY_ACCEL_AFTER_MS - KEY_REPEAT_DELAY_MS + 2u * KEY_REPEAT_PERIOD_MS - 1u) / \
	 KEY_REPEAT_PERIOD_MS)
STATIC_ASSERT(KEY_ACCEL_AFTER_MS >= KEY_REPEAT_DELAY_MS, "acceleration after the first repeat");
STATIC_ASSERT(MENU_ACCEL_REPS <= U8_MAX, "repeat count in a byte");

/* the row r of the shown page */
static const struct menu_row CODE *menu_row_at(uint8_t r)
{
	return &mn.pages[mn.page].rows[r];
}

static bool menu_has_value(const struct menu_row CODE *d)
{
	if (d->kind == MENU_ROW_NUMBER || d->kind == MENU_ROW_ENUM)
		return true;
	return false;
}

/* an action row (MENU_ROW_ACTION): only the images with the analog input have one */
#define IS_ACTION(k) (SILMA_VGA_IN && (k) == MENU_ROW_ACTION)

static bool menu_selectable(const struct menu_row CODE *d)
{
	if (d->kind == MENU_ROW_LINE || d->disabled)
		return false;
	return true;
}

/**
 * osd_menu_row_ok() - a row is valid data: slot in range, a range that a step can walk, a page
 * that exists
 * @d: row
 * @count: pages in the set
 *
 * Context: main.
 * Return: true when it is.
 */
bool osd_menu_row_ok(const struct menu_row CODE *d, uint8_t count)
{
	if (menu_has_value(d) && d->slot >= MENU_SLOTS)
		return false;
	if (d->kind == MENU_ROW_CONFIRM && (d->slot >= MENU_SLOTS || d->max != 1u))
		return false;
	if (IS_ACTION(d->kind) && (d->slot >= MENU_SLOTS || d->max <= MENU_ACTION_RUNS))
		return false;
	if (d->kind == MENU_ROW_NUMBER && (d->step == 0u || d->min > d->max))
		return false;
	if (d->kind == MENU_ROW_PAGE && d->page >= count)
		return false;
	return true;
}

/**
 * osd_menu_begin() - start closed with a set of pages
 * @pages: pages; page 0 is the first page the menu opens on
 * @count: pages in the set (at most MENU_PAGES_MAX)
 *
 * Every value slot starts at 0; the caller sets the live values with osd_menu_set_value().
 *
 * Context: main.
 * The pages are constant data: the host test checks every row and the page links
 * (tests/host/osd_menu_check.h), this call does not, so its time does not grow with the pages.
 *
 * Return: E_OK, or E_ARG for no pages or too many pages.
 */
uint8_t osd_menu_begin(const struct menu_page CODE *pages, uint8_t count)
{
	uint8_t r;

	mn.pages = 0;
	mn.quick = 0;
	mn.count = 0u;
	mn.state = MENU_ST_CLOSED;
	mn.page = 0u;
	mn.row = MENU_NO_ROW;
	mn.depth = 0u;
	mn.ch.bits = 0u;
	mn.compact_on = false;
	mn.held_steps = false;
	mn.reps = 0u;
	mn.undo = PEND_NONE;
	mn.resume = 0u;
	for (r = 0u; r < MENU_SLOTS; r++)
		menu_val[r] = 0u;
	if (!pages || !count || count > MENU_PAGES_MAX)
		return E_ARG;
	mn.pages = pages;
	mn.count = count;
	return E_OK;
}

/**
 * osd_menu_set_quick() - the number row that UP / DOWN of the closed menu change at once
 * @row: a number row of the page data (Brightness, spec/keys/README.md "Quick adjust"), or null
 *      for none
 *
 * Call it after osd_menu_begin() (which clears it). Without a quick row the closed UP / DOWN do
 * nothing.
 *
 * Context: main.
 * Return: E_OK, or E_ARG for a row that is not a valid number row, or before osd_menu_begin().
 */
uint8_t osd_menu_set_quick(const struct menu_row CODE *row)
{
	mn.quick = 0;
	if (!row)
		return E_OK;
	if (!mn.pages || row->kind != MENU_ROW_NUMBER || row->disabled ||
	    !osd_menu_row_ok(row, mn.count))
		return E_ARG;
	mn.quick = row;
	return E_OK;
}

/**
 * osd_menu_set_value() - set the live value of a slot (a setting changed elsewhere, or at start)
 * @slot: value slot of the row
 * @v: value (number: in the row's range; enum: choice index)
 *
 * The slot has no range of its own: a value outside the row's range is brought into it by the
 * next change of the row (osd_menu_step()). In the change of a MENU_AT_PRESS row of that slot the
 * value shown stays and @v is the one in force, which comes back when the change is left.
 *
 * Context: main.
 * Return: E_OK, or E_ARG for a slot outside MENU_SLOTS.
 */
uint8_t osd_menu_set_value(uint8_t slot, uint8_t v)
{
	if (slot >= MENU_SLOTS)
		return E_ARG;
	if (mn.undo != PEND_NONE && menu_row_at(mn.row)->slot == slot)
		mn.undo = v;
	else
		menu_val[slot] = v;
	return E_OK;
}

/**
 * osd_menu_value() - value of a slot
 * @slot: value slot (below MENU_SLOTS)
 *
 * A getter without an E_* code: callers take slots from the generated page tables only.
 *
 * Context: main.
 * Return: the value (0 for a slot outside MENU_SLOTS).
 */
uint8_t osd_menu_value(uint8_t slot)
{
	if (slot >= MENU_SLOTS)
		return 0u;
	return menu_val[slot];
}

/**
 * osd_menu_state() - menu state
 *
 * Context: main.
 * Return: MENU_ST_CLOSED, MENU_ST_LIST, MENU_ST_EDIT or MENU_ST_QUICK.
 */
uint8_t osd_menu_state(void)
{
	return mn.state;
}

/**
 * osd_menu_compact() - the edit is shown as the compact card
 *
 * Context: main.
 * Return: true in the EDIT state of a MENU_PIC_ITEM row.
 */
bool osd_menu_compact(void)
{
	return mn.compact_on;
}

/**
 * osd_menu_pending() - the value of the selected row is shown and not in force yet
 *
 * Context: main.
 * Return: nonzero in the change of a MENU_AT_PRESS row: a MENU_CH_VALUE there is for the drawer
 * alone. The OK that ends the change gives the record for the consumer.
 */
uint8_t osd_menu_pending(void)
{
	return mn.undo != PEND_NONE ? 1u : 0u;
}

/**
 * osd_menu_open_page() - the page the closed menu opens on at the next OK or MENU
 *
 * Context: main.
 * Return: the first page, or the page the menu closed on by itself less than KEY_RESUME_MS ago.
 */
uint8_t osd_menu_open_page(void)
{
	return mn.resume != 0u ? mn.page : 0u;
}

/**
 * osd_menu_page() - page shown (valid while the menu is open)
 *
 * Context: main.
 * Return: page index.
 */
uint8_t osd_menu_page(void)
{
	return mn.page;
}

/**
 * osd_menu_row() - selected row of the shown page
 *
 * Context: main.
 * Return: row index, or MENU_NO_ROW when the page has no selectable row.
 */
uint8_t osd_menu_row(void)
{
	return mn.row;
}

/**
 * osd_menu_depth() - pages on the back stack (0 = the first page) of the open menu
 *
 * Context: main.
 * Return: depth.
 */
uint8_t osd_menu_depth(void)
{
	return mn.depth;
}

/* next selectable row from the selected one in direction up (previous) or down, wrapping */
static uint8_t menu_next_row(bool up)
{
	uint8_t n = mn.pages[mn.page].count;
	uint8_t r = mn.row;
	uint8_t i;

	if (r == MENU_NO_ROW)
		r = up ? 0u : (uint8_t)(n - 1u);
	for (i = 0u; i < n; i++) {
		if (up)
			r = r ? (uint8_t)(r - 1u) : (uint8_t)(n - 1u);
		else
			r = (uint8_t)(r + 1u) < n ? (uint8_t)(r + 1u) : 0u;
		if (menu_selectable(menu_row_at(r)))
			return r;
	}
	return MENU_NO_ROW;
}

static void menu_show(uint8_t page, uint8_t row)
{
	mn.page = page;
	mn.row = row;
	if (row == MENU_NO_ROW)
		mn.row = menu_next_row(false);
	mn.ch.bits |= MENU_CH_PAGE;
}

/* the compact card ends: the full page with the same row (MENU_CH_COMPACT tells the caller) */
static void menu_compact_end(void)
{
	if (!mn.compact_on)
		return;
	mn.compact_on = false;
	mn.ch.bits |= MENU_CH_COMPACT;
}

/* a value edit starts: on the compact card for a picture row (USER Amendment 15) */
static void menu_edit_begin(const struct menu_row CODE *d)
{
	mn.state = MENU_ST_EDIT;
	mn.ch.bits |= MENU_CH_EDIT;
	if ((d->flags & MENU_AT_PRESS) != 0u)
		mn.undo = menu_val[d->slot];
	if ((d->flags & MENU_PIC_ITEM) != 0u) {
		mn.compact_on = true;
		mn.ch.bits |= MENU_CH_COMPACT;
	}
}

/* a change left without its OK: the value in force is the row's again, without a value record */
static void menu_undo(void)
{
	if (mn.undo == PEND_NONE)
		return;
	menu_val[menu_row_at(mn.row)->slot] = mn.undo;
	mn.undo = PEND_NONE;
}

static void menu_close_all(void)
{
	menu_undo();
	menu_compact_end();
	mn.state = MENU_ST_CLOSED;
	mn.ch.bits |= MENU_CH_CLOSE;
}

/* open the page of a page row; the back stack keeps the page and row under it */
static void menu_open_page(uint8_t page)
{
	/* no page set has links deeper than the stack (host test): never true, kept as a guard */
	if (mn.depth >= MENU_DEPTH_MAX)
		return;
	mn.back_page[mn.depth] = mn.page;
	mn.back_row[mn.depth] = mn.row;
	mn.depth++;
	menu_show(page, MENU_NO_ROW);
}

/* back one page; on the first page: close */
static void menu_back(void)
{
	if (!mn.depth) {
		menu_close_all();
		return;
	}
	mn.depth--;
	menu_show(mn.back_page[mn.depth], mn.back_row[mn.depth]);
}

/*
 * one step of the selected row's value; a number stops at its ends, so does an amount
 * (MENU_AMOUNT: less light never goes on to the most), another enum wraps. A number outside
 * the row's range (osd_menu_set_value()) is first brought to the nearest end. An enum value above
 * the last choice is a name that is only shown (spec/osd/menu.tsv, a choice in brackets): it stands
 * after the last choice, so a step down goes to that one and a step up to the first.
 */
static void menu_change_value(const struct menu_row CODE *d, bool up)
{
	uint8_t v = menu_val[d->slot];

	mn.held_steps = true;
	if (d->kind == MENU_ROW_NUMBER) {
		uint8_t lo = d->min;
		uint8_t step = d->step;

		if (v < lo)
			v = lo;
		else if (v > d->max)
			v = d->max;
		/* fast steps of a held key (README rule 6); gen_keys keeps them in a byte */
		if (mn.reps >= MENU_ACCEL_REPS && d->accel > 1u)
			step = (uint8_t)(step * d->accel);
		if (up && v < d->max)
			v = (uint8_t)(d->max - v) < step ? d->max : (uint8_t)(v + step);
		else if (!up && v > lo)
			v = (uint8_t)(v - lo) < step ? lo : (uint8_t)(v - step);
	} else if ((d->flags & MENU_AMOUNT) != 0u && v == (up ? d->max : 0u)) {
		return;
	} else if (up) {
		v = v >= d->max ? 0u : (uint8_t)(v + 1u);
	} else {
		v = v != 0u && v <= d->max ? (uint8_t)(v - 1u) : d->max;
	}
	mn.ch.old_val = menu_val[d->slot];
	if (v == menu_val[d->slot])
		return;
	mn.ch.bits |= MENU_CH_VALUE;
	menu_val[d->slot] = v;
}

/* LIST state: ev on the selected row */
static void menu_list_event(uint8_t ev)
{
	const struct menu_row CODE *d = 0;
	uint8_t kind = MENU_ROW_LINE; /* no row selected: no row's action */

	if (mn.row != MENU_NO_ROW) {
		d = menu_row_at(mn.row);
		kind = d->kind;
	}
	/* a confirm row asked once and left (any key but OK / RIGHT): idle, no change record */
	if (kind == MENU_ROW_CONFIRM && ev != KEV_OK && ev != KEV_RIGHT)
		menu_val[d->slot] = 0u;
	if (ev == KEV_MENU || ev == KEV_CLOSE ||
	    (kind == MENU_ROW_EXIT && (ev == KEV_OK || ev == KEV_RIGHT))) {
		/* the Exit row: from any page (spec/keys/README.md "Exit row") */
		menu_close_all();
	} else if (ev == KEV_BACK || (kind == MENU_ROW_BACK && (ev == KEV_OK || ev == KEV_RIGHT))) {
		menu_back();
	} else if (ev == KEV_UP || ev == KEV_DOWN) {
		mn.held_steps = true;
		if (ev == KEV_UP) /* constant bool arguments: no bit temporary (IRAM) */
			mn.row = menu_next_row(true);
		else
			mn.row = menu_next_row(false);
		if (mn.row != mn.ch.old_row)
			mn.ch.bits |= MENU_CH_ROW;
	} else if (kind == MENU_ROW_PAGE && (ev == KEV_OK || ev == KEV_RIGHT)) {
		menu_open_page(d->page);
	} else if (kind == MENU_ROW_CONFIRM && (ev == KEV_OK || ev == KEV_RIGHT)) {
		/*
		 * asked -> idle is the action (max 1: the enum step wraps); two presses, never the
		 * repeat of one held key
		 */
		menu_change_value(d, true);
		mn.held_steps = false;
	} else if (IS_ACTION(kind) && (ev == KEV_OK || ev == KEV_RIGHT)) {
		mn.ch.old_val = menu_val[d->slot];
		if (mn.ch.old_val != MENU_ACTION_RUNS) {
			menu_val[d->slot] = MENU_ACTION_RUNS;
			mn.ch.bits |= MENU_CH_VALUE;
		}
	} else if ((kind == MENU_ROW_NUMBER || kind == MENU_ROW_ENUM) && ev == KEV_OK) {
		menu_edit_begin(d);
	} else if ((kind == MENU_ROW_NUMBER || kind == MENU_ROW_ENUM) &&
		   (ev == KEV_LEFT || ev == KEV_RIGHT)) {
		/* a picture value stepped from the list edits on the compact card too */
		if ((d->flags & MENU_PIC_ITEM) != 0u)
			menu_edit_begin(d);
		if (ev == KEV_RIGHT)
			menu_change_value(d, true);
		else
			menu_change_value(d, false);
	} else if (ev == KEV_LEFT) {
		menu_back();
	}
}

/*
 * EDIT state: value steps, leave with OK or BACK. UP and RIGHT give more of a number; in a list of
 * choices DOWN goes to the next one as the rows of the page do, and RIGHT too.
 */
static void menu_edit_event(uint8_t ev)
{
	const struct menu_row CODE *d = menu_row_at(mn.row);

	if (ev == KEV_MENU || ev == KEV_CLOSE) {
		menu_close_all();
		return;
	}
	if (ev == KEV_OK || ev == KEV_BACK) {
		if (ev == KEV_OK && mn.undo != PEND_NONE) {
			/* the change is in force now: the record of the whole change */
			mn.ch.old_val = mn.undo;
			if (menu_val[d->slot] != mn.undo)
				mn.ch.bits |= MENU_CH_VALUE;
			mn.undo = PEND_NONE;
		}
		menu_undo();
		mn.state = MENU_ST_LIST;
		mn.ch.bits |= MENU_CH_EDIT;
		menu_compact_end();
		return;
	}
	if (d->kind == MENU_ROW_ENUM && (d->flags & MENU_AMOUNT) == 0u) {
		if (ev == KEV_UP)
			ev = KEV_LEFT;
		else if (ev == KEV_DOWN)
			ev = KEV_RIGHT;
	}
	if (ev == KEV_UP || ev == KEV_RIGHT)
		menu_change_value(d, true);
	else if (ev == KEV_DOWN || ev == KEV_LEFT)
		menu_change_value(d, false);
}

/* the first page, or where the menu closed by itself (spec/keys/README.md "Idle close") */
static void menu_to_page(void)
{
	mn.state = MENU_ST_LIST;
	if (mn.resume != 0u) {
		menu_show(mn.page, mn.row);
	} else {
		mn.depth = 0u;
		menu_show(0u, MENU_NO_ROW);
	}
	mn.resume = 0u;
	mn.ch.bits |= MENU_CH_OPEN;
}

/*
 * CLOSED and QUICK states (spec/keys/README.md "Quick adjust", USER Amendment 8): UP / DOWN step
 * the quick row at once and show the quick card; MENU / OK open the menu (the card goes); BACK
 * hides the card; LEFT / RIGHT do nothing (every key set has UP / DOWN, so the quick keys
 * are the same on every board).
 */
static void menu_closed_event(uint8_t ev)
{
	if (ev == KEV_MENU || ev == KEV_OK) {
		if (mn.state == MENU_ST_QUICK)
			mn.ch.bits |= MENU_CH_QUICK;
		menu_to_page();
	} else if (mn.quick && (ev == KEV_UP || ev == KEV_DOWN)) {
		mn.state = MENU_ST_QUICK;
		mn.ch.bits |= MENU_CH_QUICK;
		menu_change_value(mn.quick, ev == KEV_UP);
	} else if (mn.state == MENU_ST_QUICK && ev == KEV_BACK) {
		mn.state = MENU_ST_CLOSED;
		mn.ch.bits |= MENU_CH_QUICK;
	}
}

/**
 * osd_menu_step() - apply one logical event
 * @ev: KEV_* from lib/key_event (KEV_POWER and KEV_NONE are never used here), KEV_REPEAT set on
 *      the repeats of a held key
 *
 * A repeat is used only when the press of the held key moved the row or stepped a value (
 * spec/keys/README.md "Press kinds"): a held key opens, leaves or closes once, so a held RIGHT
 * that opened a page does not then step the first value there.
 *
 * The rules per state are those of spec/keys/README.md "Menu states". osd_menu_change() then gives
 * the page, the rows and, for a value change, the one row's old and new value with its range, so
 * the caller redraws only what changed.
 *
 * Context: main.
 * Return: MENU_CH_* bits of what changed (0: the event changed nothing).
 */
uint8_t osd_menu_step(uint8_t ev)
{
	uint8_t rep = ev & KEV_REPEAT; /* not a bool: no bit temporary (IRAM) */

	ev &= KEV_EVENT_MASK;
	mn.ev_seen = true;
	mn.ch.bits = 0u;
	mn.ch.old_row = mn.row;
	mn.ch.page = mn.page;
	mn.ch.row = mn.row;
	if (!mn.pages || (rep && !mn.held_steps))
		return 0u;
	if (!rep) {
		mn.held_steps = false;
		mn.reps = 0u;
	} else if (mn.reps < MENU_ACCEL_REPS) {
		mn.reps++;
	}
	if (mn.state == MENU_ST_CLOSED || mn.state == MENU_ST_QUICK)
		menu_closed_event(ev);
	else if (mn.state == MENU_ST_LIST)
		menu_list_event(ev);
	else
		menu_edit_event(ev);
	mn.ch.page = mn.page;
	mn.ch.row = mn.row;
	return mn.ch.bits;
}

/**
 * osd_menu_change() - what the last osd_menu_step() changed
 * @out: copy of the change record (struct menu_change)
 *
 * Context: main.
 */
void osd_menu_change(struct menu_change XDATA *out)
{
	/* field by field: a struct copy links SDCC's generic-pointer memcpy (gate_image) */
	out->bits = mn.ch.bits;
	out->page = mn.ch.page;
	out->old_row = mn.ch.old_row;
	out->row = mn.ch.row;
	out->old_val = mn.ch.old_val;
}

#if (defined(SILMA_FRAMEMEM) && SILMA_FRAMEMEM) || SILMA_VGA_IN
/**
 * osd_menu_stand_in() - the page that the last osd_menu_step() opened is this one instead
 * @page: a page of the set that has the first row of the other one first, or is that other one
 *        (tools/osd_design.py STAND_INS); the last row of both is Back. In an image with the
 *        analog input a page with rows of its own (OPENS_FOR)
 *
 * The selected row stays; a row the page does not have becomes its last one. On a page with rows of
 * its own it is the first one.
 *
 * Context: main.
 */
void osd_menu_stand_in(uint8_t page)
{
	if (SILMA_VGA_IN && mn.page != page)
		menu_show(page, MENU_NO_ROW);
	mn.page = page;
	if (mn.row >= mn.pages[page].count)
		mn.row = (uint8_t)(mn.pages[page].count - 1u);
	mn.ch.page = mn.page;
	mn.ch.row = mn.row;
}
#endif

/**
 * osd_menu_tick() - close the open menu after the idle time, hide the quick card after its time
 * @now_ms: the caller's millisecond clock (16 bits, wraps; differences only)
 * @idle_ms: the idle time of the open menu, 0 = it does not close by itself
 *
 * Call it at every key sample. The first tick after an event (osd_menu_step(), used or not) takes
 * its time as the last event time; the menu closes when @idle_ms pass with no event
 * (spec/keys/README.md "Idle close"). Editing ends with it and
 * keeps the value. The clock is the caller's, so the step stays a pure function of its inputs; a
 * gap between ticks longer than the 16-bit clock range is the caller's fault. The quick card hides
 * the same way after KEY_QUICK_HIDE_MS (timing.tsv quick_hide).
 *
 * Context: main.
 *
 * The compact card (osd_menu_compact()) goes with the menu (MENU_CH_CLOSE | MENU_CH_COMPACT). A
 * menu closed so opens on the same page and row for KEY_RESUME_MS (timing.tsv resume), counted from
 * the close or from a later push of the quick card.
 *
 * Return: MENU_CH_CLOSE when the menu closed now, MENU_CH_QUICK when the quick card hid now
 * (osd_menu_change() then tells it), else 0.
 */
uint8_t osd_menu_tick(uint16_t now_ms, uint16_t idle_ms)
{
	if (mn.state == MENU_ST_CLOSED && (uint16_t)(now_ms - mn.last_ms) >= KEY_RESUME_MS)
		mn.resume = 0u;
	if (mn.ev_seen || (mn.state == MENU_ST_CLOSED && mn.resume == 0u)) {
		mn.ev_seen = false;
		mn.last_ms = now_ms;
		return 0u;
	}
	if (mn.state == MENU_ST_CLOSED)
		return 0u;
	if (mn.state == MENU_ST_QUICK)
		idle_ms = KEY_QUICK_HIDE_MS;
	if (idle_ms == 0u || (uint16_t)(now_ms - mn.last_ms) < idle_ms)
		return 0u;
	mn.ch.bits = 0u;
	mn.ch.old_row = mn.row;
	if (mn.state == MENU_ST_QUICK) {
		mn.state = MENU_ST_CLOSED;
		mn.ch.bits |= MENU_CH_QUICK;
		return mn.ch.bits;
	}
	if (mn.state == MENU_ST_EDIT)
		menu_edit_event(KEV_MENU);
	else
		menu_list_event(KEV_MENU); /* closes as MENU does: an asked confirm row too */
	mn.resume = 1u;
	mn.last_ms = now_ms;
	mn.ch.page = mn.page;
	mn.ch.row = mn.row;
	return mn.ch.bits;
}
