// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the firmware menu (svc/svc_menu.c with lib/osd_menu, the board's generated menu
 * table build/board/<board>/menu_cfg.c, stub OSD verbs): the key paths of spec/keys/README.md
 * "Menu in the firmware" over logical events (the key set maps physical keys to them, proven per
 * set by test_osd_menu): the quick card of the closed menu, OK opens the first page on the OSD,
 * its values follow once the page is built (E_ORDER is tried again at the next sample), the
 * compact card of a picture item, BACK out to closed, idle close; every consumer of
 * spec/menu/consumers.tsv takes its value; a consumer's refusal keeps the old value; a key change
 * goes to the settings store (stub), the store's values come back by svc_menu_values() and are
 * never put back (spec/settings/README.md "The menu and the store"); OK on every enabled row
 * changes something the user sees, also where a consumer refuses choices (spec/osd/STYLE.md "No
 * silent choice").
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

#ifndef SILMA_DP
#define SILMA_DP 0 /* the Makefile builds this test for the one-input, DP and audio menu tables */
#endif

#include "lib/key_event.h"
#include "lib/key_timing.h"
#include "svc/svc_menu.c"
#include "lib/settings_values.c"
#include "tests/host/osd_menu_check.h"

/* the value slot of the first slot with consumer @use, searched; BOARD_MENU_SLOTS when none */
static uint8_t slot_of(uint8_t use)
{
	uint8_t s;

	for (s = 0u; s < BOARD_MENU_SLOTS; s++) {
		if (board_menu_use[s] == use)
			break;
	}
	return s;
}

#define EXPECT_EQ(a, b) EXPECT((a) == (b), "%s == %s", #a, #b)

/* ---- stub OSD service: records the calls, refuses with E_ORDER while "building" */
static unsigned int order_left; /* calls of value / edit still refused with E_ORDER */
static uint8_t page_asked = 0xFFu;
static bool dark; /* the backlight is off: svc_panel_bl_lit() gives the opposite */
static unsigned int shows, hides, quick_shows, quick_ends, edits, values;
static uint8_t edit_row, edit_mode_osd;
static uint8_t osd_val[32]; /* last value per OSD row */
static uint8_t bright = 0xFFu;
static uint8_t bl_pct = 0xFFu; /* last svc_bl_brightness() value; 0xFF = never called */
#if SILMA_CALIB
static uint8_t cal_table; /* svc_calib_table(): 0 = no table stored */

uint8_t svc_calib_table(void)
{
	return cal_table;
}
#endif

static uint8_t orient_asked = 0xFFu;
static uint8_t orient_ret = E_OK;
static uint8_t orient_refuse; /* bit o: svc_osd_orient(o) refuses (a release build: 90 / 270) */
static uint8_t choice_asked = 0xFFu; /* last svc_osd_choice() value */
static uint8_t choice_ret;           /* its answer: 1 = the page is built again */
static int card_on = -1, card_dly = -1;
static uint8_t aspect_set = 0xFFu; /* last svc_disp_aspect_set() id; 0xFF = never called */
static unsigned int keys_seen;     /* svc_osd_key() calls */
static bool quick_refuse;          /* svc_osd_quick_show() refuses (the signal card is up) */

bool svc_panel_bl_lit(void)
{
	return !dark;
}

static unsigned int value_posts; /* EV_OSD_VALUES posted */

void k_post(uint8_t svc, uint8_t ev)
{
	if (svc != SVC_OSD)
		return;
	if (ev == EV_OSD_SHOW)
		shows++;
	else if (ev == EV_OSD_HIDE)
		hides++;
	else if (ev == EV_OSD_VALUES)
		value_posts++;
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

static uint8_t prebuilt = 0xFFu; /* last svc_osd_prebuild() page */
static unsigned int prebuilds;

void svc_osd_prebuild(uint8_t p)
{
	prebuilt = p;
	prebuilds++;
}

static unsigned int selects; /* svc_osd_select() calls */
static uint8_t sel_row = 0xFFu;

uint8_t svc_osd_select(uint8_t row)
{
	selects++;
	sel_row = row;
	return E_OK;
}

/* the cards of the first start (svc/svc_start.c): one that takes every key, or none */
static uint8_t start_takes;
static uint8_t start_ticks;

void svc_start_arm(uint8_t how)
{
	(void)how;
}

void svc_start_tick(void)
{
	start_ticks++;
}

uint8_t svc_start_key(uint8_t ev)
{
	(void)ev;
	return start_takes;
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

void svc_osd_card(uint8_t how)
{
	card_on = how != SVC_OSD_CARD_OFF;
	card_dly = how == SVC_OSD_CARD_DELAY;
}

uint8_t svc_osd_orient(uint8_t o)
{
	orient_asked = o;
	if (o < 8u && (orient_refuse >> o) & 1u)
		return E_ARG;
	return orient_ret;
}

static uint8_t place_asked = 0xFFu; /* last svc_osd_place() preset */
static uint8_t blend_asked = 0xFFu; /* last svc_osd_blend(): SVC_OSD_BLEND_* */
uint8_t svc_osd_place(uint8_t p)
{
	place_asked = p;
	return p < OSD_PG_PLACES ? E_OK : E_ARG;
}

void svc_osd_blend(uint8_t how)
{
	blend_asked = how;
}

uint8_t svc_osd_choice(uint8_t choice)
{
	choice_asked = choice;
	return choice_ret;
}

/* stub display service (svc/svc_disp.c): the last aspect setting id */
uint8_t svc_disp_aspect_set(uint8_t id)
{
	if (id >= POLICY_ASPECT_COUNT)
		return E_ARG;
	aspect_set = id;
	return E_OK;
}

/* stub settings store (svc/svc_set.c): live values, the last put */
static uint8_t store[SV_COUNT];
static unsigned int store_puts;
static uint8_t put_id = 0xFFu, put_v, put_src;
static uint8_t put_ret = E_OK; /* E_BUSY: the store is not read yet */

/*
 * stub LED rows of the store (ids SV_LED_MENU + field, the real ones: test_svc_set): the choice per
 * field (brightness, no picture, with picture), the menu.tsv defaults
 */
static uint8_t led_f[LED_MF_COUNT] = { LED_BR_100, LED_CH_RED, LED_CH_GREEN };
static unsigned int led_puts;
static uint8_t led_put_f = 0xFFu, led_put_v;
static uint8_t led_put_ret = E_OK;
static uint8_t led_look_now = SVC_LED_OWN; /* the last svc_led_look() */

void svc_led_look(uint8_t look)
{
	led_look_now = look;
}

static uint8_t led_put(uint8_t f, uint8_t v)
{
	led_puts++;
	led_put_f = f;
	led_put_v = v;
	if (led_put_ret != E_OK || f >= LED_MF_COUNT)
		return led_put_ret != E_OK ? led_put_ret : E_ARG;
	led_f[f] = v;
	return E_OK;
}

uint8_t svc_set_get(uint8_t id)
{
	if (id >= SV_LED_MENU)
		return id - SV_LED_MENU < LED_MF_COUNT ? led_f[id - SV_LED_MENU] : 0u;
	return id < SV_COUNT ? store[id] : 0u;
}

#if SILMA_COLOUR_USER
/* stub of code bank 7: a value of its own for each preset and row, inside the ranges */
uint8_t svc_vcp_preset(uint8_t id, uint8_t preset)
{
	return (uint8_t)(20u + 5u * preset + (id - SV_COLOUR_TEMP));
}
#endif

uint8_t svc_set_put(uint8_t id, uint8_t v, uint8_t src)
{
	uint8_t i;

	if (id >= SV_LED_MENU) {
		EXPECT(src == SV_SRC_KEY, "%s", "an LED row from the keys");
		return led_put((uint8_t)(id - SV_LED_MENU), v);
	}
	store_puts++;
	put_id = id;
	put_v = v;
	put_src = src;
	if (put_ret != E_OK)
		return put_ret;
	/* a user colour starts from the preset in use, then the preset is User (svc_vcp_user()) */
	if (SV_IS_USER(id) && store[SV_COLOUR] < COLOUR_PRESETS) {
		for (i = SV_GAIN_RED; i <= SV_BLACK_BLUE; i++)
			store[i] = svc_vcp_preset(i, store[SV_COLOUR]);
		store[SV_COLOUR] = COLOUR_PRESET_USER;
	}
	if (id < SV_COUNT)
		store[id] = v;
	return E_OK;
}

uint8_t svc_set_defaults(uint8_t from, uint8_t to)
{
	uint8_t err = E_OK;

	for (; from <= to; from++) {
		EXPECT(from != SV_BRIGHTNESS && from < SV_COUNT, "defaults of %u", from);
		err = svc_set_put(from, sv_default[from], SV_SRC_KEY);
	}
	return err;
}

/* svc_set_reset(): the calls, and the answer (E_BUSY before the load) */
static unsigned int resets;
static uint8_t reset_ret = E_OK;

uint8_t svc_set_reset(void)
{
	resets++;
	return reset_ret;
}

#if MENU_USE_LED_PICTURE != MENU_USE_ABSENT
/* the menu's choice order is the store's (svc/svc_menu.c passes the index on) */
#define SAME(a, b) ((a) == (b))
STATIC_ASSERT(SAME(MENU_VAL_LED_PICTURE_GREEN, LED_CH_GREEN) &&
		      SAME(MENU_VAL_LED_PICTURE_RED, LED_CH_RED) &&
		      SAME(MENU_VAL_LED_PICTURE_OFF, LED_CH_OFF) &&
		      SAME(MENU_VAL_LED_NO_PICTURE_GREEN, LED_CH_GREEN) &&
		      SAME(MENU_VAL_LED_NO_PICTURE_RED, LED_CH_RED) &&
		      SAME(MENU_VAL_LED_NO_PICTURE_OFF, LED_CH_OFF),
	      "colour choices");
STATIC_ASSERT(SAME(MENU_VAL_LED_BRIGHTNESS_20, LED_BR_20) &&
		      SAME(MENU_VAL_LED_BRIGHTNESS_50, LED_BR_50) &&
		      SAME(MENU_VAL_LED_BRIGHTNESS_100, LED_BR_100),
	      "brightness choices");
#endif

/*
 * the menu has the row Input; and the image can take what it asks for: one of a board with a second
 * HDMI connector without the frame memory cannot (lib/hdmi2_image.h), its row goes back to Auto
 */
#define INPUT_ROW   (SILMA_DP || BOARD_HDMI2 || SILMA_VGA_IN)
#define INPUT_TAKEN (SILMA_DP || HDMI2_IMAGE || SILMA_VGA_IN)

/* the last svc_input_select() */
#if HDMI2_IMAGE
uint8_t XDATA svc_hdmi_sel; /* svc/svc_hdmi.c: the select in force, and the connector in use */
uint8_t XDATA svc_hdmi_named;
#define input_asked svc_hdmi_sel
#else
static uint8_t input_asked = 0xFFu;
#endif

#if SILMA_DP || SILMA_VGA_IN
/* the input select of an image with svc/svc_input.c: the request only */
void svc_input_select(uint8_t sel)
{
	input_asked = sel;
}

/* the select asked or in force: the last request (never taken here), Auto before any */
uint8_t svc_input_asked(void)
{
	return input_asked != 0xFFu ? input_asked : SVC_INPUT_AUTO;
}
#endif

#if SILMA_VGA_IN
/* the analog input (svc/svc_vga.c): a picture stands, its rows, what the next put says */
static struct {
	bool on;
	uint8_t row[SVC_VGA_ROWS];
	uint8_t err;
	uint8_t opened;
	uint8_t puts;
} an;

uint8_t svc_vga_page(void)
{
	an.opened++;
	return an.on ? 1u : 0u;
}

uint8_t svc_vga_row(uint8_t row)
{
	return an.on ? an.row[row] : SV_NONE;
}

uint8_t svc_vga_row_put(uint8_t row, uint8_t v)
{
	if (!an.on || an.err != E_OK)
		return an.on ? an.err : E_VIDEO;
	an.puts++;
	an.row[row] = v;
	return E_OK;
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

/* one key of a change and the samples until the OSD has it */
static void change_key(uint8_t ev)
{
	sample(ev);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
}

/* the page with the row that opens page @p; 0 (the first page) for the first page itself */
static uint8_t opener(uint8_t p)
{
	uint8_t q;
	uint8_t r;

	for (q = 0u; p != 0u && q < BOARD_MENU_PAGES; q++) {
		for (r = 0u; r < board_menu_pages[q].count; r++) {
			if (board_menu_pages[q].rows[r].kind == MENU_ROW_PAGE &&
			    board_menu_pages[q].rows[r].page == p)
				return q;
		}
	}
	return 0u;
}

/* closed -> the menu page @p, page row by page row from the first page */
static unsigned int pages_walked; /* bit p: walk_page() went over page p */
/*
 * bit p: page p opens in another one's place and no row names it (test_fields_page(),
 * test_turn_page(), test_vga_page())
 */
#ifdef BOARD_MENU_PAGE_FIELDS
#define STAND_IN_PAGES (1u << BOARD_MENU_PAGE_FIELDS | 1u << BOARD_MENU_PAGE_TURN)
#elif SILMA_VGA_IN
#define STAND_IN_PAGES (1u << BOARD_MENU_PAGE_VGA)
#else
#define STAND_IN_PAGES 0u
#endif

static void open_page(uint8_t p)
{
	uint8_t from = opener(p);
	uint8_t n;

	if (from != 0u) {
		open_page(from);
	} else {
		sample(KEV_OK);
		idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	}
	if (p == 0u)
		return;
	for (n = 0u; n < board_menu_pages[from].count; n++) {
		if (board_menu_pages[from].rows[osd_menu_row()].kind == MENU_ROW_PAGE &&
		    board_menu_pages[from].rows[osd_menu_row()].page == p)
			break;
		sample(KEV_DOWN);
	}
	sample(KEV_OK);
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_page() == p && page_asked == board_menu_osd_page[p],
	       "page %u, not %u (OSD page %u)", osd_menu_page(), p, page_asked);
}

/* closed -> the cursor on the row of value slot @s, on whichever page has it */
static void open_row(uint8_t s)
{
	const struct menu_row CODE *d;
	uint8_t p;
	uint8_t r;
	uint8_t n;

	for (p = 0u; p < BOARD_MENU_PAGES; p++) {
		for (r = 0u; r < board_menu_pages[p].count; r++) {
			d = &board_menu_pages[p].rows[r];
			if ((d->kind != MENU_ROW_NUMBER && d->kind != MENU_ROW_ENUM) ||
			    d->slot != s)
				continue;
			open_page(p);
			for (n = 0u; n < board_menu_pages[p].count && osd_menu_row() != r; n++)
				sample(KEV_DOWN);
			EXPECT(osd_menu_row() == r, "slot %u: on its row", s);
			return;
		}
	}
	EXPECT(false, "slot %u: no row", s);
}

static uint8_t quick_slot(void)
{
	return board_menu_pages[BOARD_MENU_QUICK_PAGE].rows[BOARD_MENU_QUICK_ROW].slot;
}

/* what the row of the user colour @row shows: the preset's value, or the stored one under User */
static uint8_t user_shown(uint8_t row)
{
	uint8_t v = store[row];

#if SILMA_COLOUR_USER
	if (store[SV_COLOUR] != COLOUR_PRESET_USER)
		v = svc_vcp_preset(row, store[SV_COLOUR]);
#endif
	return row == SV_COLOUR_TEMP ? (uint8_t)(v + 30u) : v; /* 100 K from 3000 K on */
}

/* the start, and the event it posts to the OSD service (svc/svc_osd.c values_take()) */
static void start(void)
{
	unsigned int n = value_posts;

	svc_menu_start();
	EXPECT(value_posts == n + 1u, "%s", "the start asks for the store's values");
	svc_menu_values();
}

static void test_start(void)
{
	uint8_t s;

	/* the firmware takes this image's page set as it is (tests/host/osd_menu_check.h) */
	EXPECT_EQ(osd_menu_check(board_menu_pages, BOARD_MENU_PAGES), E_OK);
	start();
	EXPECT(menu_svc.err == E_OK, "start: %u", menu_svc.err);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "starts closed");
	for (s = 0u; s < BOARD_MENU_SLOTS; s++) {
		if (board_menu_use[s] == MENU_USE_SIGNAL_CARD)
			EXPECT(osd_menu_value(s) == (OSD_CARD_DEFAULT ? MENU_VAL_SIGNAL_CARD_ON :
									MENU_VAL_SIGNAL_CARD_OFF),
			       "%s",
			       "Notifications starts at the build default of the OSD service");
		else if (board_menu_use[s] == MENU_USE_ORIENTATION)
			EXPECT(osd_menu_value(s) == OSD_ORIENT_DEFAULT, "%s",
			       "Orientation starts at the OSD default");
		else if (board_menu_use[s] == MENU_USE_OSD_POSITION)
			EXPECT(osd_menu_value(s) == OSD_PG_PLACE_DEFAULT, "%s",
			       "Position starts at the OSD default");
		else if (SV_IS_USER(store_row(s)))
			EXPECT(osd_menu_value(s) == user_shown(store_row(s)),
			       "slot %u: a user colour starts at what the preset has", s);
		else
			EXPECT(osd_menu_value(s) == board_menu_init[s], "slot %u start value", s);
	}
	/* the backlight PWM starts at 100 % by itself: no call at start (spec/backlight.md) */
	EXPECT(bl_pct == 0xFFu, "no backlight call at start: %u", bl_pct);
	/* the store's defaults equal the start values: no consumer */
	EXPECT(orient_asked == 0xFFu && card_on == -1, "%s",
	       "no consumer call at start with the store's defaults");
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

	sample(KEV_OK);
	EXPECT(osd_menu_state() == MENU_ST_LIST, "%s", "OK opens the menu");
	EXPECT(page_asked == board_menu_osd_page[0], "OSD page %u", page_asked);
	EXPECT(shows == s + 1u, "%s", "the page is shown");
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(menu_svc.draw == 0u, "draw left %u", menu_svc.draw);
	EXPECT(osd_menu_row() != MENU_NO_ROW, "%s", "a row is selected");
	sample(KEV_BACK);
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED && hides == h + 1u, "%s",
	       "BACK on the first page closes");
	h = hides;
	values = 0u;
	order_left = 2u; /* the page builds: two refused draws */
	sample(KEV_OK);
	EXPECT(menu_svc.draw != 0u, "%s", "values wait for the built page");
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(menu_svc.draw == 0u, "draw left %u", menu_svc.draw);
	EXPECT(values > 0u, "%s", "the values of the page went to the OSD");
	/* OK on the quick row (Brightness, a picture item): compact card */
	EXPECT(osd_menu_page() == BOARD_MENU_QUICK_PAGE && osd_menu_row() == BOARD_MENU_QUICK_ROW,
	       "%s", "the first selectable row is the quick row (Brightness)");
	v = osd_menu_value(quick_slot());
	sample(KEV_OK);
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_EDIT && osd_menu_compact(), "%s", "compact edit");
	EXPECT(edit_mode_osd == SVC_OSD_EDIT_COMPACT &&
		       edit_row ==
			       BOARD_MENU_QUICK_ROW + board_menu_osd_row0[BOARD_MENU_QUICK_PAGE],
	       "OSD edit row %u mode %u", edit_row, edit_mode_osd);
	order_left = 1u; /* the state change still plays */
	sample(KEV_UP);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(bright == v + OSD_PG_QUICK_STEP, "%s", "the value reaches its consumer");
	EXPECT(osd_val[edit_row] == v + OSD_PG_QUICK_STEP, "OSD value %u of row %u",
	       osd_val[edit_row], edit_row);
	/* values from outside (DDC/CI) on the card: its own row draws, the other rows wait */
	memset(osd_val, 0xEE, sizeof(osd_val));
	menu_svc.draw |= MENU_DRAW_VALUES;
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	for (v = 0u; v < sizeof(osd_val); v++)
		EXPECT((osd_val[v] != 0xEEu) == (v == edit_row), "card: OSD row %u got %u", v,
		       osd_val[v]);
	values = 0u;
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(values == 0u && menu_svc.draw != 0u, "the card's row drawn again %u times", values);
	sample(KEV_BACK); /* the long press of OK on rocker3 */
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(menu_svc.draw == 0u && osd_val[edit_row + 1u] != 0xEEu, "%s",
	       "the other rows' values follow after the card");
	EXPECT(osd_menu_state() == MENU_ST_LIST, "%s", "BACK leaves the edit");
	EXPECT(edit_mode_osd == SVC_OSD_EDIT_OFF, "%s", "the OSD leaves the compact card");
	EXPECT(osd_menu_page() == BOARD_MENU_QUICK_PAGE && hides == h, "%s",
	       "and stays on its page");
	/* closing from the compact card: the OSD leaves the card first, then hides */
	sample(KEV_OK);
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(edit_mode_osd == SVC_OSD_EDIT_COMPACT, "%s", "compact again");
	h = hides;
	/* the idle time on the compact card closes the card and the menu */
	idle(KEY_IDLE_CLOSE_MS + 4u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "idle on the compact card closes");
	EXPECT(hides == h + 1u && edit_mode_osd == SVC_OSD_EDIT_OFF && menu_svc.draw == 0u,
	       "hides %u mode %u draw %u", hides - h, edit_mode_osd, menu_svc.draw);
	/* the next OK opens where it closed, and that page was made ready */
	EXPECT(prebuilt == board_menu_osd_page[BOARD_MENU_QUICK_PAGE], "ready: OSD page %u",
	       prebuilt);
	sample(KEV_OK);
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_page() == BOARD_MENU_QUICK_PAGE && osd_menu_row() == BOARD_MENU_QUICK_ROW &&
		       page_asked == board_menu_osd_page[BOARD_MENU_QUICK_PAGE],
	       "open again on page %u row %u", osd_menu_page(), osd_menu_row());
	/* the 2 s hold (KEV_CLOSE) from the compact card: the same way out */
	sample(KEV_OK);
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(edit_mode_osd == SVC_OSD_EDIT_COMPACT, "%s", "compact a third time");
	h = hides;
	sample(KEV_CLOSE);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED && hides == h + 1u &&
		       edit_mode_osd == SVC_OSD_EDIT_OFF && menu_svc.draw == 0u,
	       "the 2 s hold: hides %u mode %u draw %u", hides - h, edit_mode_osd, menu_svc.draw);
	sample(KEV_CLOSE);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED && hides == h + 1u, "%s",
	       "a closed menu takes no close");
}

