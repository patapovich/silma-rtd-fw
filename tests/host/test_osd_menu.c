// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/osd_menu driven through lib/key_event with every key set of
 * spec/keys/keysets.tsv (physical key samples -> logical events -> menu): every page of
 * spec/osd/menu.tsv, every selectable row both ways, every editable value up and down with its
 * change record, no disabled row selected or changed, back out to closed from every depth, value
 * repeat at the repeat rate with every set (numbers and an enum across its wrap), a held key on a
 * page row or a page without values acting once, back one page from a page of values, number ends
 * and enum wrap, values out of range, a page without selectable rows, bad page sets (slots, page
 * links, depth and cycles), and one scripted task list that every key set finishes the same way.
 */
#include <stdio.h>
#include <string.h>

#include "lib/key_event.h"
#include "lib/key_timing.h"
#include "lib/osd_menu.h"
#include "tests/host/key_sets.h"
#include "tests/host/menu_pages.h"
#include "tests/host/expect.h"
#include "tests/host/osd_menu_check.h"

#define EXPECT_EQ(a, b)                                                                      \
	do {                                                                                 \
		unsigned long got_ = (unsigned long)(a);                                     \
		unsigned long want_ = (unsigned long)(b);                                    \
		EXPECT(got_ == want_, "[%s] %s = %lu, want %lu", ks->name, #a, got_, want_); \
	} while (0)

/* test fixture: sample period of the key reader and a short press hold (below every key time) */
#define SAMPLE_MS 5u
#define SHORT_MS  50u
#define NO_KEY    0xFFu
/* bound of key presses for one navigation goal (pages and rows are few) */
#define PRESS_LIMIT 64u

static const struct key_set *ks;
static uint16_t now;
static unsigned int presses;
static struct menu_change last;

/* the key of the set that gives ev, and whether as its long event */
static uint8_t key_of(uint8_t ev, bool *lng)
{
	uint8_t k;

	for (k = 0u; k < ks->count; k++) {
		if (ks->keys[k].short_ev == ev) {
			*lng = false;
			return k;
		}
	}
	for (k = 0u; k < ks->count; k++) {
		if (ks->keys[k].long_ev == ev) {
			*lng = true;
			return k;
		}
	}
	return NO_KEY;
}

static bool has(uint8_t ev)
{
	bool lng;

	return key_of(ev, &lng) != NO_KEY;
}

/* one sample of the keys; an event goes to the menu */
static uint8_t sample(uint8_t mask, unsigned int *events)
{
	uint8_t ev = key_event_step(mask, now);
	uint8_t bits = 0u;

	if (ev != KEV_NONE) {
		(*events)++;
		bits = osd_menu_step(ev);
		osd_menu_change(&last);
	}
	now = (uint16_t)(now + SAMPLE_MS);
	return bits;
}

/* press and release the key of ev (short or long); exactly one event; Return: menu change bits */
static uint8_t press(uint8_t ev)
{
	bool lng;
	uint8_t k = key_of(ev, &lng);
	uint16_t hold = lng ? KEY_LONG_MS + SAMPLE_MS : SHORT_MS;
	uint16_t t0 = now;
	unsigned int events = 0u;
	uint8_t bits = 0u;

	EXPECT(k != NO_KEY, "[%s] no key for event %u", ks->name, ev);
	if (k == NO_KEY)
		return 0u;
	presses++;
	while ((uint16_t)(now - t0) < hold)
		bits |= sample((uint8_t)(1u << k), &events);
	bits |= sample(0u, &events);
	bits |= sample(0u, &events);
	EXPECT(events == 1u, "[%s] event %u gave %u events", ks->name, ev, events);
	return bits;
}

static const struct menu_row *row_def(uint8_t page, uint8_t row)
{
	return &menu_pages[page].rows[row];
}

static bool selectable(const struct menu_row *d)
{
	return d->kind != MENU_ROW_LINE && !d->disabled;
}

static bool has_value(const struct menu_row *d)
{
	return d->kind == MENU_ROW_NUMBER || d->kind == MENU_ROW_ENUM;
}

/* the event that raises the value of row @d while it is being changed, or lowers it (rule 7) */
static uint8_t edit_step_ev(const struct menu_row *d, bool up)
{
	if (d->kind == MENU_ROW_ENUM && !(d->flags & MENU_AMOUNT))
		up = !up; /* DOWN = the next choice, as the rows of a page go */
	return up ? KEV_UP : KEV_DOWN;
}

static uint8_t row_named(uint8_t p, const char *label);

/* the quick adjust row: Brightness of the picture page (spec/keys/README.md "Quick adjust") */
static const struct menu_row *quick_row(void)
{
	return row_def(MENU_PAGE_PICTURE, row_named(MENU_PAGE_PICTURE, "Brightness"));
}

static void start(const struct key_set *set)
{
	uint8_t p;
	uint8_t r;

	ks = set;
	now = 0u;
	EXPECT_EQ(key_event_begin(ks->keys, ks->count), E_OK);
	EXPECT_EQ(key_event_step(0u, now), KEV_NONE); /* all keys up once after the start */
	EXPECT_EQ(osd_menu_check(menu_pages, (uint8_t)ARRAY_LEN(menu_pages)), E_OK);
	EXPECT_EQ(osd_menu_begin(menu_pages, (uint8_t)ARRAY_LEN(menu_pages)), E_OK);
	for (p = 0u; p < ARRAY_LEN(menu_pages); p++) {
		for (r = 0u; r < menu_pages[p].count; r++) {
			if (has_value(row_def(p, r)))
				osd_menu_set_value(row_def(p, r)->slot, menu_pages_info[p][r].init);
		}
	}
	EXPECT_EQ(osd_menu_set_quick(quick_row()), E_OK);
}

/* closed -> the first page */
static void open_menu(void)
{
	EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
	EXPECT(press(has(KEV_OK) ? KEV_OK : KEV_MENU) & MENU_CH_OPEN, "[%s] menu did not open",
	       ks->name);
	EXPECT_EQ(osd_menu_page(), MENU_PAGE_MENU);
}

/* move the selection to row r of the shown page */
static void select_row(uint8_t r)
{
	unsigned int n = 0u;

	while (osd_menu_row() != r && n++ < PRESS_LIMIT)
		press(KEV_DOWN);
	EXPECT_EQ(osd_menu_row(), r);
}

/* the page with the row that opens page p (not the first page); its row number to *row */
static uint8_t opener(uint8_t p, uint8_t *row)
{
	uint8_t q;
	uint8_t r;

	for (q = 0u; q < ARRAY_LEN(menu_pages); q++) {
		for (r = 0u; r < menu_pages[q].count; r++) {
			if (row_def(q, r)->kind == MENU_ROW_PAGE && row_def(q, r)->page == p) {
				*row = r;
				return q;
			}
		}
	}
	EXPECT(false, "page %u: no row opens it", p);
	*row = 0u;
	return MENU_PAGE_MENU;
}

/* pages between the first page and page p */
static uint8_t depth_of(uint8_t p)
{
	uint8_t r;

	return p == MENU_PAGE_MENU ? 0u : (uint8_t)(depth_of(opener(p, &r)) + 1u);
}

/* from closed: show page p (open, then page row by page row down to it) */
static void goto_page(uint8_t p)
{
	uint8_t r;

	if (p == MENU_PAGE_MENU) {
		open_menu();
		return;
	}
	goto_page(opener(p, &r));
	select_row(r);
	EXPECT(press(has(KEV_OK) ? KEV_OK : KEV_RIGHT) & MENU_CH_PAGE, "[%s] page %u not opened",
	       ks->name, p);
	EXPECT_EQ(osd_menu_page(), p);
	EXPECT_EQ(osd_menu_depth(), depth_of(p));
}

/* back towards closed by the set's way back; Return: presses until closed */
static unsigned int back_out(void)
{
	unsigned int n = 0u;

	while (osd_menu_state() != MENU_ST_CLOSED && n++ < PRESS_LIMIT) {
		bool on_value = osd_menu_row() != MENU_NO_ROW &&
				has_value(row_def(osd_menu_page(), osd_menu_row()));

		if (has(KEV_BACK))
			press(KEV_BACK);
		else if (has(KEV_LEFT) && !on_value && osd_menu_state() == MENU_ST_LIST)
			press(KEV_LEFT);
		else
			press(KEV_MENU);
	}
	EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
	return n;
}

/*
 * one value step of the selected row d up or down, by the set's way: in place (LEFT / RIGHT), or
 * in the edit state, whose OK alone changes nothing; a MENU_AT_PRESS row takes the value at the OK
 * that ends it, and the record of that OK is the step's
 */
static uint8_t step_value(const struct menu_row *d, bool up)
{
	uint8_t bits = 0u;
	uint8_t v = osd_menu_value(d->slot);
	bool at_press = (d->flags & MENU_AT_PRESS) != 0u;

	if (has(KEV_RIGHT) && has(KEV_LEFT)) {
		bits = press(up ? KEV_RIGHT : KEV_LEFT);
		if (osd_menu_state() == MENU_ST_EDIT) {
			/* a picture row: the step opened its card; the record is the step's */
			struct menu_change step = last;

			press(has(KEV_OK) ? KEV_OK : KEV_BACK);
			last = step;
		}
		return bits;
	}
	EXPECT_EQ(press(KEV_OK) & (MENU_CH_EDIT | MENU_CH_VALUE), MENU_CH_EDIT);
	EXPECT_EQ(osd_menu_state(), MENU_ST_EDIT);
	EXPECT_EQ(osd_menu_value(d->slot), v);
	bits = press(edit_step_ev(d, up));
	EXPECT_EQ(osd_menu_pending() != 0u, at_press);
	if (at_press) {
		v = osd_menu_value(d->slot);
		bits = press(KEV_BACK); /* left with nothing done */
		EXPECT_EQ(bits & (MENU_CH_EDIT | MENU_CH_VALUE), MENU_CH_EDIT);
		press(KEV_OK);
		press(edit_step_ev(d, up));
		EXPECT_EQ(osd_menu_value(d->slot), v); /* from the old value again */
		bits = press(KEV_OK);
	} else {
		EXPECT(press(has(KEV_BACK) ? KEV_BACK : KEV_OK) & MENU_CH_EDIT,
		       "[%s] edit not left", ks->name);
	}
	EXPECT_EQ(osd_menu_pending(), 0u);
	EXPECT_EQ(osd_menu_state(), MENU_ST_LIST);
	return bits;
}

/* every selectable row of page p reached with DOWN and with UP; no other row selected */
static void check_rows(uint8_t p)
{
	uint8_t r;
	uint8_t i;
	unsigned int want = 0u;
	unsigned int seen_down = 0u;
	unsigned int seen_up = 0u;

	for (r = 0u; r < menu_pages[p].count; r++) {
		if (selectable(row_def(p, r)))
			want |= 1u << r;
	}
	for (i = 0u; i <= menu_pages[p].count; i++) {
		if (osd_menu_row() != MENU_NO_ROW)
			seen_down |= 1u << osd_menu_row();
		press(KEV_DOWN);
	}
	for (i = 0u; i <= menu_pages[p].count; i++) {
		if (osd_menu_row() != MENU_NO_ROW)
			seen_up |= 1u << osd_menu_row();
		press(KEV_UP);
	}
	EXPECT(seen_down == want && seen_up == want, "[%s] page %s rows %x / %x, want %x", ks->name,
	       menu_page_names[p], seen_down, seen_up, want);
}

/* every value row of page p one step up and one down: one row's value change with its range */
static void check_values(uint8_t p)
{
	uint8_t r;

	for (r = 0u; r < menu_pages[p].count; r++) {
		const struct menu_row *d = row_def(p, r);
		uint8_t v;

		if (!has_value(d) || d->disabled)
			continue;
		select_row(r);
		v = osd_menu_value(d->slot);
		if (d->kind == MENU_ROW_ENUM && d->max == 0u) {
			/* one choice (a row without a consumer yet): a step changes nothing */
			(void)step_value(d, true);
			EXPECT_EQ(osd_menu_value(d->slot), v);
			continue;
		}
		if (d->kind == MENU_ROW_NUMBER && v == d->max)
			v = (uint8_t)(osd_menu_set_value(d->slot, d->min) + d->min);
		EXPECT_EQ(step_value(d, true) & (MENU_CH_VALUE | MENU_CH_PAGE | MENU_CH_ROW),
			  MENU_CH_VALUE);
		EXPECT(osd_menu_value(d->slot) != v, "[%s] %s not changed up", ks->name,
		       menu_pages_info[p][r].label);
		if (has(KEV_RIGHT) && has(KEV_LEFT)) {
			EXPECT_EQ(last.row, r);
			EXPECT_EQ(last.old_val, v);
		}
		EXPECT_EQ(step_value(d, false) & MENU_CH_VALUE, MENU_CH_VALUE);
		EXPECT_EQ(osd_menu_value(d->slot), v);
	}
}

/* every page, every row, every value, back out from every depth; Return: 0 */
static void check_set(const struct key_set *set)
{
	uint8_t p;

	start(set);
	EXPECT_EQ(osd_menu_step(KEV_LEFT), 0u); /* closed: not a menu event */
	EXPECT_EQ(osd_menu_step(KEV_POWER), 0u);
	for (p = 0u; p < ARRAY_LEN(menu_pages); p++) {
		goto_page(p);
		check_rows(p);
		check_values(p);
		EXPECT(back_out() <= MENU_DEPTH_MAX, "[%s] back out of %s too long", ks->name,
		       menu_page_names[p]);
	}
	/* depth of editing: back out from a value being changed (sets with an edit state) */
	if (has(KEV_OK)) {
		goto_page(MENU_PAGE_PICTURE);
		press(KEV_OK);
		EXPECT_EQ(osd_menu_state(), MENU_ST_EDIT);
		EXPECT(back_out() <= MENU_DEPTH_MAX, "[%s] back out of edit too long", ks->name);
	}
	/* disabled rows kept their start value through all of it */
	for (p = 0u; p < ARRAY_LEN(menu_pages); p++) {
		uint8_t r;

		for (r = 0u; r < menu_pages[p].count; r++) {
			if (row_def(p, r)->disabled && has_value(row_def(p, r)))
				EXPECT_EQ(osd_menu_value(row_def(p, r)->slot),
					  menu_pages_info[p][r].init);
		}
	}
}

/* rows by label (task list) */
static uint8_t row_named(uint8_t p, const char *label)
{
	uint8_t r;

	for (r = 0u; r < menu_pages[p].count; r++) {
		if (!strcmp(menu_pages_info[p][r].label, label))
			return r;
	}
	EXPECT(0, "row %s missing", label);
	return 0u;
}

/* set a value of page p to want by key presses only, then close */
static void task_set(uint8_t p, const char *label, uint8_t want)
{
	uint8_t r = row_named(p, label);
	uint8_t slot = row_def(p, r)->slot;
	unsigned int n = 0u;

	goto_page(p);
	select_row(r);
	while (osd_menu_value(slot) != want && n++ < PRESS_LIMIT)
		step_value(row_def(p, r), osd_menu_value(slot) < want);
	EXPECT_EQ(osd_menu_value(slot), want);
	back_out();
}

/* the same task list with every key set: the same final values */
static void check_tasks(const struct key_set *set, uint8_t *out)
{
	uint8_t s;

	start(set);
	presses = 0u;
	task_set(MENU_PAGE_PICTURE, "Brightness", 40u);
	task_set(MENU_PAGE_PICTURE, "Aspect", 2u); /* Zoom */
	task_set(MENU_PAGE_OSD, "Rotation", 1u);   /* 90 degrees */
	task_set(MENU_PAGE_OSD, "Position", 2u);   /* top right */
	goto_page(MENU_PAGE_DETAILS);
	back_out();
	for (s = 0u; s < MENU_SLOTS; s++)
		out[s] = osd_menu_value(s);
	printf("test_osd_menu: %-9s task list in %u presses\n", ks->name, presses);
}

/* hold key k for t ms of samples (then release); Return: events */
static unsigned int hold_key(uint8_t k, uint16_t t)
{
	uint16_t t0 = now;
	unsigned int events = 0u;

	while ((uint16_t)(now - t0) <= t)
		sample((uint8_t)(1u << k), &events);
	sample(0u, &events);
	return events;
}

/* the event that steps a number up with this set (in place, or while editing) */
static uint8_t value_up_ev(void)
{
	return has(KEV_RIGHT) ? KEV_RIGHT : KEV_UP;
}

/* select row label of the picture page, editing when the set changes values only there */
static uint8_t picture_row(const char *label)
{
	uint8_t r = row_named(MENU_PAGE_PICTURE, label);

	goto_page(MENU_PAGE_PICTURE);
	select_row(r);
	if (!has(KEV_RIGHT))
		press(KEV_OK);
	return r;
}

/* a held key steps a number once per repeat: press, delay, then every period; stops at the end */
static void check_repeat(const struct key_set *set)
{
	uint8_t r;
	uint8_t slot;
	uint8_t k;
	bool lng;
	unsigned int events = 0u;
	unsigned int changes = 0u;
	uint16_t t0;
	const uint16_t repeats = 3u;

	start(set);
	r = picture_row("Brightness");
	slot = row_def(MENU_PAGE_PICTURE, r)->slot;
	osd_menu_set_value(slot, 0u);
	k = key_of(value_up_ev(), &lng);
	EXPECT(ks->keys[k].repeat, "[%s] value key does not repeat", ks->name);
	t0 = now;
	while ((uint16_t)(now - t0) <= KEY_REPEAT_DELAY_MS + repeats * KEY_REPEAT_PERIOD_MS) {
		if (sample((uint8_t)(1u << k), &events) & MENU_CH_VALUE) {
			changes++;
			EXPECT_EQ(last.old_val + row_def(MENU_PAGE_PICTURE, r)->step,
				  osd_menu_value(slot));
			EXPECT_EQ(last.row, r);
		}
	}
	sample(0u, &events);
	EXPECT_EQ(events, 2u + repeats);
	EXPECT_EQ(changes, events);
	EXPECT_EQ(osd_menu_value(slot), (2u + repeats) * row_def(MENU_PAGE_PICTURE, r)->step);
	/* at the end: events, no change */
	osd_menu_set_value(slot, row_def(MENU_PAGE_PICTURE, r)->max);
	EXPECT_EQ(osd_menu_step(value_up_ev() | KEV_REPEAT) & MENU_CH_VALUE, 0u);

	/* an enum held across its wrap: last choice -> 0 -> 1, with RIGHT or DOWN */
	start(set);
	r = picture_row("Aspect");
	slot = row_def(MENU_PAGE_PICTURE, r)->slot;
	osd_menu_set_value(slot, row_def(MENU_PAGE_PICTURE, r)->max);
	EXPECT_EQ(hold_key(key_of(has(KEV_RIGHT) ? KEV_RIGHT : KEV_DOWN, &lng),
			   KEY_REPEAT_DELAY_MS),
		  2u);
	EXPECT_EQ(osd_menu_value(slot), 1u);
	EXPECT_EQ(last.old_val, 0u);
}

/* a held key on a page row opens the page once; a held LEFT on a page without values goes back once
 */
static void check_held_nav(const struct key_set *set)
{
	uint8_t r;
	uint8_t first = MENU_NO_ROW;
	uint8_t v = 0u;
	bool lng;

	start(set);
	if (!has(KEV_RIGHT) || !ks->keys[key_of(KEV_RIGHT, &lng)].repeat)
		return;
	open_menu();
	for (r = 0u; r < menu_pages[MENU_PAGE_MENU].count; r++) {
		if (row_def(MENU_PAGE_MENU, r)->page == MENU_PAGE_PICTURE)
			break;
	}
	select_row(r);
	for (r = 0u; r < menu_pages[MENU_PAGE_PICTURE].count && first == MENU_NO_ROW; r++) {
		if (selectable(row_def(MENU_PAGE_PICTURE, r)))
			first = r;
	}
	v = osd_menu_value(row_def(MENU_PAGE_PICTURE, first)->slot);
	hold_key(key_of(KEV_RIGHT, &lng), KEY_REPEAT_DELAY_MS + 3u * KEY_REPEAT_PERIOD_MS);
	EXPECT_EQ(osd_menu_page(), MENU_PAGE_PICTURE);
	EXPECT_EQ(osd_menu_depth(), 1u);
	EXPECT_EQ(osd_menu_value(row_def(MENU_PAGE_PICTURE, first)->slot), v);
	back_out();

	goto_page(MENU_PAGE_DETAILS);
	EXPECT_EQ(row_def(MENU_PAGE_DETAILS, osd_menu_row())->kind, MENU_ROW_BACK);
	hold_key(key_of(KEV_LEFT, &lng), KEY_REPEAT_DELAY_MS + 3u * KEY_REPEAT_PERIOD_MS);
	EXPECT_EQ(osd_menu_state(), MENU_ST_LIST);
	EXPECT_EQ(osd_menu_page(), MENU_PAGE_MENU);
	EXPECT_EQ(osd_menu_depth(), 0u);
}

/* back one page from a page where every row has a value: the list of pages, its page row again */
static void check_back_one(const struct key_set *set)
{
	start(set);
	goto_page(MENU_PAGE_PICTURE);
	select_row(row_named(MENU_PAGE_PICTURE, "Contrast"));
	EXPECT(has(KEV_BACK), "[%s] no BACK event", ks->name);
	EXPECT(press(KEV_BACK) & MENU_CH_PAGE, "[%s] no page change", ks->name);
	EXPECT_EQ(osd_menu_state(), MENU_ST_LIST);
	EXPECT_EQ(osd_menu_depth(), 0u);
	EXPECT_EQ(osd_menu_page(), MENU_PAGE_MENU);
	EXPECT_EQ(row_def(MENU_PAGE_MENU, osd_menu_row())->page, MENU_PAGE_PICTURE);
	back_out();
}

/*
 * accelerated number (spec/keys/README.md rule 6): a 1 % step, ACC_STEP steps per repeat once held
 * KEY_ACCEL_AFTER_MS (the USER target of Brightness / Contrast, spec/menu/values.tsv)
 */
#define ACC_STEP 5u
/* 0 to 100 in about 2-3 s held; these times give 3.25 s */
#define ACC_SWEEP_MS 3500u
/* hold_accel tells slow and fast steps apart by time: key times in whole samples */
STATIC_ASSERT(KEY_REPEAT_DELAY_MS % SAMPLE_MS == 0u && KEY_REPEAT_PERIOD_MS % SAMPLE_MS == 0u &&
		      KEY_ACCEL_AFTER_MS % SAMPLE_MS == 0u,
	      "key times in whole samples");
static const struct menu_row acc0[] = {
	{ .kind = MENU_ROW_NUMBER,
	  .slot = 0u,
	  .min = 0u,
	  .max = 100u,
	  .step = 1u,
	  .accel = ACC_STEP },
};

static const struct menu_page acc[] = { { acc0, 1u } };

/* the event that steps a value down with this set (in place, or while editing) */
static uint8_t value_down_ev(void)
{
	return has(KEV_LEFT) ? KEV_LEFT : KEV_DOWN;
}

/*
 * hold key k on the accelerated row from value `from` until it reaches `to`: one step per event
 * before KEY_ACCEL_AFTER_MS of hold, ACC_STEP after it, the end cuts the last step; then held at
 * the end nothing changes; released, a press is one step again
 */
static void hold_accel(uint8_t k, uint8_t from, uint8_t to)
{
	uint16_t t0;
	uint16_t t;
	unsigned int events = 0u;
	unsigned int fast = 0u;
	unsigned int want;
	unsigned int size;
	uint8_t bits;
	uint8_t v;

	osd_menu_set_value(0u, from);
	t0 = now;
	while (osd_menu_value(0u) != to && (uint16_t)(now - t0) <= 2u * ACC_SWEEP_MS) {
		t = (uint16_t)(now - t0);
		if (!(sample((uint8_t)(1u << k), &events) & MENU_CH_VALUE))
			continue;
		want = t < KEY_ACCEL_AFTER_MS ? 1u : ACC_STEP;
		v = osd_menu_value(0u);
		size = to > from ? (unsigned int)(v - last.old_val) :
				   (unsigned int)(last.old_val - v);
		if (want > 1u)
			fast++;
		if (v == to)
			EXPECT(size >= 1u && size <= want,
			       "[%s] last step %u at %u ms (want <= %u)", ks->name, size, t, want);
		else
			EXPECT(size == want, "[%s] step %u at %u ms (want %u)", ks->name, size, t,
			       want);
	}
	EXPECT_EQ(osd_menu_value(0u), to);
	EXPECT(fast > 0u, "[%s] no fast step", ks->name);
	EXPECT((uint16_t)(now - t0) <= ACC_SWEEP_MS, "[%s] %u -> %u took %u ms", ks->name, from, to,
	       (uint16_t)(now - t0));
	bits = 0u;
	t0 = now;
	while ((uint16_t)(now - t0) <= 2u * KEY_REPEAT_PERIOD_MS)
		bits |= sample((uint8_t)(1u << k), &events);
	EXPECT_EQ(bits & MENU_CH_VALUE, 0u);
	sample(0u, &events);
	sample(0u, &events);
	osd_menu_set_value(0u, 50u);
	EXPECT_EQ(press(ks->keys[k].short_ev) & MENU_CH_VALUE, MENU_CH_VALUE);
	EXPECT_EQ(osd_menu_value(0u), to > from ? 51u : 49u);
}

/*
 * acceleration with every key set: in the menu (in place or editing), on the quick card; the end
 * of the range stops a fast step; a row without accel steps one step per repeat however long held
 */
static void check_accel(const struct key_set *set)
{
	const struct menu_row *d;
	uint8_t r;
	uint8_t k;
	bool lng;
	uint16_t t0;
	unsigned int events = 0u;

	/* in the menu: start off the grid of 5 so both ends cut a fast step */
	ks = set;
	now = 0u;
	EXPECT_EQ(key_event_begin(ks->keys, ks->count), E_OK);
	EXPECT_EQ(key_event_step(0u, now), KEV_NONE);
	EXPECT_EQ(osd_menu_begin(acc, (uint8_t)ARRAY_LEN(acc)), E_OK);
	EXPECT_EQ(press(has(KEV_OK) ? KEV_OK : KEV_MENU) & MENU_CH_OPEN, MENU_CH_OPEN);
	EXPECT_EQ(osd_menu_row(), 0u);
	if (!has(KEV_RIGHT))
		EXPECT_EQ(press(KEV_OK) & MENU_CH_EDIT, MENU_CH_EDIT);
	hold_accel(key_of(value_up_ev(), &lng), 2u, 100u);
	hold_accel(key_of(value_down_ev(), &lng), 98u, 0u);

	/* the quick card (closed menu) */
	start(set);
	EXPECT_EQ(osd_menu_set_quick(&acc0[0]), E_OK);
	hold_accel(key_of(KEV_UP, &lng), 2u, 100u);
	EXPECT_EQ(osd_menu_state(), MENU_ST_QUICK);
	hold_accel(key_of(KEV_DOWN, &lng), 98u, 0u);

	/* a row without accel (today's Brightness): one step per repeat after the accel time too */
	start(set);
	r = picture_row("Brightness");
	d = row_def(MENU_PAGE_PICTURE, r);
	if (d->accel > 1u)
		return; /* Brightness accelerates (values.tsv): the synthetic row above covers it */
	osd_menu_set_value(d->slot, d->min);
	k = key_of(value_up_ev(), &lng);
	t0 = now;
	while ((uint16_t)(now - t0) <= KEY_ACCEL_AFTER_MS + 2u * KEY_REPEAT_PERIOD_MS) {
		if (sample((uint8_t)(1u << k), &events) & MENU_CH_VALUE)
			EXPECT_EQ(osd_menu_value(d->slot) - last.old_val, d->step);
	}
	sample(0u, &events);
	EXPECT_EQ(osd_menu_value(d->slot), d->min + events * d->step);
}

/* synthetic pages: 0 = a page row, an enum (3 choices), a number; 1 = a line only */
static const struct menu_row syn0[] = {
	{ .kind = MENU_ROW_PAGE, .page = 1u },
	{ .kind = MENU_ROW_ENUM, .slot = 0u, .max = 2u, .step = 1u },
	{ .kind = MENU_ROW_NUMBER, .slot = 1u, .min = 10u, .max = 100u, .step = 5u },
};

/* 0 = a page row, 1 = a number and the Exit row: one level down */
static const struct menu_row exit0[] = { { .kind = MENU_ROW_PAGE, .page = 1u } };
static const struct menu_row exit1[] = {
	{ .kind = MENU_ROW_NUMBER, .slot = 0u, .min = 0u, .max = 9u, .step = 1u },
	{ .kind = MENU_ROW_EXIT },
};

static const struct menu_page exit_pages[] = { { exit0, 1u }, { exit1, 2u } };

/* the Exit row: OK and RIGHT close the menu from any level, nothing else does (no value, no edit)
 */
static void check_exit(void)
{
	static const uint8_t by[] = { KEV_OK, KEV_RIGHT };
	uint8_t i;

	EXPECT_EQ(osd_menu_begin(exit_pages, 2u), E_OK);
	for (i = 0u; i < ARRAY_LEN(by); i++) {
		EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_OPEN | MENU_CH_PAGE);
		EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_PAGE);
		EXPECT_EQ(osd_menu_step(KEV_UP), MENU_CH_ROW); /* one step up from the first row */
		EXPECT_EQ(osd_menu_row(), 1u);
		EXPECT_EQ(osd_menu_state(), MENU_ST_LIST);
		EXPECT_EQ(osd_menu_step(by[i]), MENU_CH_CLOSE);
		EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
		EXPECT_EQ(osd_menu_step(by[i] | KEV_REPEAT), 0u); /* the held key opens nothing */
	}
	/* opens on the first page again */
	EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_OPEN | MENU_CH_PAGE);
	EXPECT_EQ(osd_menu_page(), 0u);
}

