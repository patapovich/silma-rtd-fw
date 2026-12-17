// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the firmware menu (svc/svc_menu.c with lib/osd_menu, the board's generated menu
 * table board/<board>/menu_cfg.c, stub OSD and LED verbs): the key paths of spec/keys/README.md
 * "Menu in the firmware" over logical events (the key set maps physical keys to them, proven per
 * set by test_osd_menu): the quick card of the closed menu, OK opens the first page on the OSD,
 * its values follow once the page is built (E_ORDER is tried again at the next sample), the
 * compact card of a picture item, BACK out to closed, idle close; every consumer of
 * spec/menu/consumers.tsv takes its value; a consumer's refusal keeps the old value.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

#ifndef SILMA_DP
#define SILMA_DP 0 /* the Makefile builds this test twice: the one-input and the DP menu table */
#endif

#include "lib/key_event.h"
#include "lib/key_timing.h"
#include "svc/svc_menu.c"

/* ---- stub OSD service: records the calls, refuses with E_ORDER while "building" */
static unsigned int order_left; /* calls of value / edit still refused with E_ORDER */
static uint8_t page_asked = 0xFFu;
static unsigned int shows, hides, quick_shows, quick_ends, edits, values;
static uint8_t edit_row, edit_mode_osd;
static uint8_t osd_val[32]; /* last value per OSD row */
static uint8_t bright = 0xFFu;
static uint8_t bl_pct = 0xFFu; /* last svc_bl_brightness() value; 0xFF = never called */
static uint8_t orient_asked = 0xFFu;
static uint8_t orient_ret = E_OK;
static int card_on = -1, card_dly = -1;
static uint8_t led_act = 0xFFu, led_ps = 0xFFu;
static unsigned int keys_seen; /* svc_osd_key() calls */
static bool quick_refuse;      /* svc_osd_quick_show() refuses (the signal card is up) */

void k_post(uint8_t svc, uint8_t ev)
{
	if (svc != SVC_OSD)
		return;
	if (ev == EV_OSD_SHOW)
		shows++;
	else if (ev == EV_OSD_HIDE)
		hides++;
}

uint8_t svc_osd_page(uint8_t p)
{
	page_asked = p;
	return p < OSD_PG_PAGES ? E_OK : E_ARG;
}

uint8_t svc_osd_redraw_value(uint8_t row, uint8_t value)
{
	if (order_left) {
		order_left--;
		return E_ORDER;
	}
	values++;
	if (row < sizeof(osd_val))
		osd_val[row] = value;
	return E_OK;
}

uint8_t svc_osd_redraw_edit(uint8_t row, uint8_t on)
{
	if (order_left) {
		order_left--;
		return E_ORDER;
	}
	edits++;
	edit_row = row;
	edit_mode_osd = on;
	return E_OK;
}

/* the menu ends a fade only by svc_osd_key() (a key press), never by a redraw */
void svc_osd_key(void)
{
	keys_seen++;
}

uint8_t svc_osd_quick_show(void)
{
	if (quick_refuse)
		return E_ORDER; /* another card is up */
	quick_shows++;
	return E_OK;
}

void svc_osd_quick_end(void)
{
	quick_ends++;
}

void svc_osd_bright(uint8_t v)
{
	bright = v;
}

/* stub backlight boundary (svc/svc_bl.c): records the last brightness */
void svc_bl_brightness(uint8_t pct)
{
	bl_pct = pct;
}

void svc_osd_card(bool on, bool dly)
{
	card_on = on;
	card_dly = dly;
}

uint8_t svc_osd_orient(uint8_t o)
{
	orient_asked = o;
	return orient_ret;
}

void svc_led_values(uint8_t act, uint8_t ps)
{
	led_act = act;
	led_ps = ps;
}

static uint8_t input_asked = 0xFFu; /* the last svc_input_select() (DP build) */

#if SILMA_DP
/* the DP build's input select (svc/svc_input.c): the request only */
void svc_input_select(uint8_t sel)
{
	input_asked = sel;
}

/* the select asked or in force: the last request (never taken here), Auto before any */
uint8_t svc_input_asked(void)
{
	return input_asked <= SVC_INPUT_DP ? input_asked : SVC_INPUT_AUTO;
}
#endif

static uint16_t now;