/*
 * BL-185 item 3: the cursor moves over every row the OSD has a select record for (tools/gen_keys.py
 * fw_pages), and the OSD selects the menu's row at the open and at every move
 */
/*
 * the Exit row: the last row of the first page, one UP from the first; OK there
 * closes the menu. The page of the next open is asked for while closed only.
 */
static void test_exit(void)
{
	unsigned int h;
	unsigned int b;

	start();
	b = prebuilds;
	sample(KEV_NONE);
	EXPECT(prebuilds == b + 1u, "closed: the menu page is made ready");
	EXPECT_EQ(prebuilt, OSD_PG_PAGE_MENU);
	sample(KEV_OK);
	EXPECT_EQ(osd_menu_state(), MENU_ST_LIST);
	b = prebuilds;
	sample(KEV_UP);
	EXPECT(prebuilds == b, "an open menu asks for no page");
	EXPECT_EQ(osd_menu_row(), (uint8_t)(board_menu_pages[0].count - 1u));
	EXPECT_EQ(board_menu_pages[0].rows[osd_menu_row()].kind, MENU_ROW_EXIT);
	h = hides;
	sample(KEV_OK);
	EXPECT_EQ(osd_menu_state(), MENU_ST_CLOSED);
	EXPECT(hides == h + 1u, "Exit hides the OSD");
}

static void test_cursor(void)
{
	unsigned int n;
	uint8_t r0 = board_menu_osd_row0[0];
	uint8_t first;

	sample(KEV_OK);
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_LIST, "%s", "OK opens the menu");
	first = osd_menu_row();
	EXPECT(sel_row == (uint8_t)(first + r0), "open selects row %u (sel %u)", first, sel_row);
	n = selects;
	sample(KEV_DOWN);
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_row() != first, "%s", "DOWN moves the cursor (a second selectable row)");
	EXPECT(selects == n + 1u && sel_row == (uint8_t)(osd_menu_row() + r0),
	       "DOWN selects row %u in the OSD (sel %u)", osd_menu_row(), sel_row);
	EXPECT(!board_menu_pages[0].rows[osd_menu_row()].disabled, "%s", "an enabled row");
	sample(KEV_UP);
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_row() == first && sel_row == (uint8_t)(first + r0), "%s",
	       "UP back to the first row, selected in the OSD");
	sample(KEV_BACK);
	idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "BACK closes");
}

/* a colour value the picture of this image has no use for (lib/colour_image.h) */
static bool colour_dead(uint8_t row)
{
	return (!SILMA_COLOUR_USER && row >= SV_COLOUR_TEMP && row <= SV_HUE) ||
	       (!SILMA_HDR_IN && row == SV_HDR);
}

/* every consumer takes its slot's value; a refusal puts the old value back */
static void test_consumers(void)
{
	unsigned int n_resets = resets;
	uint8_t s;

#if SILMA_VGA_IN
	an.on = true; /* its rows refuse without a picture: test_vga_page() */
#endif
	for (s = 0u; s < BOARD_MENU_SLOTS; s++) {
		(void)osd_menu_set_value(s, 1u);
		EXPECT(values_put(s) == (colour_dead(store_row(s)) ? E_ARG : E_OK), "slot %u", s);
		switch (board_menu_use[s]) {
		case MENU_USE_BRIGHTNESS:
			EXPECT(bright == 1u && bl_pct == 1u, "%s", "brightness, backlight");
			break;
		case MENU_USE_ORIENTATION:
			EXPECT(orient_asked == 1u, "%s", "orientation");
			break;
		case MENU_USE_OSD_POSITION:
			EXPECT(place_asked == 1u, "position %u", place_asked);
			break;
		case MENU_USE_OSD_BLEND:
			/* choice 1 = Low */
			EXPECT(blend_asked == SVC_OSD_BLEND_LOW, "blend %u", blend_asked);
			break;
		case MENU_USE_SIGNAL_CARD:
			/* choice 1 = On */
			EXPECT(card_on == 1 && card_dly == 0, "%s", "signal card");
			break;
		case MENU_USE_ASPECT:
			/* choice 1 = Fill */
			EXPECT(aspect_set == POLICY_ASPECT_ZOOM, "aspect %u", aspect_set);
			break;
		case MENU_USE_SETTINGS_RESET:
			/* 1 = asked: no reset yet */
			EXPECT(resets == n_resets, "%s", "asking resets nothing");
			break;
		case MENU_USE_INPUT_SEL:
			/* choice 1 = HDMI: the select code itself */
			EXPECT(!INPUT_TAKEN || input_asked == 1u, "%s", "input select");
			break;
		default:
			break;
		}
	}
#if SILMA_VGA_IN
	EXPECT(an.puts == SVC_VGA_ROWS, "%s", "each row of the analog input reaches it");
	an.on = false;
	an.puts = 0u;
#endif
	/* a menu for two inputs has the input select, another one has none (MENU_USE_ABSENT) */
	s = slot_of(MENU_USE_INPUT_SEL);
	EXPECT((s < BOARD_MENU_SLOTS) == (INPUT_ROW != 0), "input select slot %u", s);
	if (s < BOARD_MENU_SLOTS) {
		/* choices Auto | HDMI | USB-C or Mini HDMI (MENU_VAL_INPUT_SEL_*) */
		EXPECT(board_menu_init[s] == 0u, "%s", "the select starts at Auto");
		input_asked = 0xFFu;
		(void)osd_menu_set_value(s, 2u);
		EXPECT(values_put(s) == E_OK && input_asked == (INPUT_TAKEN ? 2u : 0xFFu),
		       "input select, the second input: %u", input_asked);
	} else {
		EXPECT(input_asked == 0xFFu, "%s", "no input select without the DP menu");
	}
	s = slot_of(MENU_USE_SIGNAL_CARD);
	(void)osd_menu_set_value(s, MENU_VAL_SIGNAL_CARD_ON_DELAY);
	(void)values_put(s);
	EXPECT(card_on == 1 && card_dly == 1, "%s", "card on with its delay row");
	EXPECT(slot_of(MENU_USES) == BOARD_MENU_SLOTS, "%s", "no slot of an unknown consumer");
	EXPECT(slot_of(MENU_USE_SIGNAL_CARD) == BOARD_MENU_SLOT_SIGNAL_CARD &&
		       slot_of(MENU_USE_ORIENTATION) == BOARD_MENU_SLOT_ORIENTATION &&
		       slot_of(MENU_USE_LED_PICTURE) == BOARD_MENU_SLOT_LED_PICTURE &&
		       slot_of(MENU_USE_INPUT_SEL) == BOARD_MENU_SLOT_INPUT_SEL,
	       "%s", "the generated slots are the slots of their consumers");
	s = slot_of(MENU_USE_ORIENTATION);
	if (s < BOARD_MENU_SLOTS) {
		orient_ret = E_ARG;
		EXPECT(values_put(s) == E_ARG, "%s", "a refused orientation is told");
		orient_ret = E_OK;
	}
}