/* 0 = a page row and a Back row, 1 = a number and a Back row: one level down */
static const struct menu_row back0[] = {
	{ .kind = MENU_ROW_PAGE, .page = 1u },
	{ .kind = MENU_ROW_BACK },
};

static const struct menu_row back1[] = {
	{ .kind = MENU_ROW_NUMBER, .slot = 0u, .min = 0u, .max = 9u, .step = 1u },
	{ .kind = MENU_ROW_BACK },
};

static const struct menu_page back_pages[] = { { back0, 2u }, { back1, 2u } };

/*
 * the Back row (spec/keys/README.md "Back row"): OK and RIGHT go one page back to the row that
 * opened the page, the held key does nothing more there; on the first page it closes the menu
 */
static void check_back_row(void)
{
	static const uint8_t by[] = { KEV_OK, KEV_RIGHT };
	uint8_t i;

	EXPECT_EQ(osd_menu_begin(back_pages, 2u), E_OK);
	for (i = 0u; i < ARRAY_LEN(by); i++) {
		EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_OPEN | MENU_CH_PAGE);
		EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_PAGE);
		EXPECT_EQ(osd_menu_page(), 1u);
		EXPECT_EQ(osd_menu_step(KEV_UP), MENU_CH_ROW); /* one step up from the first row */
		EXPECT_EQ(osd_menu_row(), 1u);
		EXPECT_EQ(osd_menu_step(by[i]), MENU_CH_PAGE);
		EXPECT_EQ(osd_menu_page(), 0u);
		EXPECT_EQ(osd_menu_row(), 0u);
		EXPECT_EQ(osd_menu_state(), MENU_ST_LIST);
		EXPECT_EQ(osd_menu_step(by[i] | KEV_REPEAT), 0u); /* the held key opens nothing */
		EXPECT_EQ(osd_menu_step(KEV_UP), MENU_CH_ROW);
		EXPECT_EQ(osd_menu_step(by[i]), MENU_CH_CLOSE); /* the first page has none above */
		EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
	}
}