/* one key sample: the event (KEV_NONE: none), then the sample's tick */
static void sample(uint8_t ev)
{
	if (ev != KEV_NONE)
		svc_menu_key(ev);
	svc_menu_tick(now);
	now = (uint16_t)(now + KEY_DEBOUNCE_PERIOD_MS);
}

/* samples without a key for @ms */
static void idle(uint16_t ms)
{
	uint16_t t;

	for (t = 0u; t < ms; t = (uint16_t)(t + KEY_DEBOUNCE_PERIOD_MS))
		sample(KEV_NONE);
}

static uint8_t quick_slot(void)
{
	return board_menu_pages[BOARD_MENU_QUICK_PAGE].rows[BOARD_MENU_QUICK_ROW].slot;
}

static void test_start(void)
{
	uint8_t s;

	svc_menu_start();
	EXPECT(menu_svc.err == E_OK, "start: %u", menu_svc.err);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "starts closed");
	for (s = 0u; s < BOARD_MENU_SLOTS; s++) {
		if (board_menu_use[s] == MENU_USE_SIGNAL_INFO)
			EXPECT(osd_menu_value(s) == (OSD_CARD_DEFAULT ? MENU_VAL_SIGNAL_INFO_ON :
									MENU_VAL_SIGNAL_INFO_OFF),
			       "%s", "Signal info starts at the build default of the OSD service");
		else if (board_menu_use[s] == MENU_USE_ORIENTATION)
			EXPECT(osd_menu_value(s) == OSD_ORIENT_DEFAULT, "%s",
			       "Orientation starts at the OSD default");
		else if (board_menu_use[s] == MENU_USE_PICTURE_EDIT)
			EXPECT(osd_menu_value(s) == (OSD_PG_COMPACT_DEFAULT ?
							     MENU_VAL_PICTURE_EDIT_COMPACT :
							     MENU_VAL_PICTURE_EDIT_FULL),
			       "%s", "Picture edit starts at the OSD default");
		else
			EXPECT(osd_menu_value(s) == board_menu_init[s], "slot %u start value", s);
	}
	/* the backlight PWM starts at 100 % by itself: no call at start (spec/backlight.md) */
	EXPECT(bl_pct == 0xFFu, "no backlight call at start: %u", bl_pct);
	EXPECT(osd_menu_value(quick_slot()) == 100u, "%s",
	       "Brightness starts at 100 % (steady on)");
	/* the quick card shows the value the OSD service starts with */
	EXPECT(osd_menu_value(quick_slot()) ==
		       OSD_PG_QUICK_FIRST + OSD_PG_QUICK_MENU * OSD_PG_QUICK_STEP,
	       "%s", "quick row start = the card's start value");
}

static void test_quick(void)
{
	uint8_t v;
	unsigned int q = quick_shows;

	/* the start value is the top of the range (100 = steady on): begin two steps below it */
	(void)osd_menu_set_value(quick_slot(),
				 (uint8_t)(osd_menu_value(quick_slot()) - 2u * OSD_PG_QUICK_STEP));
	v = osd_menu_value(quick_slot());
	sample(KEV_UP);
	EXPECT(osd_menu_state() == MENU_ST_QUICK, "%s", "UP closed: quick card");
	EXPECT(quick_shows == q + 1u, "%s", "the card shows");
	EXPECT(bright == v + OSD_PG_QUICK_STEP, "brightness %u -> %u", v, bright);
	EXPECT(bl_pct == bright, "the backlight takes the value: %u", bl_pct);
	sample(KEV_DOWN);
	sample(KEV_DOWN);
	EXPECT(bright == v - OSD_PG_QUICK_STEP, "brightness down: %u", bright);
	q = quick_ends;
	idle(KEY_QUICK_HIDE_MS + KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "the card hides after quick_hide");
	EXPECT(quick_ends == q + 1u, "%s", "the OSD hides the card");
	/* BACK hides the card at once */
	sample(KEV_UP);
	q = quick_ends;
	sample(KEV_BACK);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED && quick_ends == q + 1u, "%s", "BACK hides it");
	/* another card is up: UP changes nothing (the value only with its card) */
	quick_refuse = true;
	v = osd_menu_value(quick_slot());
	q = quick_shows;
	bright = 0xFFu;
	sample(KEV_UP);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "refused card: the menu stays closed");
	EXPECT(osd_menu_value(quick_slot()) == v && bright == 0xFFu && quick_shows == q,
	       "refused card: value %u (was %u), brightness %u", osd_menu_value(quick_slot()), v,
	       bright);
	quick_refuse = false;
	idle(KEY_QUICK_HIDE_MS + KEY_DEBOUNCE_PERIOD_MS);
}