/* the menu row of value slot @s */
static const struct menu_row *row_of(uint8_t s)
{
	uint8_t p;
	uint8_t r;

	for (p = 0u; p < BOARD_MENU_PAGES; p++) {
		for (r = 0u; r < board_menu_pages[p].count; r++) {
			const struct menu_row *d = &board_menu_pages[p].rows[r];

			if ((d->kind == MENU_ROW_NUMBER || d->kind == MENU_ROW_ENUM ||
			     d->kind == MENU_ROW_CONFIRM) &&
			    d->slot == s)
				return d;
		}
	}
	return &board_menu_pages[0].rows[0];
}

/*
 * the Reset all settings row (a confirm row, spec/keys/README.md "Confirm row"): the change asked
 * -> idle calls svc_set_reset() once, idle -> asked nothing; E_BUSY is the refusal (the row stays
 * asked, react() puts the old value back); no store row, and a store change leaves it as it is
 */
static void test_reset_row(void)
{
	uint8_t s = slot_of(MENU_USE_SETTINGS_RESET);
	const struct menu_row *d = row_of(s);

	EXPECT(s < BOARD_MENU_SLOTS && board_menu_init[s] == 0u, "reset slot %u starts idle", s);
	EXPECT(store_row(s) == SV_NONE, "%s", "an action, not a value");
	resets = 0u;
	store_puts = 0u;
	(void)osd_menu_set_value(s, 1u);
	EXPECT(choice_put(d) == E_OK && resets == 0u, "%s", "asked: nothing yet");
	(void)osd_menu_set_value(s, 0u);
	EXPECT(choice_put(d) == E_OK && resets == 1u, "%s", "second OK: one reset");
	EXPECT(store_puts == 0u, "%s", "no store put of the row");
	reset_ret = E_BUSY;
	EXPECT(choice_put(d) == E_BUSY && resets == 2u, "%s", "before the load: refused");
	reset_ret = E_OK;
	/* the store's values come in (after a reset too): the row is not one of them */
	(void)osd_menu_set_value(s, 1u);
	svc_menu_values();
	EXPECT(osd_menu_value(s) == 1u && resets == 2u, "%s", "store values leave the row");
	(void)osd_menu_set_value(s, 0u);
}

/*
 * the rows Reset picture and Reset white balance: the second OK puts the defaults of their stores
 * as key changes, a user colour never stays behind as the colour preset, the other settings keep
 * their values; the menu's rows follow from the store
 */
static void test_group_resets(void)
{
	static const uint8_t use[] = { MENU_USE_PICTURE_RESET, MENU_USE_WHITE_RESET };
	static const uint8_t mode[] = { COLOUR_PRESET_USER, COLOUR_PRESET_WARM };
	uint8_t was[SV_COUNT];
	uint8_t n;
	uint8_t i;
	uint8_t want;
	bool user;
	bool pic;

	for (n = 0u; n < 4u; n++) {
		const struct menu_row *d = row_of(slot_of(use[n & 1u]));

		EXPECT(d->kind == MENU_ROW_CONFIRM && store_row(d->slot) == SV_NONE, "row %u", n);
		for (i = 0u; i < SV_COUNT; i++)
			store[i] = sv_default[i] != sv_max[i] ? sv_max[i] : sv_min[i];
		store[SV_COLOUR] = mode[n >> 1u];
		memcpy(was, store, sizeof(was));
		(void)osd_menu_set_value(d->slot, 1u);
		store_puts = 0u;
		value_posts = 0u;
		EXPECT(choice_put(d) == E_OK && store_puts == 0u, "%s", "asked: nothing yet");
		(void)osd_menu_set_value(d->slot, 0u);
		EXPECT(choice_put(d) == E_OK && value_posts == 1u && put_src == SV_SRC_KEY,
		       "row %u: done, %u posts", n, value_posts);
		for (i = 0u; i < SV_COUNT; i++) {
			user = i >= SV_COLOUR_TEMP && i <= SV_BLACK_BLUE;
			pic = i == SV_CONTRAST || i == SV_SHARPNESS || i == SV_SATURATION ||
			      i == SV_HUE || i == SV_GAMMA;
			want = user || (pic && (n & 1u) == 0u) ? sv_default[i] : was[i];
			if (i == SV_COLOUR && ((n & 1u) == 0u || n == 1u))
				want = sv_default[i]; /* a white reset leaves a preset alone */
			EXPECT(store[i] == want, "row %u, store %u: %u, not %u", n, i, store[i],
			       want);
		}
	}
	/* before the load: refused, react() leaves the row asked */
	put_ret = E_BUSY;
	EXPECT(choice_put(row_of(slot_of(MENU_USE_WHITE_RESET))) == E_BUSY, "%s", "refused");
	put_ret = E_OK;
	for (i = 0u; i < SV_COUNT; i++)
		store[i] = sv_default[i];
	svc_menu_values();
}

/*
 * a select asked from outside the menu (C5 40, C5 50, DDC/CI) moves the menu's Input value at the
 * next sample; the one-input menu has no such slot
 */