/* 0 = a page row, 1 = a number and a confirm row: one level down */
static const struct menu_row conf1[] = {
	{ .kind = MENU_ROW_NUMBER, .slot = 0u, .min = 0u, .max = 9u, .step = 1u },
	{ .kind = MENU_ROW_CONFIRM, .slot = 1u, .max = 1u, .step = 1u },
};

static const struct menu_page conf_pages[] = { { exit0, 1u }, { conf1, 2u } };

/* open the menu at the confirm row of conf_pages (one UP from the first row); asked when @ask */
static void conf_at(bool ask)
{
	EXPECT_EQ(osd_menu_begin(conf_pages, 2u), E_OK);
	EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_OPEN | MENU_CH_PAGE);
	EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_PAGE);
	EXPECT_EQ(osd_menu_step(KEV_UP), MENU_CH_ROW);
	EXPECT_EQ(osd_menu_row(), 1u);
	if (ask) {
		EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_VALUE);
		EXPECT_EQ(osd_menu_value(1u), 1u);
	}
}

/*
 * the confirm row (spec/keys/README.md "Confirm row"): OK or RIGHT asks (0 -> 1), a second press
 * is the action (1 -> 0, a change record); every other key and the idle-time close put an asked
 * row back to idle without a change record, the repeat of the held OK / RIGHT never acts; it
 * never edits
 */