/* every key event reaches the OSD as a key press (fade end); the draw retries of a tick do not */
static void test_fade_keys(void)
{
	unsigned int k = keys_seen;

	order_left = 3u; /* the page builds: its draws wait */
	sample(KEV_OK);
	EXPECT(keys_seen == k + 1u, "key presses seen %u", keys_seen - k);
	idle(6u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(menu_svc.draw == 0u && keys_seen == k + 1u, "retries: draw %u, key presses %u",
	       menu_svc.draw, keys_seen - k);
	sample(KEV_BACK);
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED && keys_seen == k + 2u, "%s",
	       "BACK closes (a key press)");
}

static void test_open_edit_close(void)
{
	unsigned int s = shows;
	unsigned int h = hides;
	uint8_t v;

	order_left = 2u; /* the page builds: two refused draws */
	sample(KEV_OK);
	EXPECT(osd_menu_state() == MENU_ST_LIST, "%s", "OK opens the menu");
	EXPECT(page_asked == board_menu_osd_page[0], "OSD page %u", page_asked);
	EXPECT(shows == s + 1u, "%s", "the page is shown");
	EXPECT(menu_svc.draw != 0u, "%s", "values wait for the built page");
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(menu_svc.draw == 0u, "draw left %u", menu_svc.draw);
	EXPECT(values > 0u, "%s", "the values of the page went to the OSD");
	EXPECT(osd_menu_row() != MENU_NO_ROW, "%s", "a row is selected");
	/* OK on the quick row (Brightness, a picture item, "Picture edit" Compact): compact card */
	EXPECT(osd_menu_page() == BOARD_MENU_QUICK_PAGE && osd_menu_row() == BOARD_MENU_QUICK_ROW,
	       "%s", "the first selectable row is the quick row (Brightness)");
	v = osd_menu_value(quick_slot());
	sample(KEV_OK);
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_EDIT && osd_menu_compact(), "%s", "compact edit");
	EXPECT(edit_mode_osd == SVC_OSD_EDIT_COMPACT &&
		       edit_row == BOARD_MENU_QUICK_ROW + board_menu_osd_row0[0],
	       "OSD edit row %u mode %u", edit_row, edit_mode_osd);
	order_left = 1u; /* the state change still plays */
	sample(KEV_UP);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(bright == v + OSD_PG_QUICK_STEP, "%s", "the value reaches its consumer");
	EXPECT(osd_val[edit_row] == v + OSD_PG_QUICK_STEP, "OSD value %u of row %u",
	       osd_val[edit_row], edit_row);
	sample(KEV_BACK); /* the long press of OK on rocker3 */
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_LIST, "%s", "BACK leaves the edit");
	EXPECT(edit_mode_osd == SVC_OSD_EDIT_OFF, "%s", "the OSD leaves the compact card");
	sample(KEV_BACK);
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED && hides == h + 1u, "%s",
	       "BACK on the first page closes");
	/* closing from the compact card: the OSD leaves the card first, then hides */
	sample(KEV_OK);
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	sample(KEV_OK);
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(edit_mode_osd == SVC_OSD_EDIT_COMPACT, "%s", "compact again");
	h = hides;
	/* the idle time on the compact card ends the edit; a further idle time closes */
	idle(KEY_IDLE_CLOSE_MS + 4u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_LIST && edit_mode_osd == SVC_OSD_EDIT_OFF, "%s",
	       "idle on the compact card: the edit ends");
	idle(KEY_IDLE_CLOSE_MS + 4u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "a further idle time closes");
	EXPECT(hides == h + 1u && edit_mode_osd == SVC_OSD_EDIT_OFF && menu_svc.draw == 0u,
	       "hides %u mode %u draw %u", hides - h, edit_mode_osd, menu_svc.draw);
}