static void test_input_sync(void)
{
	uint8_t s = slot_of(MENU_USE_INPUT_SEL);

	if (s >= BOARD_MENU_SLOTS) {
		EXPECT(INPUT_ROW == 0, "%s", "a menu for two inputs has the input select");
		return;
	}
	if (!INPUT_TAKEN) {
		(void)osd_menu_set_value(s, SVC_INPUT_HDMI2);
		(void)values_put(s);
		sample(KEV_NONE);
		EXPECT(osd_menu_value(s) == SVC_INPUT_AUTO, "a select nobody takes: %u",
		       osd_menu_value(s));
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

/* one key change of slot @s to @v: the store put it makes (store_puts counts it) */
static void key_put(uint8_t s, uint8_t v)
{
	put_id = 0xFFu;
	(void)osd_menu_set_value(s, v);
	(void)values_put(s);
}

static void test_aspect(void)
{
	/* the menu's Fit | Fill | Stretch | 1:1 | Integer | Square -> spec/video/aspect.md ids */
	static const uint8_t want[] = { 1u, 5u, 0u, 2u, 3u, 4u };
	uint8_t s = slot_of(MENU_USE_ASPECT);
	uint8_t v;

	EXPECT(s < BOARD_MENU_SLOTS, "%s", "every menu has the row Picture size");
	EXPECT(sv_max[SV_ASPECT] == POLICY_ASPECT_COUNT - 1u, "the store takes every id: %u",
	       sv_max[SV_ASPECT]);
	EXPECT(sv_default[SV_ASPECT] == POLICY_ASPECT_DEFAULT, "store default %u",
	       sv_default[SV_ASPECT]);
	EXPECT(aspect_id[board_menu_init[s]] == POLICY_ASPECT_DEFAULT, "menu start %u",
	       board_menu_init[s]);
	for (v = 0u; v < ARRAY_LEN(want); v++) {
		aspect_set = 0xFFu;
		key_put(s, v);
		EXPECT(aspect_set == want[v], "choice %u to the display: %u", v, aspect_set);
		EXPECT(put_id == SV_ASPECT && put_v == want[v], "choice %u to the store: %u", v,
		       put_v);
	}
	/* from the store: the choice that shows the id, the display told, nothing put back */
	store_puts = 0u;
	for (v = 0u; v < ARRAY_LEN(want); v++) {
		aspect_set = 0xFFu;
		store[SV_ASPECT] = want[v];
		svc_menu_values();
		EXPECT(osd_menu_value(s) == v && aspect_set == want[v], "id %u: choice %u, set %u",
		       want[v], osd_menu_value(s), aspect_set);
	}
	EXPECT(store_puts == 0u, "%s", "a loaded aspect never goes back to the store");
	key_put(s, MENU_VAL_ASPECT_FIT);
}

/* Sharpness: the store is its consumer, the menu value = the stored value */
static void test_sharpness(void)
{
	uint8_t s = slot_of(MENU_USE_SHARPNESS);
	uint8_t v;

	EXPECT(s < BOARD_MENU_SLOTS && board_menu_init[s] == sv_default[SV_SHARPNESS] &&
		       sv_default[SV_SHARPNESS] == MENU_VAL_SHARPNESS_OFF,
	       "%s", "in every menu, Off by default");
	EXPECT(sv_max[SV_SHARPNESS] == MENU_VAL_SHARPNESS_4, "store maximum %u",
	       sv_max[SV_SHARPNESS]);
	for (v = MENU_VAL_SHARPNESS_OFF; v <= MENU_VAL_SHARPNESS_4; v++) {
		store_puts = 0u;
		key_put(s, v);
		EXPECT(store_puts == 1u && put_id == SV_SHARPNESS && put_v == v &&
			       put_src == SV_SRC_KEY,
		       "choice %u to the store as a key change: %u %u", v, put_id, put_v);
	}
	/* from the store: the choice follows, nothing put back */
	store_puts = 0u;
	for (v = MENU_VAL_SHARPNESS_OFF; v <= MENU_VAL_SHARPNESS_4; v++) {
		store[SV_SHARPNESS] = v;
		svc_menu_values();
		EXPECT(osd_menu_value(s) == v && store_puts == 0u, "store value %u: choice %u", v,
		       osd_menu_value(s));
	}
	store[SV_SHARPNESS] = sv_default[SV_SHARPNESS];
	svc_menu_values();
}

/* Contrast (per cent): the store is its consumer, the menu value = the stored value */
static void test_contrast(void)
{
	static const uint8_t vals[] = { 0u, 37u, 50u, 100u };
	uint8_t s = slot_of(MENU_USE_CONTRAST);
	uint8_t i;

	EXPECT(s < BOARD_MENU_SLOTS && board_menu_init[s] == sv_default[SV_CONTRAST] &&
		       sv_max[SV_CONTRAST] == 100u,
	       "%s", "in every menu, the store's default and range");
	for (i = 0u; i < ARRAY_LEN(vals); i++) {
		store_puts = 0u;
		key_put(s, vals[i]);
		EXPECT(store_puts == 1u && put_id == SV_CONTRAST && put_v == vals[i] &&
			       put_src == SV_SRC_KEY,
		       "contrast %u to the store as a key change: %u %u", vals[i], put_id, put_v);
		store_puts = 0u;
		store[SV_CONTRAST] = vals[ARRAY_LEN(vals) - 1u - i];
		svc_menu_values();
		EXPECT(osd_menu_value(s) == store[SV_CONTRAST] && store_puts == 0u,
		       "store value %u: menu %u", store[SV_CONTRAST], osd_menu_value(s));
	}
	store[SV_CONTRAST] = sv_default[SV_CONTRAST];
	svc_menu_values();
}

/* the menu's order Neutral | Warm | Cool | sRGB | Native | User | Calibrated -> preset ids */
static const uint8_t preset_of[] = { COLOUR_PRESET_NEUTRAL,   COLOUR_PRESET_WARM,
				     COLOUR_PRESET_COOL,      COLOUR_PRESET_SRGB,
				     COLOUR_PRESET_NATIVE,    COLOUR_PRESET_USER,
				     COLOUR_PRESET_CALIBRATED };

#if SILMA_CALIB
/* a key @ev on the card of the row Colour mode, from the choice @from: the choice it ends at */
static uint8_t colour_key(uint8_t s, uint8_t from, uint8_t ev)
{
	uint8_t v;

	store[SV_COLOUR] = preset_of[from];
	svc_menu_values();
	open_row(s);
	sample(KEV_OK);
	put_id = 0xFFu;
	sample(ev);
	v = osd_menu_value(s);
	EXPECT(put_id == SV_COLOUR && put_v == preset_of[v] && put_src == SV_SRC_KEY &&
		       choice_asked == v,
	       "key %u from %u: choice %u, name %u, stored %u", ev, from, v, choice_asked, put_v);
	sample(KEV_CLOSE);
	return v;
}

/*
 * the stored calibration: a key gets to it from both sides while there is a table and never without
 * one; the stored choice shows its name either way (a boot reads the store before the table)
 */
static void test_calibrated(uint8_t s)
{
	const uint8_t last = MENU_VAL_COLOUR_CALIBRATED;
	uint8_t t;

	for (t = 0u; t <= 2u; t++) { /* 2 = a table with a matrix */
		cal_table = t;
		EXPECT_EQ(colour_key(s, MENU_VAL_COLOUR_USER, KEV_DOWN),
			  t != 0u ? last : MENU_VAL_COLOUR_NEUTRAL);
		EXPECT_EQ(colour_key(s, MENU_VAL_COLOUR_NEUTRAL, KEV_UP),
			  t != 0u ? last : MENU_VAL_COLOUR_USER);
		EXPECT_EQ(colour_key(s, last, KEV_DOWN), MENU_VAL_COLOUR_NEUTRAL);
		EXPECT_EQ(colour_key(s, last, KEV_UP), MENU_VAL_COLOUR_USER);
		store[SV_COLOUR] = COLOUR_PRESET_CALIBRATED;
		choice_asked = 0xFFu;
		store_puts = 0u;
		svc_menu_values();
		EXPECT(choice_asked == last && osd_menu_value(s) == last && store_puts == 0u,
		       "table %u: name %u, value %u", t, choice_asked, osd_menu_value(s));
		EXPECT(osd_menu_value(slot_of(MENU_USE_GAIN_RED)) == user_shown(SV_GAIN_RED),
		       "table %u: the gain row %u", t, osd_menu_value(slot_of(MENU_USE_GAIN_RED)));
	}
	cal_table = 0u;
	store[SV_COLOUR] = COLOUR_PRESET_WARM;
	svc_menu_values();
	store_puts = 0u;
}
#endif

/*
 * Colour: the store is its consumer, the OSD service gets the name of every choice; a page built
 * again for it opens in its list state, so the edit state is drawn again; the choice an image has
 * no chain for (sRGB in DEBUG DP) is refused and the choice before it stays
 */
static void test_colour(void)
{
	uint8_t s = slot_of(MENU_USE_COLOUR);
	uint8_t v;
	uint8_t last;

	EXPECT(s < BOARD_MENU_SLOTS && board_menu_init[s] == MENU_VAL_COLOUR_NEUTRAL &&
		       sv_default[SV_COLOUR] == COLOUR_PRESET_NEUTRAL &&
		       sv_max[SV_COLOUR] == COLOUR_PRESET_SRGB + SILMA_COLOUR_USER + SILMA_CALIB,
	       "%s", "in every menu, Neutral by default, every preset");
	EXPECT(OSD_PG_LOAD_COUNT - ARRAY_LEN(preset_of) == 0u &&
		       OSD_PG_LOAD_BUILT - MENU_VAL_COLOUR_NEUTRAL == 0u &&
		       OSD_PG_LOAD_ROW - OSD_PG_ROW_MENU_COLOUR_MODE == 0u,
	       "%s", "the row with loaded names");
	for (v = MENU_VAL_COLOUR_NEUTRAL; v <= MENU_VAL_COLOUR_NATIVE; v++) {
		bool takes = COLOUR_SRGB_IMAGE || v != MENU_VAL_COLOUR_SRGB;

		choice_asked = 0xFFu;
		store_puts = 0u;
		(void)osd_menu_set_value(s, v);
		put_id = 0xFFu;
		EXPECT((values_put(s) == E_OK) == takes, "choice %u taken: %u", v, takes);
		EXPECT(choice_asked == (takes ? v : 0xFFu), "choice %u to the OSD: %u", v,
		       choice_asked);
		if (takes)
			EXPECT(store_puts == 1u && put_id == SV_COLOUR && put_v == preset_of[v] &&
				       put_src == SV_SRC_KEY,
			       "choice %u to the store as a key change: %u %u", v, put_id, put_v);
	}
	/* from the store: the choice and the page's name follow, nothing put back */
	store_puts = 0u;
	last = osd_menu_value(s);
	for (v = MENU_VAL_COLOUR_NEUTRAL; v <= MENU_VAL_COLOUR_NATIVE; v++) {
		store[SV_COLOUR] = preset_of[v];
		choice_asked = 0xFFu;
		svc_menu_values();
		if (COLOUR_SRGB_IMAGE || v != MENU_VAL_COLOUR_SRGB) {
			last = v;
			EXPECT(choice_asked == v, "store value %u to the OSD: %u", v, choice_asked);
		}
		EXPECT(osd_menu_value(s) == last && store_puts == 0u, "store value %u: choice %u",
		       v, osd_menu_value(s));
	}
#if SILMA_CALIB
	test_calibrated(s);
#endif
	/*
	 * without a table the user colours are the last choice: a key goes on to the first one, or
	 * back to the one before
	 */
	if (SILMA_COLOUR_USER) {
		const uint8_t to[] = { MENU_VAL_COLOUR_NEUTRAL, MENU_VAL_COLOUR_NATIVE };
		const uint8_t ev[] = { KEV_DOWN, KEV_UP };
		uint8_t k;

		for (k = 0u; k < sizeof(to); k++) {
			store[SV_COLOUR] = COLOUR_PRESET_USER;
			choice_asked = 0xFFu;
			svc_menu_values();
			EXPECT(choice_asked == MENU_VAL_COLOUR_USER &&
				       osd_menu_value(s) == MENU_VAL_COLOUR_USER &&
				       store_puts == 0u,
			       "user colours: name %u, value %u", choice_asked, osd_menu_value(s));
			open_row(s);
			sample(KEV_OK);
			EXPECT(osd_menu_compact(), "%s", "the row's card");
			sample(ev[k]);
			EXPECT(osd_menu_value(s) == to[k] && choice_asked == to[k] &&
				       put_id == SV_COLOUR && put_v == preset_of[to[k]] &&
				       put_src == SV_SRC_KEY,
			       "a key from the user colours: %u", osd_menu_value(s));
			sample(KEV_CLOSE);
			store_puts = 0u;
		}
	}
	/* built again: the edit state and the values are drawn again */
	choice_ret = 1u;
	menu_svc.omode = SVC_OSD_EDIT_ON;
	menu_svc.draw = 0u;
	key_put(s, MENU_VAL_COLOUR_WARM);
	EXPECT(menu_svc.omode == SVC_OSD_EDIT_OFF &&
		       (menu_svc.draw & (MENU_DRAW_VALUES | MENU_DRAW_EDIT)) ==
			       (MENU_DRAW_VALUES | MENU_DRAW_EDIT),
	       "%s", "a page built again: drawn whole");
	choice_ret = 0u;
	menu_svc.omode = SVC_OSD_EDIT_ON;
	menu_svc.draw = 0u;
	key_put(s, MENU_VAL_COLOUR_COOL);
	EXPECT(menu_svc.omode == SVC_OSD_EDIT_ON && (menu_svc.draw & MENU_DRAW_EDIT) == 0u, "%s",
	       "no build: the state stays");
	menu_svc.omode = SVC_OSD_EDIT_OFF;
	store[SV_COLOUR] = sv_default[SV_COLOUR];
	svc_menu_values();
}

/*
 * the pages Source, Picture and White balance: every row to its store row as a key change; under a
 * preset the user colours show what the preset has, a key on one of them makes Colour mode User,
 * the others then show what the store has; the store is their only consumer, so its refusal keeps
 * the old value; an image without the user colours refuses the rows that would change nothing
 */
static void test_colour_rows(void)
{
	static const struct {
		uint8_t use, row, v, put;
	} t[] = {
		{ MENU_USE_INPUT_RANGE, SV_INPUT_RANGE, MENU_VAL_INPUT_RANGE_FULL, 2u },
		{ MENU_USE_GAMMA, SV_GAMMA, MENU_VAL_GAMMA_2_4, 3u },
		{ MENU_USE_SATURATION, SV_SATURATION, 60u, 60u },
		{ MENU_USE_HUE, SV_HUE, 40u, 40u },
		{ MENU_USE_COLOUR_TEMP, SV_COLOUR_TEMP, 40u, 10u }, /* 4000 K */
		{ MENU_USE_GAIN_RED, SV_GAIN_RED, 200u, 200u },
		{ MENU_USE_GAIN_GREEN, SV_GAIN_GREEN, 201u, 201u },
		{ MENU_USE_GAIN_BLUE, SV_GAIN_BLUE, 202u, 202u },
		{ MENU_USE_BLACK_RED, SV_BLACK_RED, 100u, 100u },
		{ MENU_USE_BLACK_GREEN, SV_BLACK_GREEN, 101u, 101u },
		{ MENU_USE_BLACK_BLUE, SV_BLACK_BLUE, 102u, 102u },
	};
	uint8_t sc = slot_of(MENU_USE_COLOUR);
	uint8_t s;
	uint8_t i;
	uint8_t k;
	uint8_t v;
	bool taken;

	for (i = 0u; i < ARRAY_LEN(t); i++) {
		s = slot_of(t[i].use);
		taken = !colour_dead(t[i].row);
		store[SV_COLOUR] = COLOUR_PRESET_WARM;
		svc_menu_values();
		for (k = SV_COLOUR_TEMP; k <= SV_BLACK_BLUE; k++)
			EXPECT(osd_menu_value(slot_of(t[4u + k - SV_COLOUR_TEMP].use)) ==
				       user_shown(k),
			       "store row %u under Warm", k);
		v = osd_menu_value(s);
		store_puts = 0u;
		/* refused: the value before stays (a store not read yet) */
		put_ret = E_BUSY;
		(void)osd_menu_set_value(s, t[i].v);
		EXPECT(values_put(s) != E_OK, "row %u: the refusal is told", t[i].row);
		put_ret = E_OK;
		(void)osd_menu_set_value(s, v);
		store_puts = 0u;
		(void)osd_menu_set_value(s, t[i].v);
		EXPECT((values_put(s) == E_OK) == taken && store_puts == (taken ? 1u : 0u),
		       "row %u: taken %u, %u puts", t[i].row, taken, store_puts);
		if (!taken) {
			(void)osd_menu_set_value(s, v); /* as the caller does */
			continue;
		}
		EXPECT(put_id == t[i].row && put_v == t[i].put && put_src == SV_SRC_KEY,
		       "row %u: (%u, %u) to the store", t[i].row, put_id, put_v);
		EXPECT(osd_menu_value(s) == t[i].v, "row %u shows %u", t[i].row, osd_menu_value(s));
		EXPECT(osd_menu_value(sc) ==
			       (SV_IS_USER(t[i].row) ? MENU_VAL_COLOUR_USER : MENU_VAL_COLOUR_WARM),
		       "row %u: Colour %u", t[i].row, osd_menu_value(sc));
		for (k = SV_COLOUR_TEMP; k <= SV_BLACK_BLUE; k++)
			EXPECT(osd_menu_value(slot_of(t[4u + k - SV_COLOUR_TEMP].use)) ==
				       user_shown(k),
			       "store row %u after a put of row %u", k, t[i].row);
	}
	/* User by a key: the rows go from the preset's values to the stored ones, and back */
	for (i = 0u; i < 2u; i++) {
		(void)osd_menu_set_value(sc, i == 0u ? MENU_VAL_COLOUR_COOL : MENU_VAL_COLOUR_USER);
		EXPECT((values_put(sc) == E_OK) == (i == 0u || SILMA_COLOUR_USER), "Colour %u", i);
		for (k = SV_COLOUR_TEMP; k <= SV_BLACK_BLUE; k++)
			EXPECT(osd_menu_value(slot_of(t[4u + k - SV_COLOUR_TEMP].use)) ==
				       user_shown(k),
			       "store row %u under Colour %u", k, store[SV_COLOUR]);
	}
	/* spec/osd/STYLE.md "Page tree" */
	EXPECT(opener(BOARD_MENU_PAGE_COLOUR) == BOARD_MENU_PAGE_HUB &&
		       opener(BOARD_MENU_PAGE_WHITE) == BOARD_MENU_PAGE_PICTURE,
	       "%s", "the way to the pages");
	for (i = 0u; i < SV_COUNT; i++)
		store[i] = sv_default[i];
	svc_menu_values();
}

#if SILMA_FRAMEMEM
struct svc_fields XDATA svc_fields;
uint8_t XDATA svc_mem_state;
static int turn_asked = -1; /* the last svc_mem_turn(), -1: none */

void svc_mem_turn(uint8_t on)
{
	turn_asked = on;
}

/* closed -> the page Source of a memory that works, the row at the top */
static void open_turn_page(void)
{
	svc_fields.state = FIELDS_OFF;
	/* no memory answers: the plain page */
	svc_mem_state = MEM_FAILED;
	open_page(BOARD_MENU_PAGE_COLOUR);
	EXPECT(osd_menu_page() == BOARD_MENU_PAGE_COLOUR, "page %u", osd_menu_page());
	sample(KEV_BACK);
	svc_mem_state = MEM_READY;
	sample(KEV_OK);
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_page() == BOARD_MENU_PAGE_TURN && osd_menu_row() == 0u &&
		       page_asked == OSD_PG_PAGE_TURN,
	       "page %u row %u, OSD page %u", osd_menu_page(), osd_menu_row(), page_asked);
}
#endif

/* the page Source of an image that has the rows VRR and AMD VRR, and the way to it */
#if defined(BOARD_MENU_PAGE_AUDIO) || SILMA_FRAMEMEM
#define SOURCE_ROWS 1

static void open_source(uint8_t page)
{
#if SILMA_FRAMEMEM
	if (page == BOARD_MENU_PAGE_TURN) {
		open_turn_page();
		return;
	}
	svc_fields.state = FIELDS_OFF;
	svc_mem_state = MEM_FAILED;
#endif
	open_page(page);
}
#endif

/*
 * the rows HDR (spec/video/hdr.md), VRR and AMD VRR (design:vrr) of the page Source: the images
 * with the page Sound have them, a board with a frame memory the last two, on the page of a memory
 * that works and on the one of a memory that does not answer; a change is in force at its OK, the
 * choice index is the stored value; the store is the only consumer, so a refusal keeps the old
 * value. A DEBUG DP image has no HDR picture and refuses that change
 */
static void source_row(uint8_t page, uint8_t use, uint8_t id, bool takes)
{
	uint8_t s = slot_of(use);
#ifdef SOURCE_ROWS
	const struct menu_page CODE *pg = &board_menu_pages[page];
	uint8_t r = 0u;
	uint8_t v;

	if (use == MENU_USE_ABSENT) {
		EXPECT(STAND_IN_PAGES != 0u && id == SV_HDR && s == BOARD_MENU_SLOTS,
		       "value %u: no row", id);
		return;
	}
	EXPECT(s < BOARD_MENU_SLOTS && board_menu_init[s] == sv_default[id] && sv_max[id] == 1u,
	       "slot %u: the store's default and range", s);
	open_source(page);
	while (r < pg->count && (pg->rows[r].kind != MENU_ROW_ENUM || pg->rows[r].slot != s))
		r++;
	while (r < pg->count && osd_menu_row() != r)
		sample(KEV_DOWN);
	EXPECT(osd_menu_page() == page && osd_menu_row() == r, "page %u row %u of %u", page, r,
	       pg->count);
	for (v = 1u; v <= 3u; v++) {
		store_puts = 0u;
		put_id = SV_NONE;
		change_key(KEV_OK);
		change_key(KEV_DOWN);
		EXPECT(store_puts == 0u && osd_val[osd_row(r)] == (takes ? v & 1u : 1u),
		       "change %u: shown before the OK, %u puts", v, store_puts);
		change_key(KEV_OK);
		if (takes)
			EXPECT(store_puts == 1u && put_id == id && put_v == (v & 1u) &&
				       put_src == SV_SRC_KEY && osd_val[osd_row(r)] == (v & 1u),
			       "press %u: %u puts, %u = %u, shows %u", v, store_puts, put_id, put_v,
			       osd_val[osd_row(r)]);
		else
			EXPECT(store_puts == 0u && osd_menu_value(s) == 0u &&
				       osd_val[osd_row(r)] == 0u,
			       "press %u without the HDR picture: %u puts, shows %u", v, store_puts,
			       osd_val[osd_row(r)]);
	}
	/* the store refuses (not read yet): the row keeps what it had */
	v = osd_menu_value(s);
	put_ret = E_BUSY;
	change_key(KEV_OK);
	change_key(KEV_DOWN);
	change_key(KEV_OK);
	put_ret = E_OK;
	EXPECT(osd_menu_value(s) == v && osd_val[osd_row(r)] == v, "refused: %u, shown %u",
	       osd_menu_value(s), osd_val[osd_row(r)]);
	/* a change from elsewhere (a load, the reset) comes to the page, nothing goes back */
	store_puts = 0u;
	store[id] = v ^ 1u;
	svc_menu_values();
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_val[osd_row(r)] == (v ^ 1u) && store_puts == 0u, "store %u: shows %u", v ^ 1u,
	       osd_val[osd_row(r)]);
	sample(KEV_MENU);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	store[id] = sv_default[id];
	svc_menu_values();
#if SILMA_FRAMEMEM
	svc_mem_state = 0u;
#endif
#else
	(void)page;
	(void)id;
	(void)takes;
	/* the menu of a board with a frame memory has them in an image that leaves it out too */
	EXPECT((s != BOARD_MENU_SLOTS) == (STAND_IN_PAGES != 0u && use != MENU_USE_ABSENT), "%s",
	       "no such row");
#endif
}

static void source_rows(uint8_t page)
{
	source_row(page, MENU_USE_HDR, SV_HDR, SILMA_HDR_IN != 0);
	source_row(page, MENU_USE_VRR, SV_VRR, true);
	source_row(page, MENU_USE_FREESYNC, SV_FREESYNC, true);
}

static void test_source_rows(void)
{
	source_rows(BOARD_MENU_PAGE_COLOUR);
#if SILMA_FRAMEMEM
	source_rows(BOARD_MENU_PAGE_TURN);
#endif
}

/*
 * the page Source of an interlaced input (spec/osd/README.md "Page of an interlaced input"): it
 * opens in place of the other one while such a picture is shown, and only in an image that shows it
 */