static void check_confirm(void)
{
	static const uint8_t by[] = { KEV_OK, KEV_RIGHT };
	static const uint8_t leave[] = { KEV_UP, KEV_DOWN, KEV_LEFT, KEV_BACK, KEV_MENU };
	/* what each of those keys does on the confirm row of page 1: its own work */
	static const uint8_t leave_ch[] = { MENU_CH_ROW, MENU_CH_ROW, MENU_CH_PAGE, MENU_CH_PAGE,
					    MENU_CH_CLOSE };
	static const struct menu_row bad_max[] = {
		{ .kind = MENU_ROW_CONFIRM, .slot = 0u, .max = 2u, .step = 1u }
	};
	static const struct menu_row bad_slot[] = {
		{ .kind = MENU_ROW_CONFIRM, .slot = MENU_SLOTS, .max = 1u, .step = 1u }
	};
	static const struct menu_page max_pages[] = { { bad_max, 1u } };
	static const struct menu_page slot_pages[] = { { bad_slot, 1u } };
	uint8_t i;
	uint8_t j;

	ks = &key_sets[0];
	for (i = 0u; i < ARRAY_LEN(by); i++) {
		for (j = 0u; j < ARRAY_LEN(by); j++) {
			conf_at(false);
			EXPECT_EQ(osd_menu_step(by[i]), MENU_CH_VALUE);
			osd_menu_change(&last);
			EXPECT_EQ(last.old_val, 0u);
			EXPECT_EQ(osd_menu_state(), MENU_ST_LIST);        /* no edit state */
			EXPECT_EQ(osd_menu_step(by[i] | KEV_REPEAT), 0u); /* the held key: no action
									   */
			EXPECT_EQ(osd_menu_value(1u), 1u);
			EXPECT_EQ(osd_menu_step(by[j]), MENU_CH_VALUE); /* the action */
			osd_menu_change(&last);
			EXPECT_EQ(last.old_val, 1u);
			EXPECT_EQ(last.row, 1u);
			EXPECT_EQ(osd_menu_value(1u), 0u);
			EXPECT_EQ(osd_menu_step(by[j] | KEV_REPEAT), 0u); /* asks nothing again */
			EXPECT_EQ(osd_menu_state(), MENU_ST_LIST);
		}
	}
	/* asked and left: idle again, no value change record, the key does its own work */
	for (i = 0u; i < ARRAY_LEN(leave); i++) {
		conf_at(true);
		EXPECT(osd_menu_step(leave[i]) == leave_ch[i], "[confirm] leave %u", leave[i]);
		EXPECT_EQ(osd_menu_value(1u), 0u);
	}
	conf_at(true);
	EXPECT_EQ(osd_menu_step(KEV_DOWN), MENU_CH_ROW);
	EXPECT_EQ(osd_menu_step(KEV_UP), MENU_CH_ROW);
	EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_VALUE); /* asks again, from idle */
	EXPECT_EQ(osd_menu_value(1u), 1u);
	/* the idle time closes an asked row: idle at the next open */
	conf_at(true);
	EXPECT_EQ(osd_menu_tick(1000u), 0u);
	EXPECT_EQ(osd_menu_tick((uint16_t)(1000u + KEY_IDLE_CLOSE_MS)), MENU_CH_CLOSE);
	EXPECT_EQ(osd_menu_value(1u), 0u);
	/* data: a confirm row has two values and a slot */
	EXPECT_EQ(osd_menu_check(max_pages, 1u), E_ARG);
	EXPECT_EQ(osd_menu_check(slot_pages, 1u), E_ARG);
}