/* every consumer takes its slot's value; a refusal puts the old value back */
static void test_consumers(void)
{
	uint8_t s;

	for (s = 0u; s < BOARD_MENU_SLOTS; s++) {
		(void)osd_menu_set_value(s, 1u);
		EXPECT(values_put(s) == E_OK, "slot %u", s);
		switch (board_menu_use[s]) {
		case MENU_USE_BRIGHTNESS:
			EXPECT(bright == 1u && bl_pct == 1u, "%s", "brightness, backlight");
			break;
		case MENU_USE_ORIENTATION:
			EXPECT(orient_asked == 1u, "%s", "orientation");
			break;
		case MENU_USE_LED_ACTIVE:
			EXPECT(led_act == 1u, "%s", "LED active");
			break;
		case MENU_USE_LED_SAVE:
			EXPECT(led_ps == 1u, "%s", "LED power save");
			break;
		case MENU_USE_SIGNAL_INFO:
			/* choice 1 = Off */
			EXPECT(card_on == (MENU_VAL_SIGNAL_INFO_ON == 1u), "%s", "signal info");
			break;
		case MENU_USE_SIGNAL_DELAY:
			break; /* with Signal info Off the delay is off as well (checked below) */
		case MENU_USE_INPUT_SEL:
			/* choice 1 = HDMI: the select code itself */
			EXPECT(input_asked == 1u, "%s", "input select");
			break;
		default:
			break;
		}
	}
	/* the DP menu has the input select, the one-input menu has none (MENU_USE_ABSENT) */
	s = slot_of(MENU_USE_INPUT_SEL);
	EXPECT((s < BOARD_MENU_SLOTS) == (SILMA_DP != 0), "input select slot %u", s);
	if (s < BOARD_MENU_SLOTS) {
		/* choices Auto | HDMI | USB-C (the MENU_VAL_INPUT_SEL_* of the DP header only) */
		EXPECT(board_menu_init[s] == 0u, "%s", "the select starts at Auto");
		input_asked = 0xFFu;
		(void)osd_menu_set_value(s, 2u);
		EXPECT(values_put(s) == E_OK && input_asked == 2u, "input select DP %u",
		       input_asked);
	} else {
		EXPECT(input_asked == 0xFFu, "%s", "no input select without the DP menu");
	}
	s = slot_of(MENU_USE_SIGNAL_INFO);
	if (s < BOARD_MENU_SLOTS) {
		(void)osd_menu_set_value(s, MENU_VAL_SIGNAL_INFO_ON);
		(void)osd_menu_set_value(slot_of(MENU_USE_SIGNAL_DELAY), MENU_VAL_SIGNAL_DELAY_ON);
		(void)values_put(s);
		EXPECT(card_on == 1 && card_dly == 1, "%s", "card on with its delay row");
	}
	EXPECT(slot_of(MENU_USES) == BOARD_MENU_SLOTS, "%s", "no slot of an unknown consumer");
	s = slot_of(MENU_USE_ORIENTATION);
	if (s < BOARD_MENU_SLOTS) {
		orient_ret = E_ARG;
		EXPECT(values_put(s) == E_ARG, "%s", "a refused orientation is told");
		orient_ret = E_OK;
	}
}

/*
 * DP: a select asked from outside the menu (C5 40) moves the menu's picture / Input value at the
 * next sample; the one-input menu has no such slot
 */
static void test_input_sync(void)
{
	uint8_t s = slot_of(MENU_USE_INPUT_SEL);

	if (s >= BOARD_MENU_SLOTS) {
		EXPECT(SILMA_DP == 0, "%s", "the DP menu has the input select");
		return;
	}
	input_asked = SVC_INPUT_DP; /* C5 40 02 waiting for the input service's pass */
	sample(KEV_NONE);
	EXPECT(osd_menu_value(s) == SVC_INPUT_DP, "menu follows select DP: %u", osd_menu_value(s));
	EXPECT(menu_svc.draw & MENU_DRAW_VALUES, "%s", "the shown page draws the value");
	input_asked = SVC_INPUT_AUTO;
	sample(KEV_NONE);
	EXPECT(osd_menu_value(s) == SVC_INPUT_AUTO, "menu follows select auto: %u",
	       osd_menu_value(s));
	/* the menu's own change asks the same select: the next sample keeps it */
	(void)osd_menu_set_value(s, SVC_INPUT_HDMI);
	EXPECT(values_put(s) == E_OK && input_asked == SVC_INPUT_HDMI, "%s", "menu asks HDMI");
	sample(KEV_NONE);
	EXPECT(osd_menu_value(s) == SVC_INPUT_HDMI, "menu keeps its own choice: %u",
	       osd_menu_value(s));
}

int main(void)
{
	test_start();
	test_quick();
	test_fade_keys();
	test_open_edit_close();
	test_consumers();
	test_input_sync();
	return expect_summary("test_svc_menu");
}