#if SILMA_FRAMEMEM
static void test_fields_page(void)
{
	uint8_t s = slot_of(MENU_USE_FIELDS_WAY);
	uint8_t v;

	EXPECT(sv_default[SV_FIELDS_WAY] == to_store(MENU_USE_FIELDS_WAY, board_menu_init[s]), "%s",
	       "the row starts with the store's default");
	svc_fields.state = FIELDS_OFF;
	open_page(BOARD_MENU_PAGE_COLOUR);
	/* back, and in again with an interlaced picture: the other page, its own OSD page */
	sample(KEV_BACK);
	svc_fields.state = FIELDS_KEPT;
	sample(KEV_OK);
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_page() == BOARD_MENU_PAGE_FIELDS && osd_menu_row() == 0u &&
		       page_asked == OSD_PG_PAGE_FIELDS,
	       "page %u row %u, OSD page %u", osd_menu_page(), osd_menu_row(), page_asked);
	EXPECT(board_menu_pages[BOARD_MENU_PAGE_FIELDS].rows[0].slot ==
		       board_menu_pages[BOARD_MENU_PAGE_COLOUR].rows[0].slot,
	       "%s", "one value for the RGB range of both pages");
	sample(KEV_DOWN);
	for (v = 1u; v <= 2u; v++) {
		change_key(KEV_OK);
		change_key(KEV_DOWN);
		EXPECT(osd_menu_value(s) == (v & 1u) && svc_fields.way == (v & 1u) &&
			       store[SV_FIELDS_WAY] == (v & 1u) + SVC_FIELDS_STORE_FAST &&
			       put_src == SV_SRC_KEY && osd_val[osd_row(1u)] == (v & 1u),
		       "change %u: way %u, store %u", v, svc_fields.way, store[SV_FIELDS_WAY]);
		change_key(KEV_OK);
	}
	/* the store's own changes (a load, the reset); 0 is of an old record */
	for (v = sv_max[SV_FIELDS_WAY]; v != 0xFFu; v--) {
		store[SV_FIELDS_WAY] = v;
		svc_menu_values();
		EXPECT(svc_fields.way == (v == 2u ? FIELDS_WAY_CLEAN : FIELDS_WAY_FAST) &&
			       osd_menu_value(s) == svc_fields.way,
		       "store %u: way %u", v, svc_fields.way);
	}
	store[SV_FIELDS_WAY] = sv_default[SV_FIELDS_WAY];
	/* below it the row of the other page: the OK asks for the path, on and off again */
	EXPECT(board_menu_pages[BOARD_MENU_PAGE_FIELDS].rows[2].slot ==
		       slot_of(MENU_USE_PICTURE_TURN),
	       "%s", "one value for Turn picture of both pages");
	sample(KEV_DOWN);
	for (v = 1u; v <= 2u; v++) {
		turn_asked = -1;
		change_key(KEV_OK);
		change_key(KEV_DOWN);
		EXPECT(turn_asked == -1, "step %u: asked %d", v, turn_asked);
		change_key(KEV_OK);
		EXPECT(turn_asked == (int)(v & 1u) && store[SV_PICTURE_TURN] == (v & 1u) &&
			       osd_menu_page() == BOARD_MENU_PAGE_FIELDS,
		       "change %u: asked %d, store %u, page %u", v, turn_asked,
		       store[SV_PICTURE_TURN], osd_menu_page());
	}
	/* the menu closes by itself, the picture is another one: opened again on the other page */
	idle(KEY_IDLE_CLOSE_MS + KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "closed by the idle time");
	svc_fields.state = FIELDS_OFF;
	sample(KEV_OK);
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_page() == BOARD_MENU_PAGE_COLOUR && osd_menu_row() == 2u &&
		       page_asked == OSD_PG_PAGE_COLOUR,
	       "page %u row %u: the row stays", osd_menu_page(), osd_menu_row());
	/* closed on the last row of a longer page: Back of the shorter one */
	idle(KEY_IDLE_CLOSE_MS + KEY_DEBOUNCE_PERIOD_MS);
	svc_mem_state = MEM_READY;
	sample(KEV_OK);
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	sample(KEV_DOWN);
	sample(KEV_DOWN);
	EXPECT(osd_menu_page() == BOARD_MENU_PAGE_TURN && osd_menu_row() == 4u,
	       "page %u row %u: the last of the longer page", osd_menu_page(), osd_menu_row());
	idle(KEY_IDLE_CLOSE_MS + KEY_DEBOUNCE_PERIOD_MS);
	svc_fields.state = FIELDS_KEPT;
	sample(KEV_OK);
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_page() == BOARD_MENU_PAGE_FIELDS && osd_menu_row() == 3u &&
		       board_menu_pages[BOARD_MENU_PAGE_FIELDS].rows[3].kind == MENU_ROW_BACK,
	       "page %u row %u: Back is the last row", osd_menu_page(), osd_menu_row());
	svc_fields.state = FIELDS_OFF;
	svc_mem_state = 0u;
	/* from its Back row to the page it was opened from */
	sample(KEV_OK);
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_page() == BOARD_MENU_PAGE_HUB, "Back: page %u", osd_menu_page());
	sample(KEV_CLOSE);
	idle(KEY_IDLE_CLOSE_MS);
}

/*
 * the page Source once the memory works (spec/osd/README.md "Page Source with a frame memory"): the
 * row Turn picture asks svc/svc_mem.c for the path
 */
static void test_turn_page(void)
{
	uint8_t s = slot_of(MENU_USE_PICTURE_TURN);
	uint8_t v;

	EXPECT(sv_default[SV_PICTURE_TURN] == 0u && board_menu_init[s] == 0u, "%s",
	       "a picture is not turned by itself");
	open_turn_page();
	EXPECT(board_menu_pages[BOARD_MENU_PAGE_TURN].rows[0].slot ==
		       board_menu_pages[BOARD_MENU_PAGE_COLOUR].rows[0].slot,
	       "%s", "one value for the RGB range of both pages");
	sample(KEV_DOWN);
	for (v = 1u; v <= 2u; v++) {
		turn_asked = -1;
		change_key(KEV_OK);
		change_key(KEV_DOWN);
		/* the source starts anew at a change, so the step is shown and the OK takes it */
		EXPECT(turn_asked == -1 && store[SV_PICTURE_TURN] == (v & 1u ? 0u : 1u) &&
			       osd_val[osd_row(1u)] == (v & 1u),
		       "step %u: asked %d, store %u", v, turn_asked, store[SV_PICTURE_TURN]);
		change_key(KEV_OK);
		EXPECT(osd_menu_value(s) == (v & 1u) && turn_asked == (int)(v & 1u) &&
			       store[SV_PICTURE_TURN] == (v & 1u) && put_src == SV_SRC_KEY &&
			       osd_val[osd_row(1u)] == (v & 1u),
		       "change %u: asked %d, store %u", v, turn_asked, store[SV_PICTURE_TURN]);
	}
	/* the store's own changes: asked for once, and nothing when the value is as before */
	for (v = 1u; v != 0xFFu; v--) {
		store[SV_PICTURE_TURN] = v;
		svc_menu_values();
		EXPECT(turn_asked == (int)v, "store %u: asked %d", v, turn_asked);
		turn_asked = -1;
		svc_menu_values();
		EXPECT(turn_asked == -1, "store %u again: asked %d", v, turn_asked);
	}
	svc_mem_state = 0u;
	idle(KEY_IDLE_CLOSE_MS + KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "closed by the idle time");
	/* the list opens where it was: from its Back row to the first page, for the next test */
	sample(KEV_OK);
	sample(KEV_CLOSE);
	idle(KEY_IDLE_CLOSE_MS);
}
#else
static void test_turn_page(void)
{
}

static void test_fields_page(void)
{
	/* the board's table has the page all the same; walk_page() never finds it open */
#ifdef BOARD_MENU_PAGE_FIELDS
	EXPECT((pages_walked & STAND_IN_PAGES) == 0u, "%s", "a page nobody opens");
#endif
}
#endif

#if SILMA_VGA_IN
/* the cursor of the open page on row @r */
static void to_row(uint8_t r)
{
	uint8_t n;

	for (n = 0u; n < 16u && osd_menu_row() != r; n++)
		sample(KEV_DOWN);
	EXPECT(osd_menu_row() == r, "row %u, not %u", osd_menu_row(), r);
}

/* the OSD shows value @v on row @r of the page of the analog input, and the menu has it */
static void row_is(uint8_t r, uint8_t v)
{
	EXPECT(osd_menu_value((uint8_t)(BOARD_MENU_SLOT_VGA_AUTO + r)) == v &&
		       osd_val[osd_row(r)] == v,
	       "row %u: %u, shown %u, not %u", r,
	       osd_menu_value((uint8_t)(BOARD_MENU_SLOT_VGA_AUTO + r)), osd_val[osd_row(r)], v);
}

/*
 * the page of the analog input (spec/osd/README.md "Rows of the analog input"): it opens in place
 * of the page Source while a picture of it stands
 */
static void test_vga_page(void)
{
	static const uint8_t now_at[SVC_VGA_ROWS] = { 0u, 0u, 47u, 52u, 50u, 31u };
	uint8_t r;

	an.on = false;
	open_page(BOARD_MENU_PAGE_COLOUR);
	EXPECT(an.opened != 0u && (pages_walked & STAND_IN_PAGES) == 0u, "asked, the plain page");
	sample(KEV_DOWN);
	sample(KEV_BACK);
	an.on = true;
	for (r = 0u; r < SVC_VGA_ROWS; r++)
		an.row[r] = now_at[r];
	sample(KEV_OK);
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_page() == BOARD_MENU_PAGE_VGA && osd_menu_row() == 0u &&
		       page_asked == OSD_PG_PAGE_VGA,
	       "page %u row %u, OSD page %u", osd_menu_page(), osd_menu_row(), page_asked);
	for (r = 0u; r < SVC_VGA_ROWS; r++)
		row_is(r, now_at[r]);
	EXPECT(an.puts == 0u, "opening the page changes nothing");

	/* a press begins the adjustment; LEFT is one page back, no change */
	sample(KEV_OK);
	EXPECT(an.puts == 1u && an.row[SVC_VGA_ROW_AUTO] == MENU_ACTION_RUNS, "it begins");
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	row_is(SVC_VGA_ROW_AUTO, MENU_VAL_VGA_AUTO_ADJUSTING);
	EXPECT(osd_menu_state() == MENU_ST_LIST, "the list stays");
	sample(KEV_OK);
	sample(KEV_RIGHT);
	EXPECT(an.puts == 1u, "one at a time");
	/* it ends: the word and the numbers it found come by themselves */
	an.row[SVC_VGA_ROW_AUTO] = IN_VGA_AUTO_DONE;
	an.row[SVC_VGA_ROW_H] = 50u;
	an.row[SVC_VGA_ROW_PHASE] = 12u;
	idle((SVC_VGA_ROWS + 2u) * KEY_DEBOUNCE_PERIOD_MS);
	row_is(SVC_VGA_ROW_AUTO, MENU_VAL_VGA_AUTO_DONE);
	row_is(SVC_VGA_ROW_H, 50u);
	row_is(SVC_VGA_ROW_PHASE, 12u);
	EXPECT(an.puts == 1u, "nothing goes back to the input");
	/* the next one is refused: the word of the last end stays */
	to_row(SVC_VGA_ROW_AUTO);
	an.err = E_BUSY;
	change_key(KEV_OK);
	row_is(SVC_VGA_ROW_AUTO, MENU_VAL_VGA_AUTO_DONE);
	/* so is a number */
	to_row(SVC_VGA_ROW_CLOCK);
	change_key(KEV_OK);
	EXPECT(osd_menu_compact(), "a number is changed on the small card");
	change_key(KEV_UP);
	an.err = E_OK;
	row_is(SVC_VGA_ROW_CLOCK, 50u);
	change_key(KEV_UP);
	EXPECT(an.row[SVC_VGA_ROW_CLOCK] == 51u && an.puts == 2u, "clock %u",
	       an.row[SVC_VGA_ROW_CLOCK]);
	change_key(KEV_OK);
	row_is(SVC_VGA_ROW_CLOCK, 51u);
	to_row(SVC_VGA_ROW_COLOUR);
	change_key(KEV_RIGHT);
	EXPECT(an.row[SVC_VGA_ROW_COLOUR] == MENU_ACTION_RUNS, "the levels, by RIGHT");
	/* RGB range acts on this input too: one value for both pages */
	EXPECT(board_menu_pages[BOARD_MENU_PAGE_VGA].rows[SVC_VGA_ROWS].slot ==
		       board_menu_pages[BOARD_MENU_PAGE_COLOUR].rows[0].slot,
	       "one value for the RGB range of both pages");
	/* the picture goes: the page keeps its numbers and takes no key */
	an.on = false;
	idle((SVC_VGA_ROWS + 2u) * KEY_DEBOUNCE_PERIOD_MS);
	row_is(SVC_VGA_ROW_H, 50u);
	to_row(SVC_VGA_ROW_H);
	change_key(KEV_LEFT);
	row_is(SVC_VGA_ROW_H, 50u);
	sample(KEV_MENU);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	/* and Source is the plain page again */
	open_page(BOARD_MENU_PAGE_COLOUR);
	EXPECT(osd_menu_row() == 0u, "at the top: %u", osd_menu_row());
	sample(KEV_MENU);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
}
#else
static void test_vga_page(void)
{
}
#endif