static const struct menu_row syn1[] = { { .kind = MENU_ROW_LINE } };
static const struct menu_page syn[] = { { syn0, 3u }, { syn1, 1u } };

/* enum wrap, values out of range, a page without selectable rows, a change record after nothing */
static void check_synthetic(void)
{
	ks = &key_sets[0];
	EXPECT_EQ(osd_menu_begin(syn, 2u), E_OK);
	EXPECT_EQ(osd_menu_step(KEV_MENU), MENU_CH_OPEN | MENU_CH_PAGE);
	EXPECT_EQ(osd_menu_step(KEV_DOWN), MENU_CH_ROW);
	EXPECT_EQ(osd_menu_row(), 1u);
	EXPECT_EQ(osd_menu_step(KEV_RIGHT), MENU_CH_VALUE);
	EXPECT_EQ(osd_menu_step(KEV_RIGHT), MENU_CH_VALUE);
	EXPECT_EQ(osd_menu_step(KEV_RIGHT), MENU_CH_VALUE);
	EXPECT_EQ(osd_menu_value(0u), 0u); /* 0 1 2 0 */
	EXPECT_EQ(osd_menu_step(KEV_LEFT), MENU_CH_VALUE);
	EXPECT_EQ(osd_menu_value(0u), 2u);
	/* above the last choice (a name only shown): up = the first choice, down = the last */
	EXPECT_EQ(osd_menu_set_value(0u, 7u), E_OK);
	osd_menu_step(KEV_RIGHT);
	EXPECT_EQ(osd_menu_value(0u), 0u);
	osd_menu_set_value(0u, 7u);
	osd_menu_step(KEV_LEFT);
	EXPECT_EQ(osd_menu_value(0u), 2u);
	osd_menu_set_value(0u, 3u);
	osd_menu_step(KEV_LEFT);
	EXPECT_EQ(osd_menu_value(0u), 2u);
	/* a number out of range: brought to the nearest end first */
	osd_menu_step(KEV_DOWN);
	osd_menu_set_value(1u, 200u);
	EXPECT_EQ(osd_menu_step(KEV_RIGHT), MENU_CH_VALUE);
	EXPECT_EQ(osd_menu_value(1u), 100u);
	osd_menu_set_value(1u, 200u);
	osd_menu_step(KEV_LEFT);
	EXPECT_EQ(osd_menu_value(1u), 95u);
	osd_menu_set_value(1u, 3u);
	osd_menu_step(KEV_LEFT);
	EXPECT_EQ(osd_menu_value(1u), 10u);
	osd_menu_change(&last);
	EXPECT_EQ(last.old_val, 3u);
	/* an event that changes nothing: bits 0, rows unchanged */
	EXPECT_EQ(osd_menu_step(KEV_LEFT), 0u);
	osd_menu_change(&last);
	EXPECT_EQ(last.bits, 0u);
	EXPECT_EQ(last.row, 2u);
	/* a page without selectable rows: no row, UP / DOWN / OK nothing, LEFT back */
	osd_menu_step(KEV_DOWN);
	EXPECT_EQ(osd_menu_step(KEV_RIGHT), MENU_CH_PAGE);
	EXPECT_EQ(osd_menu_row(), MENU_NO_ROW);
	EXPECT_EQ(osd_menu_step(KEV_DOWN), 0u);
	EXPECT_EQ(osd_menu_step(KEV_OK), 0u);
	osd_menu_change(&last);
	EXPECT_EQ(last.row, MENU_NO_ROW);
	EXPECT_EQ(osd_menu_step(KEV_LEFT | KEV_REPEAT), 0u); /* a repeat never goes back */
	EXPECT_EQ(osd_menu_step(KEV_LEFT), MENU_CH_PAGE);
	EXPECT_EQ(osd_menu_page(), 0u);
	EXPECT_EQ(osd_menu_row(), 0u);
	EXPECT_EQ(osd_menu_step(KEV_RIGHT | KEV_REPEAT), 0u); /* nor opens a page */
	EXPECT_EQ(osd_menu_step(KEV_MENU | KEV_REPEAT), 0u);  /* nor closes */
	EXPECT_EQ(osd_menu_step(KEV_MENU), MENU_CH_CLOSE);
	EXPECT_EQ(osd_menu_step(KEV_OK | KEV_REPEAT), 0u); /* nor opens the menu */
}

/* chain of page links: page i opens page i + 1 (the last page has a line) */
static const struct menu_row to1[] = { { .kind = MENU_ROW_PAGE, .page = 1u } };
static const struct menu_row to2[] = { { .kind = MENU_ROW_PAGE, .page = 2u } };
static const struct menu_row to3[] = { { .kind = MENU_ROW_PAGE, .page = 3u } };
static const struct menu_row to4[] = { { .kind = MENU_ROW_PAGE, .page = 4u } };
static const struct menu_row to5[] = { { .kind = MENU_ROW_PAGE, .page = 5u } };
static const struct menu_page chain[] = { { to1, 1u }, { to2, 1u }, { to3, 1u },
					  { to4, 1u }, { to5, 1u }, { syn1, 1u } };
static const struct menu_page cycle[] = { { to1, 1u }, { to2, 1u }, { to1, 1u } };

static void check_bad_pages(void)
{
	static const struct menu_row bad[] = {
		{ .kind = MENU_ROW_NUMBER, .min = 1u, .max = 9u, .step = 0u }
	};
	static const struct menu_row bad_slot[] = {
		{ .kind = MENU_ROW_ENUM, .slot = MENU_SLOTS, .max = 1u, .step = 1u }
	};
	static const struct menu_page pages[] = { { bad, 1u } };
	static const struct menu_page slot_pages[] = { { bad_slot, 1u } };
	static const struct menu_page far[] = { { to5, 1u } };
	static const struct menu_page no_rows[] = { { 0, 1u } };
	static const struct menu_page too_many_rows[] = { { syn1, MENU_NO_ROW } };
	static const struct menu_page many[MENU_PAGES_MAX + 1u] = { { syn1, 1u } };

	ks = &key_sets[0];
	EXPECT_EQ(osd_menu_check(pages, 1u), E_ARG);
	EXPECT_EQ(osd_menu_begin(pages, 0u), E_ARG);
	EXPECT_EQ(osd_menu_check(pages, 0u), E_ARG);
	EXPECT_EQ(osd_menu_begin(0, 1u), E_ARG);
	EXPECT_EQ(osd_menu_check(0, 1u), E_ARG);
	EXPECT_EQ(osd_menu_check(slot_pages, 1u), E_ARG);
	EXPECT_EQ(osd_menu_check(far, 1u), E_ARG); /* page index >= count */
	EXPECT_EQ(osd_menu_check(no_rows, 1u), E_ARG);
	EXPECT_EQ(osd_menu_check(too_many_rows, 1u), E_ARG);
	EXPECT_EQ(osd_menu_begin(many, (uint8_t)ARRAY_LEN(many)), E_ARG);
	EXPECT_EQ(osd_menu_check(many, (uint8_t)ARRAY_LEN(many)), E_ARG);
	EXPECT_EQ(osd_menu_check(many, MENU_PAGES_MAX), E_OK);
	EXPECT_EQ(osd_menu_begin(many, MENU_PAGES_MAX), E_OK);
	EXPECT_EQ(osd_menu_set_value(MENU_SLOTS, 0u), E_ARG);
	EXPECT_EQ(osd_menu_value(MENU_SLOTS), 0u);
	/* page links: MENU_DEPTH_MAX opens in a row are fine, one more or a cycle is refused */
	EXPECT_EQ(osd_menu_check(cycle, (uint8_t)ARRAY_LEN(cycle)), E_ARG);
	EXPECT_EQ(osd_menu_check(chain, (uint8_t)ARRAY_LEN(chain)), E_ARG);
}

/* MENU_DEPTH_MAX opens in a row: the deepest page set that is allowed */
static const struct menu_page deep[] = { { to1, 1u },
					 { to2, 1u },
					 { to3, 1u },
					 { to4, 1u },
					 { syn1, 1u } };