static void test_store_keys(void)
{
	uint8_t s;

	store_puts = 0u;
	s = slot_of(MENU_USE_BRIGHTNESS);
	EXPECT(s < BOARD_MENU_SLOTS, "%s", "every menu has Brightness (the quick card)");
	key_put(s, 37u);
	EXPECT(store_puts == 1u && put_id == SV_BRIGHTNESS && put_v == 37u && put_src == SV_SRC_KEY,
	       "brightness to the store as a key change: %u %u %u", put_id, put_v, put_src);
	/* a store not read yet: the backlight takes the value all the same, the menu keeps it */
	put_ret = E_BUSY;
	bl_pct = 0xFFu;
	(void)osd_menu_set_value(s, 38u);
	EXPECT(values_put(s) == E_OK && bl_pct == 38u && osd_menu_value(s) == 38u, "E_BUSY: %u",
	       bl_pct);
	/* the services read these two from the store, so the menu does not show what it refused */
	EXPECT(values_put(slot_of(MENU_USE_ROCKER)) == E_BUSY &&
		       values_put(slot_of(MENU_USE_POWER_SAVING)) == E_BUSY,
	       "%s", "rocker and power saving follow the store's refusal");
	put_ret = E_OK;
	/* Notifications: two stores; Off keeps no delay row, so On comes back without it */
	s = slot_of(MENU_USE_SIGNAL_CARD);
	key_put(s, MENU_VAL_SIGNAL_CARD_ON_DELAY);
	EXPECT(store[SV_SIGNAL_INFO] == STORE_ON && store[SV_SIGNAL_DELAY] == STORE_ON,
	       "On + delay: %u %u", store[SV_SIGNAL_INFO], store[SV_SIGNAL_DELAY]);
	key_put(s, MENU_VAL_SIGNAL_CARD_OFF);
	EXPECT(store[SV_SIGNAL_INFO] == STORE_OFF && store[SV_SIGNAL_DELAY] == STORE_OFF,
	       "Off: %u %u", store[SV_SIGNAL_INFO], store[SV_SIGNAL_DELAY]);
	key_put(s, MENU_VAL_SIGNAL_CARD_ON);
	EXPECT(store[SV_SIGNAL_INFO] == STORE_ON && store[SV_SIGNAL_DELAY] == STORE_OFF &&
		       put_src == SV_SRC_KEY,
	       "On: %u %u", store[SV_SIGNAL_INFO], store[SV_SIGNAL_DELAY]);
	s = slot_of(MENU_USE_ORIENTATION);
	if (s < BOARD_MENU_SLOTS) {
		key_put(s, MENU_VAL_ORIENTATION_180);
		EXPECT(put_id == SV_ORIENTATION && put_v == MENU_VAL_ORIENTATION_180, "orient %u",
		       put_v);
		orient_ret = E_ARG;
		key_put(s, MENU_VAL_ORIENTATION_90);
		EXPECT(put_id == 0xFFu, "%s", "a refused orientation is not stored");
		orient_ret = E_OK;
		key_put(s, MENU_VAL_ORIENTATION_0);
	}
	s = slot_of(MENU_USE_OSD_POSITION);
	if (s < BOARD_MENU_SLOTS) {
		key_put(s, 8u);
		EXPECT(put_id == SV_OSD_POSITION && put_v == 8u && place_asked == 8u,
		       "position %u %u", put_v, place_asked);
		key_put(s, OSD_PG_PLACE_DEFAULT);
	}
	s = slot_of(MENU_USE_OSD_BLEND);
	if (s < BOARD_MENU_SLOTS) {
		key_put(s, MENU_VAL_OSD_BLEND_OFF);
		EXPECT(put_id == SV_OSD_BLEND && put_v == 0u && blend_asked == 0u, "blend Off: %u",
		       put_v);
		key_put(s, MENU_VAL_OSD_BLEND_LOW);
		EXPECT(put_id == SV_OSD_BLEND && put_v == 2u && blend_asked == 2u, "blend Low: %u",
		       put_v);
		key_put(s, MENU_VAL_OSD_BLEND_HIGH);
		EXPECT(put_id == SV_OSD_BLEND && put_v == 1u && blend_asked == 1u, "blend High: %u",
		       put_v);
	}
	s = slot_of(MENU_USE_ROCKER);
	key_put(s, MENU_VAL_ROCKER_REVERSED);
	EXPECT(put_id == SV_ROCKER && put_v == 1u, "rocker Reversed: %u", put_v);
	key_put(s, MENU_VAL_ROCKER_NORMAL);
	EXPECT(put_id == SV_ROCKER && put_v == 0u, "rocker Normal: %u", put_v);
	s = slot_of(MENU_USE_POWER_SAVING);
	key_put(s, MENU_VAL_POWER_SAVING_OFF);
	EXPECT(put_id == SV_POWER_SAVING && put_v == STORE_OFF, "saving Off: %u", put_v);
	key_put(s, MENU_VAL_POWER_SAVING_ON);
	EXPECT(put_id == SV_POWER_SAVING && put_v == STORE_ON, "saving On: %u", put_v);
	s = slot_of(MENU_USE_INPUT_SEL);
	if (s < BOARD_MENU_SLOTS) {
		key_put(s, SVC_INPUT_AUTO);
		EXPECT(put_id == 0xFFu, "%s",
		       "the DP input select is a request, not a store value");
	}
}

static void test_store_values(void)
{
	/* by the stores signal_info + 2 x signal_delay */
	static const uint8_t card[] = { MENU_VAL_SIGNAL_CARD_OFF, MENU_VAL_SIGNAL_CARD_ON,
					MENU_VAL_SIGNAL_CARD_OFF, MENU_VAL_SIGNAL_CARD_ON_DELAY };
	uint8_t s;

	store[SV_BRIGHTNESS] = 42u;
	store[SV_ORIENTATION] = MENU_VAL_ORIENTATION_180;
	store_puts = 0u;
	bright = 0xFFu;
	bl_pct = 0xFFu;
	orient_asked = 0xFFu;
	menu_svc.draw = 0u;
	svc_menu_values();
	EXPECT(store_puts == 0u, "%s", "a store value never goes back to the store (BLD.DDC)");
	EXPECT(osd_menu_value(slot_of(MENU_USE_BRIGHTNESS)) == 42u && bright == 42u &&
		       bl_pct == 42u,
	       "brightness from the store: %u %u", bright, bl_pct);
	EXPECT(menu_svc.draw & MENU_DRAW_VALUES, "%s", "the shown page draws the new values");
	s = slot_of(MENU_USE_ORIENTATION);
	if (s < BOARD_MENU_SLOTS)
		EXPECT(osd_menu_value(s) == MENU_VAL_ORIENTATION_180 &&
			       orient_asked == MENU_VAL_ORIENTATION_180,
		       "orientation %u", orient_asked);
	for (s = 0u; s < ARRAY_LEN(card); s++) {
		store[SV_SIGNAL_INFO] = s & 1u;
		store[SV_SIGNAL_DELAY] = s >> 1u;
		svc_menu_values();
		EXPECT(osd_menu_value(slot_of(MENU_USE_SIGNAL_CARD)) == card[s], "card %u: %u", s,
		       osd_menu_value(slot_of(MENU_USE_SIGNAL_CARD)));
		EXPECT(card_on == (int)(s & 1u) && (s != 3u || card_dly == 1), "card %u: OSD %d %d",
		       s, card_on, card_dly);
	}
	EXPECT(store_puts == 0u, "%s", "still nothing back to the store");
	/* the position and the blend (DDC/CI, the load at boot): their consumers take them */
	store[SV_OSD_POSITION] = 6u;
	store[SV_OSD_BLEND] = STORE_OFF;
	svc_menu_values();
	EXPECT(place_asked == 6u && osd_menu_value(slot_of(MENU_USE_OSD_POSITION)) == 6u,
	       "position from the store: %u", place_asked);
	EXPECT(blend_asked == 0u &&
		       osd_menu_value(slot_of(MENU_USE_OSD_BLEND)) == MENU_VAL_OSD_BLEND_OFF,
	       "blend from the store: %u", blend_asked);
	store[SV_OSD_BLEND] = 2u; /* Low */
	svc_menu_values();
	EXPECT(blend_asked == 2u &&
		       osd_menu_value(slot_of(MENU_USE_OSD_BLEND)) == MENU_VAL_OSD_BLEND_LOW,
	       "blend Low from the store: %u", blend_asked);
	store[SV_ROCKER] = 1u;
	store[SV_POWER_SAVING] = STORE_OFF;
	svc_menu_values();
	EXPECT(osd_menu_value(slot_of(MENU_USE_ROCKER)) == MENU_VAL_ROCKER_REVERSED &&
		       osd_menu_value(slot_of(MENU_USE_POWER_SAVING)) == MENU_VAL_POWER_SAVING_OFF,
	       "%s", "rocker and power saving from the store");
	store[SV_POWER_SAVING] = STORE_ON;
	svc_menu_values();
	EXPECT(osd_menu_value(slot_of(MENU_USE_POWER_SAVING)) == MENU_VAL_POWER_SAVING_ON, "%s",
	       "power saving On from the store");
	EXPECT(store_puts == 0u, "%s", "none goes back to the store");
	/* nothing changed: no consumer call */
	bl_pct = 0xFFu;
	orient_asked = 0xFFu;
	svc_menu_values();
	EXPECT(bl_pct == 0xFFu && orient_asked == 0xFFu, "%s", "same values: no consumer call");
	/* a refused orientation keeps the menu's value */
	s = slot_of(MENU_USE_ORIENTATION);
	if (s < BOARD_MENU_SLOTS) {
		orient_ret = E_ARG;
		store[SV_ORIENTATION] = MENU_VAL_ORIENTATION_90;
		svc_menu_values();
		EXPECT(osd_menu_value(s) == MENU_VAL_ORIENTATION_180, "%s",
		       "refused: old value kept");
		orient_ret = E_OK;
	}
}

#if MENU_USE_LED_PICTURE != MENU_USE_ABSENT
/*
 * the page Status lights (spec/led_menu.md "Page and rows"): the rows start at the store's choices;
 * a key change goes to the store as id SV_LED_MENU + its field and to no other row; a refusal
 * reaches the caller; a store change comes in by svc_menu_values() without a put
 */
static void test_led_rows(void)
{
	static const uint8_t uses[] = { MENU_USE_LED_BRIGHTNESS, MENU_USE_LED_NO_PICTURE,
					MENU_USE_LED_PICTURE };
	uint8_t s;
	uint8_t i;
	uint8_t n = 0u;

	for (s = 0u; s < BOARD_MENU_SLOTS; s++) {
		if (store_row(s) < SV_LED_MENU || store_row(s) == SV_NONE)
			continue;
		n++;
		EXPECT(osd_menu_value(s) == led_f[store_row(s) - SV_LED_MENU] &&
			       osd_menu_value(s) == board_menu_init[s],
		       "LED slot %u starts at the store's choice = menu.tsv default", s);
	}
	EXPECT(n == LED_MF_COUNT, "three value slots: %u", n);
	for (i = 0u; i < ARRAY_LEN(uses); i++) {
		s = slot_of(uses[i]);
		led_puts = 0u;
		store_puts = 0u;
		(void)osd_menu_set_value(s, 1u);
		EXPECT(values_put(s) == E_OK && led_put_f == i && led_put_v == 1u &&
			       led_puts == 1u && store_puts == 0u,
		       "LED row %u: one put (%u, %u)", i, led_put_f, led_put_v);
		led_put_ret = E_BUSY;
		EXPECT(values_put(s) == E_BUSY, "LED row %u: the refusal reaches the caller", i);
		led_put_ret = E_OK;
	}
	/* the store changed (DEBUG set, load): the menu follows, nothing goes back */
	led_puts = 0u;
	led_f[LED_MF_BRIGHTNESS] = LED_BR_20;
	led_f[LED_MF_PICTURE] = LED_CH_OFF;
	svc_menu_values();
	EXPECT(osd_menu_value(slot_of(MENU_USE_LED_BRIGHTNESS)) == LED_BR_20 &&
		       osd_menu_value(slot_of(MENU_USE_LED_PICTURE)) == LED_CH_OFF &&
		       led_puts == 0u,
	       "%s", "store values in, no put");
	EXPECT(store_row(slot_of(MENU_USE_BRIGHTNESS)) == SV_BRIGHTNESS, "%s",
	       "the display's Brightness is no LED row");
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
}

/*
 * the LEDs show the look of the rows With picture and No picture while the cursor is there, the
 * monitor's own on every other row and page and after every way out. The USER's path of BL-659: the
 * press that opened the page, given again, and less light change no colour
 */
static void test_led_page(void)
{
	uint8_t way;
	uint8_t row;

	for (way = 0u; way < 3u; way++) {
		led_f[LED_MF_BRIGHTNESS] = LED_BR_100;
		led_f[LED_MF_PICTURE] = LED_CH_GREEN;
		led_f[LED_MF_NO_PICTURE] = LED_CH_RED;
		svc_menu_values();
		open_page(BOARD_MENU_PAGE_LED);
		EXPECT(led_look_now == SVC_LED_OWN, "%s", "the page opens: the LEDs as they were");
		led_puts = 0u;
		change_key(KEV_RIGHT);
		change_key(KEV_OK);
		change_key(KEV_DOWN);
		EXPECT(led_put_f == LED_MF_BRIGHTNESS && led_f[LED_MF_BRIGHTNESS] == LED_BR_50 &&
			       led_look_now == SVC_LED_OWN,
		       "less light: brightness %u", led_f[LED_MF_BRIGHTNESS]);
		change_key(KEV_DOWN);
		change_key(KEV_DOWN); /* at its end: it does not go round to 100 % */
		change_key(KEV_OK);
		EXPECT(led_f[LED_MF_BRIGHTNESS] == LED_BR_20 &&
			       led_f[LED_MF_PICTURE] == LED_CH_GREEN &&
			       led_f[LED_MF_NO_PICTURE] == LED_CH_RED,
		       "least light, the colours stay: %u", led_f[LED_MF_BRIGHTNESS]);
		change_key(KEV_DOWN);
		EXPECT(led_look_now == SVC_LED_PICTURE, "%s", "on the row With picture");
		change_key(KEV_DOWN);
		EXPECT(led_look_now == SVC_LED_NO_PICTURE, "%s", "on the row No picture");
		change_key(KEV_OK);
		change_key(KEV_DOWN);
		EXPECT(led_put_f == LED_MF_NO_PICTURE && led_f[LED_MF_NO_PICTURE] == LED_CH_OFF &&
			       led_look_now == SVC_LED_NO_PICTURE,
		       "%s", "a change there: its look still");
		row = osd_menu_row();
		if (way == 0u) {
			change_key(KEV_BACK); /* the change, then the page */
			EXPECT(led_look_now == SVC_LED_NO_PICTURE, "%s", "the change ended");
			change_key(KEV_BACK);
		} else if (way == 1u) {
			sample(KEV_CLOSE);
		} else {
			idle(KEY_IDLE_CLOSE_MS + 5u * KEY_DEBOUNCE_PERIOD_MS);
			EXPECT(led_look_now == SVC_LED_OWN, "%s", "closed by itself");
			/* the next press opens the same row: its look again */
			change_key(KEV_OK);
			EXPECT(osd_menu_page() == BOARD_MENU_PAGE_LED && osd_menu_row() == row &&
				       led_look_now == SVC_LED_NO_PICTURE,
			       "%s", "open again");
			change_key(KEV_DOWN); /* the row Back */
		}
		EXPECT(led_look_now == SVC_LED_OWN, "way %u out: the monitor's own look", way);
		sample(KEV_CLOSE);
		idle(5u * KEY_DEBOUNCE_PERIOD_MS);
		EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "closed");
	}
	open_page(BOARD_MENU_PAGE_PICTURE);
	change_key(KEV_DOWN);
	EXPECT(led_look_now == SVC_LED_OWN, "%s", "another page: the LEDs stay");
	sample(KEV_CLOSE);
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
}
#else
/* the menu of a board without LEDs (BOARD_LEDS 0): no row has a field of the LED values */
static void test_led_rows(void)
{
	uint8_t s;

	EXPECT(BOARD_MENU_PAGE_LED >= BOARD_MENU_PAGES, "%s", "no LED page");
	for (s = 0u; s < BOARD_MENU_SLOTS; s++)
		EXPECT(store_row(s) < SV_LED_MENU || store_row(s) == SV_NONE,
		       "slot %u is an LED row", s);
}

/* the LED service hears nothing from any page, a store change or the way out */
static void test_led_page(void)
{
	uint8_t p;

	led_puts = 0u;
	for (p = 1u; p < BOARD_MENU_PAGES; p++) {
		open_page(p);
		svc_menu_values();
		sample(KEV_BACK);
		sample(KEV_CLOSE);
		idle(5u * KEY_DEBOUNCE_PERIOD_MS);
		EXPECT(osd_menu_state() == MENU_ST_CLOSED, "page %u closed", p);
	}
	EXPECT(led_look_now == SVC_LED_OWN && led_puts == 0u, "look %u, %u puts", led_look_now,
	       led_puts);
}
#endif

/* the store's values come in before svc_menu_start() only through the event of svc_menu_start() */
static void test_store_before_start(void)
{
	menu_svc.up = false;
	store[SV_BRIGHTNESS] = 7u;
	bl_pct = 0xFFu;
	svc_menu_values();
	EXPECT(bl_pct == 0xFFu, "%s", "no consumer before the start");
	start();
	EXPECT(osd_menu_value(slot_of(MENU_USE_BRIGHTNESS)) == 7u && bl_pct == 7u,
	       "the start takes a loaded store: %u", bl_pct);
}

/*
 * (Orientation did nothing on the release image): OK on EVERY enabled row of the
 * firmware menu does something the user sees: a value row and a picture enum enter their edit state
 * in the OSD (spec/keys/README.md "Compact edit"), DOWN takes the next choice, every one of them
 * over a full round; a choice its consumer refuses is skipped (a release build: Orientation 90 /
 * 270), never a silent press; a row in force at the press asks its consumer at the ending OK only
 */
#define TEST_ROWS 32u /* rows of one page this test keeps track of */

/* the consumer of row @r has choice @v: the ones this file can ask */
static void choice_there(uint8_t r, const struct menu_row CODE *d, uint8_t v)
{
	uint8_t use = board_menu_use[d->slot];

	if (use == MENU_USE_ORIENTATION)
		EXPECT(!((orient_refuse >> v) & 1u) && orient_asked == v,
		       "row %u: orientation %u is one the OSD took", r, v);
	else if (use == MENU_USE_OSD_POSITION)
		EXPECT(put_id == SV_OSD_POSITION && put_v == v && place_asked == v,
		       "row %u: position %u to the store and the OSD", r, put_v);
	else if (use == MENU_USE_COLOUR)
		EXPECT(put_id == SV_COLOUR && put_v == preset_of[v] && choice_asked == v,
		       "row %u: preset %u to the store and the OSD", r, put_v);
	else if (use == MENU_USE_SHARPNESS || use == MENU_USE_INPUT_RANGE || use == MENU_USE_GAMMA)
		EXPECT(put_id == board_menu_store[d->slot] && put_v == v,
		       "row %u: choice %u to the store", r, put_v);
	else if (use == MENU_USE_ASPECT)
		EXPECT(aspect_set == aspect_id[v], "row %u: aspect %u at the display", r,
		       aspect_set);
	else if (use == MENU_USE_INPUT_SEL)
		EXPECT(!INPUT_TAKEN || input_asked == v, "row %u: input %u asked", r, input_asked);
}

/* Orientation with 90 and 270 refused, and with every other choice refused */
static void walk_orientation(uint8_t r, const struct menu_row CODE *d)
{
	/*
	 * the value record of the page program is on this row: without it the row keeps its built
	 * 0° (osd3 orient-label F3)
	 */
	EXPECT(osd_row(r) == OSD_PG_ROW_OSD_ROTATION, "row %u: OSD row %u, the record's %u", r,
	       osd_row(r), OSD_PG_ROW_OSD_ROTATION);
	/* LEFT from 0 steps down in the list: 270 refused, so 180 */
	(void)osd_menu_set_value(d->slot, MENU_VAL_ORIENTATION_0);
	change_key(KEV_LEFT);
	EXPECT(osd_menu_value(d->slot) == MENU_VAL_ORIENTATION_180 &&
		       orient_asked == MENU_VAL_ORIENTATION_180,
	       "row %u: LEFT from 0 takes 180 (%u)", r, osd_menu_value(d->slot));
	change_key(KEV_RIGHT);
	EXPECT(osd_menu_value(d->slot) == MENU_VAL_ORIENTATION_0, "row %u: %s", r,
	       "RIGHT from 180 takes 0");
	/* only 0 taken: the step keeps 0, and the tries end */
	orient_refuse = (uint8_t)~(1u << MENU_VAL_ORIENTATION_0);
	change_key(KEV_OK);
	change_key(KEV_DOWN);
	EXPECT(osd_menu_value(d->slot) == MENU_VAL_ORIENTATION_0 &&
		       osd_menu_state() == MENU_ST_EDIT,
	       "row %u: no other choice taken: stays 0 (%u)", r, osd_menu_value(d->slot));
	change_key(KEV_OK);
	orient_refuse =
		(uint8_t)((1u << MENU_VAL_ORIENTATION_90) | (1u << MENU_VAL_ORIENTATION_270));
}

/*
 * every choice of row @r: OK starts the change and takes nothing, DOWN steps, OK ends it. An amount
 * stops at its ends: there and back again
 */
static void walk_choices(uint8_t r, const struct menu_row CODE *d)
{
	bool press = (d->flags & MENU_AT_PRESS) != 0u;
	/* a DEBUG DP image has no picture for HDR: the row refuses it; an Input nobody takes */
	bool dead = colour_dead(board_menu_store[d->slot]) ||
		    (!INPUT_TAKEN && board_menu_use[d->slot] == MENU_USE_INPUT_SEL);
	uint8_t old = osd_menu_value(d->slot);
	bool amount = (d->flags & MENU_AMOUNT) != 0u;
	uint8_t key = KEV_DOWN;
	uint8_t puts;
	uint8_t v;
	uint8_t i;

	for (i = 0u; i <= (amount ? 2u * d->max : d->max); i++) {
		if (i == 0u || press) {
			change_key(KEV_OK);
			EXPECT(osd_menu_state() == MENU_ST_EDIT && osd_menu_value(d->slot) == old,
			       "row %u: OK starts the change (state %u, value %u)", r,
			       osd_menu_state(), osd_menu_value(d->slot));
		}
		v = osd_menu_value(d->slot);
		aspect_set = 0xFFu;
		puts = (uint8_t)store_puts;
		if (amount && (v == 0u || v == d->max))
			key = v == 0u ? KEV_UP : KEV_DOWN;
		change_key(key);
		EXPECT((osd_menu_value(d->slot) != v) == (press || !dead) || d->max == 0u,
		       "row %u: step %u changes the choice (stays %u)", r, i, v);
		/* the page's row shows the choice taken (STYLE.md No silent choice) */
		EXPECT(osd_val[osd_row(r)] == osd_menu_value(d->slot),
		       "row %u: OSD row %u shows choice %u, not %u", r, osd_row(r),
		       osd_val[osd_row(r)], osd_menu_value(d->slot));
		EXPECT(edit_mode_osd == ((d->flags & MENU_PIC_ITEM) ? SVC_OSD_EDIT_COMPACT :
								      SVC_OSD_EDIT_ON),
		       "row %u: edit mode %u", r, edit_mode_osd);
		if (press) {
			EXPECT((uint8_t)store_puts == puts, "row %u: a step asks nothing", r);
			change_key(KEV_OK);
			EXPECT((osd_menu_value(d->slot) != v) == !dead &&
				       osd_val[osd_row(r)] == osd_menu_value(d->slot),
			       "row %u: in force at the OK (%u)", r, osd_menu_value(d->slot));
			old = osd_menu_value(d->slot);
		}
		if (d->max != 0u)
			choice_there(r, d, osd_menu_value(d->slot));
	}
	if (!press)
		change_key(KEV_OK);
	EXPECT(osd_menu_state() == MENU_ST_LIST && edit_mode_osd == SVC_OSD_EDIT_OFF,
	       "row %u: OK ends the change", r);
	if (press && d->max != 0u) {
		/* left with BACK: the value in force shows again, nobody was asked */
		puts = (uint8_t)store_puts;
		change_key(KEV_OK);
		change_key(KEV_DOWN);
		change_key(KEV_BACK);
		EXPECT(osd_menu_value(d->slot) == old && osd_val[osd_row(r)] == old &&
			       (uint8_t)store_puts == puts && osd_menu_state() == MENU_ST_LIST,
		       "row %u: BACK takes nothing (%u, shows %u)", r, osd_menu_value(d->slot),
		       osd_val[osd_row(r)]);
	}
	if (board_menu_use[d->slot] == MENU_USE_ORIENTATION)
		walk_orientation(r, d);
}

static void walk_page(void)
{
	uint8_t page = osd_menu_page();
	const struct menu_row CODE *d;
	uint8_t seen[TEST_ROWS];
	uint8_t rows = 0u;
	uint8_t r;
	uint8_t k;
	uint8_t i;
	unsigned int e;
	bool all;

	memset(seen, 0, sizeof(seen));
	for (;;) {
		r = osd_menu_row();
		if (r == MENU_NO_ROW || r >= TEST_ROWS || seen[r])
			break;
		seen[r] = 1u;
		rows++;
		d = &board_menu_pages[osd_menu_page()].rows[r];
		EXPECT(!d->disabled, "row %u: the cursor stops on enabled rows only", r);
		if (d->kind == MENU_ROW_ENUM) {
			walk_choices(r, d);
		} else if (d->kind == MENU_ROW_PAGE) {
			/* OK opens its page, every row there; BACK is back on the page row */
			sample(KEV_OK);
			idle(3u * KEY_DEBOUNCE_PERIOD_MS);
			EXPECT(osd_menu_page() == d->page &&
				       page_asked == board_menu_osd_page[d->page],
			       "row %u: OK opens page %u (OSD page %u)", r, osd_menu_page(),
			       page_asked);
			walk_page();
			sample(KEV_BACK);
			idle(3u * KEY_DEBOUNCE_PERIOD_MS);
			EXPECT(osd_menu_page() == page && osd_menu_row() == r &&
				       page_asked == board_menu_osd_page[page],
			       "row %u: back on it (%u)", r, osd_menu_row());
		} else if (d->kind == MENU_ROW_BACK) {
			/* OK goes back like BACK; in again: on the first row, so UP is this one */
			sample(KEV_OK);
			idle(3u * KEY_DEBOUNCE_PERIOD_MS);
			EXPECT(osd_menu_page() == opener(page) &&
				       page_asked == board_menu_osd_page[opener(page)],
			       "row %u: OK goes back (page %u)", r, osd_menu_page());
			sample(KEV_OK);
			idle(3u * KEY_DEBOUNCE_PERIOD_MS);
			EXPECT(osd_menu_page() == page, "row %u: in again (%u)", r,
			       osd_menu_page());
			sample(KEV_UP);
			EXPECT(osd_menu_row() == r, "row %u: on it again (%u)", r, osd_menu_row());
		} else if (d->kind == MENU_ROW_CONFIRM) {
			/* OK asks and the row says so, the second OK acts and it is idle again */
			all = d->slot == slot_of(MENU_USE_SETTINGS_RESET);
			e = resets;
			for (i = 1u; i <= 2u; i++) {
				store_puts = 0u;
				sample(KEV_OK);
				idle(3u * KEY_DEBOUNCE_PERIOD_MS);
				EXPECT(osd_menu_value(d->slot) == (i & 1u) &&
					       osd_val[osd_row(r)] == (i & 1u) &&
					       resets == e + (all ? i - 1u : 0u) &&
					       (store_puts != 0u) == (!all && i == 2u),
				       "row %u: OK %u: shows %u, resets %u, puts %u", r, i,
				       osd_val[osd_row(r)], resets - e, store_puts);
			}
			store_puts = 0u;
			/* asked and left: idle again on the page too, nothing done */
			sample(KEV_OK);
			idle(3u * KEY_DEBOUNCE_PERIOD_MS);
			EXPECT(osd_val[osd_row(r)] == 1u, "row %u: asked again", r);
			sample(KEV_DOWN);
			idle(3u * KEY_DEBOUNCE_PERIOD_MS);
			EXPECT(osd_val[osd_row(r)] == 0u && resets == e + (all ? 1u : 0u) &&
				       store_puts == 0u,
			       "row %u: left: shows %u", r, osd_val[osd_row(r)]);
			sample(KEV_UP);
		} else if (d->kind == MENU_ROW_EXIT) {
			e = hides;
			sample(KEV_OK);
			EXPECT(osd_menu_state() == MENU_ST_CLOSED && hides == e + 1u,
			       "row %u: OK closes the menu", r);
			sample(KEV_OK); /* open again: on the first row, so UP is this one */
			sample(KEV_UP);
			EXPECT(osd_menu_row() == r, "row %u: back on it (%u)", r, osd_menu_row());
		} else {
			e = edits;
			sample(KEV_OK);
			idle(3u * KEY_DEBOUNCE_PERIOD_MS);
			EXPECT(osd_menu_state() == MENU_ST_EDIT && edits > e &&
				       edit_mode_osd != SVC_OSD_EDIT_OFF,
			       "row %u: OK opens the edit state in the OSD (state %u, mode %u)", r,
			       osd_menu_state(), edit_mode_osd);
			sample(KEV_BACK);
			idle(3u * KEY_DEBOUNCE_PERIOD_MS);
			EXPECT(osd_menu_state() == MENU_ST_LIST &&
				       edit_mode_osd == SVC_OSD_EDIT_OFF,
			       "row %u: BACK leaves the edit state", r);
		}
		sample(KEV_DOWN);
		idle(2u * KEY_DEBOUNCE_PERIOD_MS);
	}
	k = 0u;
	d = board_menu_pages[osd_menu_page()].rows;
	for (r = 0u; r < board_menu_pages[osd_menu_page()].count; r++)
		k = (uint8_t)(k + (d[r].disabled || d[r].kind == MENU_ROW_LINE ? 0u : 1u));
	EXPECT(rows == k, "page %u: every enabled row visited: %u of %u", page, rows, k);
	pages_walked |= 1u << page;
}

static void test_every_row(void)
{
	orient_refuse =
		(uint8_t)((1u << MENU_VAL_ORIENTATION_90) | (1u << MENU_VAL_ORIENTATION_270));
	sample(KEV_OK);
	idle(5u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_LIST, "%s", "OK opens the menu");
	walk_page();
	EXPECT((pages_walked | STAND_IN_PAGES) == (1u << BOARD_MENU_PAGES) - 1u,
	       "pages walked %x of %u", pages_walked, BOARD_MENU_PAGES);
	sample(KEV_MENU);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "MENU closes");
	orient_refuse = 0u;
	idle(KEY_IDLE_CLOSE_MS);
}