static void check_deepest(void)
{
	uint8_t i;

	ks = &key_sets[0];
	EXPECT_EQ(osd_menu_check(deep, (uint8_t)ARRAY_LEN(deep)), E_OK);
	EXPECT_EQ(osd_menu_begin(deep, (uint8_t)ARRAY_LEN(deep)), E_OK);
	osd_menu_step(KEV_MENU);
	for (i = 0u; i < MENU_DEPTH_MAX; i++)
		EXPECT_EQ(osd_menu_step(KEV_RIGHT), MENU_CH_PAGE);
	EXPECT_EQ(osd_menu_depth(), MENU_DEPTH_MAX);
	EXPECT_EQ(osd_menu_page(), 4u);
	for (i = 0u; i < MENU_DEPTH_MAX; i++)
		EXPECT_EQ(osd_menu_step(KEV_BACK), MENU_CH_PAGE);
	EXPECT_EQ(osd_menu_step(KEV_BACK), MENU_CH_CLOSE);
}

/* idle close: no event for the idle time closes the menu (also editing); an event restarts it */
static void check_idle(const struct key_set *set)
{
	uint16_t t;

	start(set);
	EXPECT_EQ(osd_menu_tick(now), 0u); /* closed: nothing */
	goto_page(MENU_PAGE_PICTURE);
	if (has(KEV_OK)) {
		press(KEV_OK); /* the first row of the picture page is a number: edit */
		EXPECT_EQ(osd_menu_state(), MENU_ST_EDIT);
	}
	t = now;
	EXPECT_EQ(osd_menu_tick(t), 0u); /* takes the last event time */
	EXPECT_EQ(osd_menu_tick((uint16_t)(t + KEY_IDLE_CLOSE_MS - 1u)), 0u);
	press(KEV_DOWN); /* an event restarts the time */
	t = now;
	EXPECT_EQ(osd_menu_tick(t), 0u);
	EXPECT_EQ(osd_menu_tick((uint16_t)(t + KEY_IDLE_CLOSE_MS - 1u)), 0u);
	EXPECT_EQ(osd_menu_tick((uint16_t)(t + KEY_IDLE_CLOSE_MS)), MENU_CH_CLOSE);
	osd_menu_change(&last);
	EXPECT_EQ(last.bits, MENU_CH_CLOSE);
	EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
	EXPECT_EQ(osd_menu_tick((uint16_t)(t + 2u * KEY_IDLE_CLOSE_MS)), 0u); /* closes once */
	/* the clock wraps: differences only */
	now = (uint16_t)(0u - SAMPLE_MS);
	press(has(KEV_OK) ? KEV_OK : KEV_MENU); /* where it closed (check_resume) */
	EXPECT_EQ(osd_menu_state(), MENU_ST_LIST);
	t = now;
	EXPECT_EQ(osd_menu_tick(t), 0u);
	EXPECT_EQ(osd_menu_tick((uint16_t)(t + KEY_IDLE_CLOSE_MS - 1u)), 0u);
	EXPECT_EQ(osd_menu_tick((uint16_t)(t + KEY_IDLE_CLOSE_MS)), MENU_CH_CLOSE);
}

/*
 * quick adjust (every set, spec/keys/README.md "Quick adjust"): closed UP / DOWN step Brightness at
 * once and show the quick card, a held key repeats, the card hides after quick_hide, OK / MENU
 * open the menu, BACK hides the card; without a quick row the closed UP / DOWN do nothing
 */
static void check_quick(const struct key_set *set)
{
	const struct menu_row *d;
	uint8_t init;
	uint8_t k;
	bool lng;
	uint16_t t;

	start(set);
	d = quick_row();
	init = osd_menu_value(d->slot);
	/* DOWN first: Brightness starts at the top of its range (100, spec/backlight.md) */
	EXPECT_EQ(press(KEV_DOWN), MENU_CH_QUICK | MENU_CH_VALUE);
	EXPECT_EQ(osd_menu_state(), MENU_ST_QUICK);
	EXPECT_EQ(last.old_val, init);
	EXPECT_EQ(osd_menu_value(d->slot), init - d->step);
	EXPECT_EQ(press(KEV_UP), MENU_CH_QUICK | MENU_CH_VALUE);
	EXPECT_EQ(osd_menu_value(d->slot), init);
	/* at the end: the card shows the value, no change */
	osd_menu_set_value(d->slot, d->max);
	EXPECT_EQ(press(KEV_UP), MENU_CH_QUICK);
	EXPECT_EQ(osd_menu_value(d->slot), d->max);
	/* held: press, delay, then one step per period */
	osd_menu_set_value(d->slot, d->min);
	k = key_of(KEV_UP, &lng);
	EXPECT_EQ(hold_key(k, KEY_REPEAT_DELAY_MS + 2u * KEY_REPEAT_PERIOD_MS), 4u);
	EXPECT_EQ(osd_menu_value(d->slot), d->min + 4u * d->step);
	EXPECT_EQ(osd_menu_state(), MENU_ST_QUICK);
	/* the card hides after quick_hide with no event (the menu idle time does not apply) */
	t = now;
	EXPECT_EQ(osd_menu_tick(t), 0u);
	EXPECT_EQ(osd_menu_tick((uint16_t)(t + KEY_QUICK_HIDE_MS - 1u)), 0u);
	EXPECT_EQ(osd_menu_tick((uint16_t)(t + KEY_QUICK_HIDE_MS)), MENU_CH_QUICK);
	EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
	EXPECT_EQ(osd_menu_tick((uint16_t)(t + 2u * KEY_QUICK_HIDE_MS)), 0u);
	/* the open key while the card shows: the card goes, the menu opens on its first page */
	press(KEV_DOWN);
	EXPECT_EQ(press(has(KEV_OK) ? KEV_OK : KEV_MENU),
		  MENU_CH_QUICK | MENU_CH_OPEN | MENU_CH_PAGE);
	EXPECT_EQ(osd_menu_state(), MENU_ST_LIST);
	EXPECT_EQ(osd_menu_page(), MENU_PAGE_MENU);
	EXPECT(back_out() <= MENU_DEPTH_MAX, "[%s] back out after quick too long", ks->name);
	/* BACK while the card shows hides it */
	press(KEV_UP);
	EXPECT_EQ(press(KEV_BACK), MENU_CH_QUICK);
	EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
	EXPECT_EQ(osd_menu_step(KEV_BACK), 0u); /* closed: nothing */
	/* no quick row: the closed UP / DOWN do nothing; only a number row can be the quick row */
	d = row_def(MENU_PAGE_PICTURE, row_named(MENU_PAGE_PICTURE, "Aspect"));
	EXPECT_EQ(osd_menu_set_quick(d), E_ARG);
	EXPECT_EQ(press(KEV_UP), 0u);
	EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
	EXPECT_EQ(osd_menu_set_quick(0), E_OK);
	EXPECT_EQ(press(KEV_DOWN), 0u);
}

/*
 * rocker3 (the bench board, spec/keys/README.md): closed UP / DOWN quick; OK on a row with choices
 * starts its change and changes nothing, DOWN = the next choice, OK ends it
 */
static void check_rocker3(void)
{
	const struct key_set *set = 0;
	uint8_t r;
	uint8_t slot;
	uint8_t v;
	size_t i;

	for (i = 0u; i < ARRAY_LEN(key_sets); i++) {
		if (!strcmp(key_sets[i].name, "rocker3"))
			set = &key_sets[i];
	}
	EXPECT(set != 0, "rocker3 missing");
	if (!set)
		return;
	start(set);
	EXPECT_EQ(press(KEV_DOWN), MENU_CH_QUICK | MENU_CH_VALUE);
	EXPECT_EQ(press(KEV_UP), MENU_CH_QUICK | MENU_CH_VALUE);
	EXPECT_EQ(osd_menu_state(), MENU_ST_QUICK);
	EXPECT_EQ(osd_menu_tick(now), 0u);
	EXPECT_EQ(osd_menu_tick((uint16_t)(now + KEY_QUICK_HIDE_MS)), MENU_CH_QUICK);
	EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
	r = row_named(MENU_PAGE_PICTURE, "Aspect");
	slot = row_def(MENU_PAGE_PICTURE, r)->slot;
	goto_page(MENU_PAGE_PICTURE);
	select_row(r);
	v = osd_menu_value(slot);
	EXPECT_EQ(press(KEV_OK), MENU_CH_EDIT);
	EXPECT_EQ(osd_menu_value(slot), v);
	EXPECT_EQ(press(KEV_DOWN), MENU_CH_VALUE);
	EXPECT_EQ(osd_menu_value(slot), v + 1u);
	EXPECT_EQ(press(KEV_UP), MENU_CH_VALUE);
	EXPECT_EQ(press(KEV_OK), MENU_CH_EDIT);
	EXPECT_EQ(osd_menu_state(), MENU_ST_LIST);
	EXPECT_EQ(osd_menu_value(slot), v);
	EXPECT(back_out() <= MENU_DEPTH_MAX, "rocker3: hold press does not back out");
	EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
}

/* the press that starts a value edit: OK, or RIGHT on a set without OK (a step in place) */
static uint8_t edit_ev(void)
{
	return has(KEV_OK) ? KEV_OK : KEV_RIGHT;
}

/* the press that ends the edit: OK (done), or BACK on a set without OK */
static uint8_t done_ev(void)
{
	return has(KEV_OK) ? KEV_OK : KEV_BACK;
}

/* enter the edit of row r of page p from closed; Return: the change bits of the entering press */
static uint8_t compact_enter(uint8_t p, uint8_t r)
{
	if (osd_menu_state() != MENU_ST_CLOSED)
		back_out();
	goto_page(p);
	select_row(r);
	return press(edit_ev());
}

/* the compact card left by bits: the full page again, the same page and row, value kept */
static void compact_left(uint8_t bits, uint8_t p, uint8_t r)
{
	EXPECT_EQ(bits & (MENU_CH_EDIT | MENU_CH_COMPACT), MENU_CH_EDIT | MENU_CH_COMPACT);
	EXPECT_EQ(osd_menu_state(), MENU_ST_LIST);
	EXPECT(!osd_menu_compact(), "[%s] compact card still up", ks->name);
	EXPECT_EQ(osd_menu_page(), p);
	EXPECT_EQ(osd_menu_row(), r);
	EXPECT_EQ(last.row, r);
}

/*
 * compact edit (every set, USER Amendment 15, spec/keys/README.md "Compact edit"): with "Picture
 * edit" Compact every picture row enters the compact card (OK; LEFT / RIGHT where the set has
 * them) and leaves it to the full page on the same row by OK and BACK; MENU and the idle time close
 * all of it, and after the idle time the menu opens on that row again; every other value row edits
 * in place; with Full the picture rows edit in place too
 */
static void check_compact(const struct key_set *set)
{
	uint8_t p;
	uint8_t r;
	uint8_t bits;
	uint8_t v;
	uint16_t t;
	unsigned int n = 0u;
	const struct menu_row *d;

	start(set);
	EXPECT_EQ(osd_menu_set_compact(MENU_SLOTS), E_ARG);
	EXPECT_EQ(osd_menu_set_compact(MENU_COMPACT_SLOT), E_OK);
	EXPECT_EQ(osd_menu_value(MENU_COMPACT_SLOT), 0u); /* default Compact */
	for (p = 0u; p < ARRAY_LEN(menu_pages); p++) {
		for (r = 0u; r < menu_pages[p].count; r++) {
			d = row_def(p, r);
			if (!has_value(d) || !selectable(d))
				continue;
			bits = compact_enter(p, r);
			if (!(d->flags & MENU_PIC_ITEM)) {
				/* in place, never the compact card */
				EXPECT_EQ(bits & MENU_CH_COMPACT, 0u);
				EXPECT(!osd_menu_compact(), "[%s] compact on a plain row",
				       ks->name);
				continue;
			}
			n++;
			EXPECT_EQ(bits & (MENU_CH_EDIT | MENU_CH_COMPACT),
				  MENU_CH_EDIT | MENU_CH_COMPACT);
			EXPECT_EQ(osd_menu_state(), MENU_ST_EDIT);
			EXPECT(osd_menu_compact(), "[%s] no compact card", ks->name);
			bits = press(value_up_ev());
			EXPECT_EQ(bits & MENU_CH_COMPACT, 0u);
			EXPECT(osd_menu_compact(), "[%s] value step left the card", ks->name);
			v = osd_menu_value(d->slot);
			compact_left(press(done_ev()), p, r);
			EXPECT_EQ(osd_menu_value(d->slot), v);
			if (has(KEV_BACK)) {
				press(edit_ev());
				compact_left(press(KEV_BACK), p, r);
			}
			/* idle: the card goes and the menu with it; it opens there again */
			press(edit_ev()); /* RIGHT steps the value too */
			v = osd_menu_value(d->slot);
			t = now;
			EXPECT_EQ(osd_menu_tick(t), 0u);
			EXPECT_EQ(osd_menu_tick((uint16_t)(t + KEY_IDLE_CLOSE_MS - 1u)), 0u);
			bits = osd_menu_tick((uint16_t)(t + KEY_IDLE_CLOSE_MS));
			EXPECT_EQ(bits, MENU_CH_CLOSE | MENU_CH_COMPACT);
			EXPECT(!osd_menu_compact(), "[%s] card after the idle time", ks->name);
			EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
			EXPECT_EQ(osd_menu_value(d->slot), v);
			now = (uint16_t)(t + KEY_IDLE_CLOSE_MS);
			EXPECT_EQ(osd_menu_open_page(), p);
			press(has(KEV_OK) ? KEV_OK : KEV_MENU);
			EXPECT(osd_menu_page() == p && osd_menu_row() == r &&
				       osd_menu_state() == MENU_ST_LIST &&
				       osd_menu_depth() == depth_of(p),
			       "[%s] not where it closed by itself", ks->name);
			EXPECT(back_out() <= MENU_DEPTH_MAX, "[%s] back out after it", ks->name);
			if (has(KEV_MENU)) {
				compact_enter(p, r);
				bits = press(KEV_MENU);
				EXPECT_EQ(bits & (MENU_CH_CLOSE | MENU_CH_COMPACT),
					  MENU_CH_CLOSE | MENU_CH_COMPACT);
				EXPECT(!osd_menu_compact(), "[%s] card after MENU", ks->name);
			}
			if (has(KEV_RIGHT)) {
				back_out();
				goto_page(p);
				select_row(r);
				bits = press(KEV_RIGHT);
				EXPECT_EQ(bits & (MENU_CH_EDIT | MENU_CH_COMPACT),
					  MENU_CH_EDIT | MENU_CH_COMPACT);
				compact_left(press(done_ev()), p, r);
			}
		}
	}
	EXPECT(n >= 3u, "[%s] %u picture rows (Brightness, Contrast, Aspect)", ks->name, n);
	/* the setting by keys: Full (choice 1) puts every picture edit in place */
	back_out();
	goto_page(MENU_PAGE_OSD);
	for (r = 0u; r < menu_pages[MENU_PAGE_OSD].count; r++) {
		if (row_def(MENU_PAGE_OSD, r)->slot == MENU_COMPACT_SLOT &&
		    has_value(row_def(MENU_PAGE_OSD, r)))
			break;
	}
	select_row(r);
	osd_menu_set_value(MENU_COMPACT_SLOT, 0u); /* the loop above stepped it in place */
	(void)step_value(row_def(MENU_PAGE_OSD, r), true);
	EXPECT_EQ(osd_menu_value(MENU_COMPACT_SLOT), 1u);
	for (r = 0u; r < menu_pages[MENU_PAGE_PICTURE].count; r++) {
		d = row_def(MENU_PAGE_PICTURE, r);
		if (!(d->flags & MENU_PIC_ITEM))
			continue;
		bits = compact_enter(MENU_PAGE_PICTURE, r);
		EXPECT_EQ(bits & MENU_CH_COMPACT, 0u);
		EXPECT(!osd_menu_compact(), "[%s] compact with Full", ks->name);
		if (has(KEV_OK)) {
			EXPECT_EQ(osd_menu_state(), MENU_ST_EDIT);
			press(KEV_OK);
		} else {
			EXPECT_EQ(osd_menu_state(), MENU_ST_LIST); /* RIGHT steps in place */
		}
	}
	back_out();
	/* no setting: in place */
	EXPECT_EQ(osd_menu_set_compact(MENU_NO_SLOT), E_OK);
	osd_menu_set_value(MENU_COMPACT_SLOT, 0u);
	bits = compact_enter(MENU_PAGE_PICTURE, row_named(MENU_PAGE_PICTURE, "Brightness"));
	EXPECT_EQ(bits & MENU_CH_COMPACT, 0u);
}

/*
 * KEV_CLOSE (a key held KEY_MENU_CLOSE_MS): from every page, from an edit and from the compact card
 * the whole menu closes, a value keeps; a closed menu and the quick card ignore it. Then the same
 * by the board's key: one hold on a page of the second level steps back, then closes, once.
 */