/*
 * the page Sound and the row Volume (spec/osd/menu_audio.tsv; every menu but the one of LAB images
 * has them): the page row on the page Settings opens it, every row goes to the store as a key
 * change, the store's values (DDC/CI) come back to the page, every stored output but On shows Off,
 * a refused put keeps the old value, the Back row and a held press go back to the row that opened
 * it, the idle time closes
 */
#ifdef BOARD_MENU_PAGE_AUDIO
static void audio_open(void)
{
	open_page(BOARD_MENU_PAGE_AUDIO);
	EXPECT(page_asked == OSD_PG_PAGE_AUDIO, "OSD page %u", page_asked);
}

/* the last put was @id = @v as a key change, and the page's row @r shows menu value @m */
static void audio_took(uint8_t r, uint8_t id, uint8_t v, uint8_t m)
{
	EXPECT(put_id == id && put_v == v && put_src == SV_SRC_KEY, "row %u: put %u = %u from %u",
	       r, put_id, put_v, put_src);
	EXPECT(osd_menu_row() == r && osd_val[osd_row(r)] == m, "row %u (%u) shows %u, not %u", r,
	       osd_menu_row(), osd_val[osd_row(r)], m);
}

static void test_audio(void)
{
	uint8_t s_on = slot_of(MENU_USE_AUDIO);
	uint8_t s_vol = slot_of(MENU_USE_AUDIO_VOLUME);
	uint8_t s_mute = slot_of(MENU_USE_AUDIO_MUTE);
	uint8_t v;
	uint8_t r;

	EXPECT(s_on < BOARD_MENU_SLOTS && s_vol < BOARD_MENU_SLOTS && s_mute < BOARD_MENU_SLOTS,
	       "slots %u %u %u", s_on, s_vol, s_mute);
	EXPECT(board_menu_init[s_vol] == sv_default[SV_VOLUME] &&
		       board_menu_init[s_mute] == sv_default[SV_AUDIO_MUTE] &&
		       sv_max[SV_VOLUME] == 100u,
	       "%s", "the store's defaults and range");
	/* every store value but On works as Off, and shows it */
	for (v = 0u; v <= sv_max[SV_AUDIO]; v++) {
		store[SV_AUDIO] = v;
		svc_menu_values();
		EXPECT(osd_menu_value(s_on) == (v == AUD_SET_ON ? 1u : 0u), "store %u: menu %u", v,
		       osd_menu_value(s_on));
	}
	store[SV_AUDIO] = sv_default[SV_AUDIO];
	store[SV_VOLUME] = 50u;
	store[SV_AUDIO_MUTE] = 0u;
	svc_menu_values();
	audio_open();
	EXPECT(osd_val[osd_row(0u)] == 0u && osd_val[osd_row(1u)] == 0u, "page shows %u %u",
	       osd_val[osd_row(0u)], osd_val[osd_row(1u)]);
	/* Output: On, Off, On */
	for (v = 1u; v <= 3u; v++) {
		change_key(KEV_OK);
		change_key(KEV_DOWN);
		change_key(KEV_OK);
		audio_took(0u, SV_AUDIO, (v & 1u) ? AUD_SET_ON : 0u, v & 1u);
	}
	/* the store refuses: Audio stays On */
	put_ret = E_BUSY;
	change_key(KEV_OK);
	change_key(KEV_DOWN);
	change_key(KEV_OK);
	EXPECT(osd_menu_value(s_on) == 1u && osd_val[osd_row(0u)] == 1u, "refused: %u, shown %u",
	       osd_menu_value(s_on), osd_val[osd_row(0u)]);
	put_ret = E_OK;
	/* Mute, under Output */
	sample(KEV_DOWN);
	change_key(KEV_OK);
	change_key(KEV_DOWN);
	audio_took(1u, SV_AUDIO_MUTE, 1u, 1u);
	change_key(KEV_DOWN);
	audio_took(1u, SV_AUDIO_MUTE, 0u, 0u);
	change_key(KEV_OK);
	/* the Back row, then a held press: both on the row that opened the page */
	sample(KEV_DOWN);
	EXPECT(board_menu_pages[osd_menu_page()].rows[osd_menu_row()].kind == MENU_ROW_BACK, "%s",
	       "the Back row is the last one");
	sample(KEV_OK);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_page() == BOARD_MENU_PAGE_HUB &&
		       page_asked == board_menu_osd_page[BOARD_MENU_PAGE_HUB] &&
		       board_menu_pages[BOARD_MENU_PAGE_HUB].rows[osd_menu_row()].page ==
			       BOARD_MENU_PAGE_AUDIO,
	       "back on page %u row %u", osd_menu_page(), osd_menu_row());
	sample(KEV_OK);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_page() == BOARD_MENU_PAGE_AUDIO, "%s", "open again");
	sample(KEV_BACK);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_page() == BOARD_MENU_PAGE_HUB && osd_menu_state() == MENU_ST_LIST, "%s",
	       "a held press");
	sample(KEV_OK);
	idle(KEY_IDLE_CLOSE_MS + 4u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "the idle time closes the page");
	/* a minute later the next open is the first page */
	idle(KEY_RESUME_MS);
	sample(KEV_OK);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_page() == 0u, "opens on page %u", osd_menu_page());
	sample(KEV_MENU);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	/* Volume, on the first page: changed in place (no compact card), one per cent a press */
	open_row(s_vol);
	r = osd_menu_row();
	sample(KEV_OK);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_state() == MENU_ST_EDIT && !osd_menu_compact() &&
		       edit_mode_osd != SVC_OSD_EDIT_COMPACT && edit_mode_osd != SVC_OSD_EDIT_OFF,
	       "volume edit: state %u mode %u", osd_menu_state(), edit_mode_osd);
	sample(KEV_UP);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	audio_took(r, SV_VOLUME, 51u, 51u);
	/* the host sets the volume meanwhile: the page follows, nothing is put back */
	store_puts = 0u;
	store[SV_VOLUME] = 20u;
	svc_menu_values();
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_val[osd_row(r)] == 20u && store_puts == 0u, "host volume: shows %u, puts %u",
	       osd_val[osd_row(r)], store_puts);
	sample(KEV_DOWN);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	audio_took(r, SV_VOLUME, 19u, 19u);
	sample(KEV_BACK);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	EXPECT(osd_menu_page() == 0u && osd_menu_state() == MENU_ST_LIST, "%s",
	       "a held press ends the edit only");
	sample(KEV_CLOSE);
	idle(3u * KEY_DEBOUNCE_PERIOD_MS);
	store[SV_AUDIO] = sv_default[SV_AUDIO];
	store[SV_VOLUME] = sv_default[SV_VOLUME];
	svc_menu_values();
}
#else
/* no audio output: no page, no row, no store id of the audio settings */
static void test_audio(void)
{
	/* the nine every board has, and the page of the status lights on a board with LEDs */
	uint8_t pages = 9u;

#if MENU_USE_LED_PICTURE != MENU_USE_ABSENT
	pages += 1u;
#endif
#ifdef BOARD_MENU_PAGE_FIELDS
	pages += 2u; /* a board with a frame memory */
#endif

	EXPECT(slot_of(MENU_USE_AUDIO) == BOARD_MENU_SLOTS &&
		       slot_of(MENU_USE_AUDIO_VOLUME) == BOARD_MENU_SLOTS &&
		       slot_of(MENU_USE_AUDIO_MUTE) == BOARD_MENU_SLOTS &&
		       pages == BOARD_MENU_PAGES,
	       "%s", "no audio rows");
}
#endif

/* a card of the first start takes the key before the menu; its clock is the key sample */
static void test_start_card(void)
{
	start();
	start_takes = 1u;
	svc_menu_key(KEV_OK);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "the card took the press");
	start_takes = 0u;
	svc_menu_key(KEV_OK);
	EXPECT(osd_menu_state() == MENU_ST_LIST, "%s", "the menu's press");
	start_ticks = 0u;
	svc_menu_tick(1u);
	EXPECT(start_ticks == 1u, "%s", "told of each key sample");
}

/*
 * a dark display (spec/power/power.md "Keys on a dark display"): no key opens the
 * menu, changes a value or asks for the quick card; lit again the keys work
 */
static void test_dark(void)
{
	static const uint8_t evs[] = { KEV_OK,   KEV_DOWN, KEV_OK,   KEV_OK,   KEV_UP,
				       KEV_LEFT, KEV_MENU, KEV_DOWN, KEV_RIGHT };
	uint8_t was[BOARD_MENU_SLOTS];
	unsigned int n_shows = shows;
	unsigned int n_quick = quick_shows;
	unsigned int diff = 0u;
	uint8_t i;

	idle(KEY_IDLE_CLOSE_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "closed at the start");
	for (i = 0u; i < BOARD_MENU_SLOTS; i++)
		was[i] = osd_menu_value(i);
	dark = true;
	for (i = 0u; i < sizeof(evs); i++)
		sample(evs[i]);
	for (i = 0u; i < BOARD_MENU_SLOTS; i++)
		diff += osd_menu_value(i) != was[i] ? 1u : 0u;
	EXPECT(osd_menu_state() == MENU_ST_CLOSED && shows == n_shows && quick_shows == n_quick,
	       "%s", "dark: a key opens nothing");
	EXPECT(diff == 0u, "dark: %u values changed by keys", diff);
	dark = false;
	sample(KEV_OK);
	EXPECT(osd_menu_state() == MENU_ST_LIST && shows == n_shows + 1u, "%s",
	       "lit: OK opens the menu");
	/* the panel goes dark under the open menu: keys stop, the idle time closes it */
	dark = true;
	sample(KEV_DOWN);
	sample(KEV_OK);
	for (i = 0u; i < BOARD_MENU_SLOTS; i++)
		diff += osd_menu_value(i) != was[i] ? 1u : 0u;
	EXPECT(diff == 0u, "dark, menu open: %u values changed by keys", diff);
	idle(KEY_IDLE_CLOSE_MS);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "dark: the idle time closes the menu");
	dark = false;
}

/* the row Close after (spec/keys/README.md "Idle close"): each choice, Never, a dark display */
static void test_menu_time(void)
{
	static const uint16_t want[] = { 10000u, 15000u, 30000u, 60000u };
	const uint16_t p = KEY_DEBOUNCE_PERIOD_MS;
	uint8_t s = slot_of(MENU_USE_MENU_TIME);
	uint8_t v;

	EXPECT(board_menu_init[s] == 1u && sv_default[SV_MENU_TIME] == 1u &&
		       want[1] == KEY_IDLE_CLOSE_MS,
	       "%s", "15 s from the start");
	for (v = 0u; v < ARRAY_LEN(want); v++) {
		key_put(s, v);
		EXPECT(put_id == SV_MENU_TIME && put_v == v && put_src == SV_SRC_KEY,
		       "choice %u: store %u = %u", v, put_id, put_v);
		sample(KEV_OK);
		idle((uint16_t)(want[v] - 2u * p));
		EXPECT(osd_menu_state() == MENU_ST_LIST, "choice %u: open to the end", v);
		idle(3u * p);
		EXPECT(osd_menu_state() == MENU_ST_CLOSED, "choice %u: closed after its time", v);
		idle(KEY_RESUME_MS);
	}
	/* Never, chosen on the page itself: from its change on the menu stays, on its small card */
	open_row(s);
	change_key(KEV_OK);
	change_key(KEV_DOWN);
	EXPECT(osd_menu_value(s) == MENU_VAL_MENU_TIME_NEVER && store[SV_MENU_TIME] == 4u, "%s",
	       "Never is the choice after 60 s");
	for (v = 0u; v < 3u; v++)
		idle(60000u);
	EXPECT(osd_menu_state() == MENU_ST_EDIT, "%s", "Never: a change left open stays");
	change_key(KEV_OK);
	for (v = 0u; v < 3u; v++)
		idle(60000u);
	EXPECT(osd_menu_state() == MENU_ST_LIST, "%s", "Never: the page stays");
	/* a shorter time counts from the key that chose it */
	change_key(KEV_OK);
	change_key(KEV_DOWN);
	EXPECT(osd_menu_value(s) == MENU_VAL_MENU_TIME_10_S && osd_menu_state() == MENU_ST_EDIT,
	       "%s", "10 s after Never: the menu is still there");
	idle(9900u);
	EXPECT(osd_menu_state() == MENU_ST_EDIT, "%s", "10 s from the key on");
	idle(200u);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "then closed");
	idle(KEY_RESUME_MS);
	/* Never and the quick card */
	key_put(s, MENU_VAL_MENU_TIME_NEVER);
	sample(KEV_DOWN);
	EXPECT(osd_menu_state() == MENU_ST_QUICK, "%s", "the quick card");
	idle(KEY_QUICK_HIDE_MS + p);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "the quick card goes as ever");
	/* a dark display ends it: the display clock waits for a closed menu */
	for (v = MENU_VAL_MENU_TIME_60_S; v <= MENU_VAL_MENU_TIME_NEVER; v++) {
		key_put(s, v);
		sample(KEV_OK);
		idle(20000u);
		EXPECT(osd_menu_state() == MENU_ST_LIST, "choice %u: open", v);
		dark = true;
		idle(KEY_IDLE_CLOSE_MS + p);
		EXPECT(osd_menu_state() == MENU_ST_CLOSED, "choice %u: closed in the dark", v);
		dark = false;
		idle(KEY_RESUME_MS);
	}
	/* the store does not take it (not read yet): the row keeps what is stored */
	put_ret = E_BUSY;
	EXPECT(values_put(s) == E_BUSY, "%s", "refused with the store");
	put_ret = E_OK;
	/* the reset, a load */
	store[SV_MENU_TIME] = sv_default[SV_MENU_TIME];
	svc_menu_values();
	EXPECT(osd_menu_value(s) == MENU_VAL_MENU_TIME_15_S, "%s", "the store's value is taken");
	sample(KEV_OK);
	idle(KEY_IDLE_CLOSE_MS + p);
	EXPECT(osd_menu_state() == MENU_ST_CLOSED, "%s", "15 s again");
	idle(KEY_RESUME_MS);
}

int main(void)
{
	uint8_t i;

	for (i = 0u; i < SV_COUNT; i++)
		store[i] = sv_default[i];
	test_start();
	test_led_rows(); /* before test_consumers() puts 1 into every slot */
	test_quick();
	test_fade_keys();
	test_open_edit_close();
	test_exit();
	test_cursor();
	test_led_page();
	test_every_row();
	test_dark();
	test_menu_time();
	test_consumers();
	test_reset_row();
	test_group_resets();
	test_input_sync();
	test_store_keys();
	test_aspect();
	test_sharpness();
	test_contrast();
	test_colour();
	test_colour_rows();
	test_source_rows();
	test_fields_page();
	test_turn_page();
	test_vga_page();
	test_audio();
	test_store_values();
	test_store_before_start();
	test_start_card();
	return expect_summary("test_svc_menu");
}