static void check_close(const struct key_set *set)
{
	uint8_t p;
	uint8_t k;
	uint8_t v;
	uint8_t slot = row_def(MENU_PAGE_OSD, row_named(MENU_PAGE_OSD, "Position"))->slot;
	bool lng;

	start(set);
	EXPECT_EQ(osd_menu_set_compact(MENU_COMPACT_SLOT), E_OK);
	EXPECT_EQ(osd_menu_step(KEV_CLOSE), 0u);
	EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
	for (p = 0u; p < ARRAY_LEN(menu_pages); p++) {
		goto_page(p);
		EXPECT_EQ(osd_menu_step(KEV_CLOSE), MENU_CH_CLOSE);
		EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
	}
	compact_enter(MENU_PAGE_PICTURE, row_named(MENU_PAGE_PICTURE, "Brightness"));
	EXPECT(osd_menu_step(KEV_CLOSE) & MENU_CH_CLOSE, "[%s] the card stays up", ks->name);
	EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
	if (has(KEV_OK)) {
		/* OK opens the edit state, UP / DOWN step it, the close keeps it */
		v = osd_menu_value(slot);
		EXPECT(compact_enter(MENU_PAGE_OSD, row_named(MENU_PAGE_OSD, "Position")) &
			       MENU_CH_EDIT,
		       "[%s] Position: no edit state", ks->name);
		EXPECT_EQ(osd_menu_value(slot), v);
		EXPECT_EQ(press(KEV_DOWN), MENU_CH_VALUE);
		EXPECT(osd_menu_step(KEV_CLOSE) & MENU_CH_CLOSE, "[%s] still open", ks->name);
		EXPECT_EQ(osd_menu_value(slot), v + 1u);
	}
	press(KEV_UP); /* closed: the quick card */
	EXPECT_EQ(osd_menu_step(KEV_CLOSE), 0u);
	EXPECT_EQ(osd_menu_state(), MENU_ST_QUICK);
	press(KEV_BACK);
	k = key_of(KEV_BACK, &lng);
	if (!lng)
		return; /* BACK is a key of its own: no hold */
	goto_page(MENU_PAGE_DETAILS);
	EXPECT_EQ(hold_key(k, KEY_LONG_MS + SAMPLE_MS), 1u);
	EXPECT_EQ(osd_menu_page(), MENU_PAGE_MENU);
	EXPECT_EQ(osd_menu_state(), MENU_ST_LIST);
	back_out();
	goto_page(MENU_PAGE_DETAILS);
	EXPECT_EQ(hold_key(k, KEY_MENU_CLOSE_MS + SAMPLE_MS), 2u);
	EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
	/* from the first page the step back closes; the hold gives nothing more */
	open_menu();
	hold_key(k, KEY_MENU_CLOSE_MS * 2u);
	EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
}

/*
 * rule 7 on rows of its own: a choice in force at the OK (MENU_AT_PRESS), an amount (UP = more), a
 * plain choice, with page 0 above them
 */
static const struct menu_row pr1[] = {
	{ .kind = MENU_ROW_ENUM, .slot = 0u, .max = 3u, .step = 1u, .flags = MENU_AT_PRESS },
	{ .kind = MENU_ROW_ENUM, .slot = 1u, .max = 4u, .step = 1u, .flags = MENU_AMOUNT },
	{ .kind = MENU_ROW_ENUM, .slot = 2u, .max = 1u, .step = 1u },
};

static const struct menu_page pr_pages[] = { { exit0, 1u }, { pr1, 3u } };

/* page 1 of pr_pages, the change of row r begun */
static void pr_at(uint8_t r)
{
	uint8_t i;

	EXPECT_EQ(osd_menu_begin(pr_pages, 2u), E_OK);
	osd_menu_set_value(0u, 1u);
	osd_menu_step(KEV_OK);
	osd_menu_step(KEV_OK);
	for (i = 0u; i < r; i++)
		osd_menu_step(KEV_DOWN);
	EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_EDIT);
}

static void check_press(void)
{
	static const uint8_t leave[] = { KEV_BACK, KEV_MENU, KEV_CLOSE };
	uint8_t i;

	/* steps change what shows; the OK gives one record from the old value to the new one */
	pr_at(0u);
	EXPECT_EQ(osd_menu_step(KEV_DOWN), MENU_CH_VALUE);
	EXPECT_EQ(osd_menu_step(KEV_DOWN), MENU_CH_VALUE);
	EXPECT(osd_menu_value(0u) == 3u && osd_menu_pending() != 0u, "%s", "shown, not in force");
	EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_EDIT | MENU_CH_VALUE);
	osd_menu_change(&last);
	EXPECT(last.old_val == 1u && osd_menu_value(0u) == 3u && osd_menu_pending() == 0u, "%s",
	       "in force at the OK");
	/* round to the old value: nothing to take */
	EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_EDIT);
	osd_menu_step(KEV_UP);
	osd_menu_step(KEV_DOWN);
	EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_EDIT);
	/* left any other way: the old value, no record */
	for (i = 0u; i < ARRAY_LEN(leave); i++) {
		pr_at(0u);
		osd_menu_step(KEV_DOWN);
		EXPECT_EQ(osd_menu_step(leave[i]) & MENU_CH_VALUE, 0u);
		EXPECT(osd_menu_value(0u) == 1u && osd_menu_pending() == 0u, "leave %u", leave[i]);
	}
	pr_at(0u);
	osd_menu_step(KEV_DOWN);
	EXPECT_EQ(osd_menu_tick(100u), 0u);
	EXPECT_EQ(osd_menu_tick(100u + KEY_IDLE_CLOSE_MS), MENU_CH_CLOSE);
	EXPECT_EQ(osd_menu_value(0u), 1u);
	/* a value set from elsewhere meanwhile is the one in force */
	pr_at(0u);
	osd_menu_step(KEV_DOWN);
	EXPECT_EQ(osd_menu_set_value(0u, 0u), E_OK);
	EXPECT_EQ(osd_menu_value(0u), 2u);
	osd_menu_step(KEV_BACK);
	EXPECT_EQ(osd_menu_value(0u), 0u);
	/* an amount goes as a number, a choice as the list; both wrap */
	pr_at(1u);
	osd_menu_step(KEV_UP);
	EXPECT_EQ(osd_menu_value(1u), 1u);
	osd_menu_step(KEV_DOWN);
	osd_menu_step(KEV_DOWN);
	EXPECT_EQ(osd_menu_value(1u), 4u);
	pr_at(2u);
	osd_menu_step(KEV_DOWN);
	EXPECT_EQ(osd_menu_value(2u), 1u);
	osd_menu_step(KEV_DOWN);
	EXPECT_EQ(osd_menu_value(2u), 0u);
}

/* the place after the idle time: kept for KEY_RESUME_MS, never after a close by a key */
static void check_resume(void)
{
	const uint16_t t = 0xF000u; /* the clock wraps meanwhile */
	const uint16_t c = (uint16_t)(t + KEY_IDLE_CLOSE_MS);

	pr_at(1u);
	osd_menu_step(KEV_OK);
	EXPECT_EQ(osd_menu_tick(t), 0u);
	EXPECT_EQ(osd_menu_tick(c), MENU_CH_CLOSE);
	EXPECT_EQ(osd_menu_tick((uint16_t)(c + KEY_RESUME_MS - 1u)), 0u);
	EXPECT_EQ(osd_menu_open_page(), 1u);
	EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_OPEN | MENU_CH_PAGE);
	EXPECT(osd_menu_page() == 1u && osd_menu_row() == 1u && osd_menu_depth() == 1u, "%s",
	       "where it closed");
	EXPECT_EQ(osd_menu_step(KEV_BACK), MENU_CH_PAGE);
	EXPECT_EQ(osd_menu_page(), 0u);
	/* after the time: the first page */
	EXPECT_EQ(osd_menu_step(KEV_OK), MENU_CH_PAGE);
	EXPECT_EQ(osd_menu_tick(t), 0u);
	EXPECT_EQ(osd_menu_tick(c), MENU_CH_CLOSE);
	EXPECT_EQ(osd_menu_tick((uint16_t)(c + KEY_RESUME_MS)), 0u);
	EXPECT_EQ(osd_menu_open_page(), 0u);
	osd_menu_step(KEV_OK);
	EXPECT(osd_menu_page() == 0u && osd_menu_depth() == 0u, "%s", "the first page");
	/* closed by a key: the first page at once */
	osd_menu_step(KEV_OK);
	EXPECT_EQ(osd_menu_step(KEV_CLOSE), MENU_CH_CLOSE);
	EXPECT_EQ(osd_menu_open_page(), 0u);
	osd_menu_step(KEV_OK);
	EXPECT_EQ(osd_menu_page(), 0u);
}

int main(void)
{
	size_t i;
	uint8_t first[MENU_SLOTS] = { 0u };
	uint8_t vals[MENU_SLOTS] = { 0u };

	for (i = 0u; i < ARRAY_LEN(key_sets); i++)
		check_set(&key_sets[i]);
	for (i = 0u; i < ARRAY_LEN(key_sets); i++) {
		check_tasks(&key_sets[i], i ? vals : first);
		if (i)
			EXPECT(!memcmp(first, vals, sizeof(vals)),
			       "[%s] task list ends differently", ks->name);
	}
	for (i = 0u; i < ARRAY_LEN(key_sets); i++) {
		check_repeat(&key_sets[i]);
		check_held_nav(&key_sets[i]);
		check_back_one(&key_sets[i]);
		check_accel(&key_sets[i]);
	}
	for (i = 0u; i < ARRAY_LEN(key_sets); i++) {
		check_idle(&key_sets[i]);
		check_quick(&key_sets[i]);
		check_compact(&key_sets[i]);
		check_close(&key_sets[i]);
	}
	check_rocker3();
	check_press();
	check_resume();
	check_synthetic();
	check_exit();
	check_back_row();
	check_confirm();
	check_bad_pages();
	check_deepest();
	return expect_summary("test_osd_menu");
}
