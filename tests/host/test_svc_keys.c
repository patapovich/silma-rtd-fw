// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of svc/svc_keys.c with the real debounce and press kinds on the board's windows: while
 * the backlight is off no key gives an event (spec/power/power.md "Keys on a dark display"), and a
 * press that began in the dark gives none later, at every distance from the light. A press on the
 * lit display gives its events; one held into the dark ends there. The settings reset hold at
 * power-on (spec/keys/README.md "Settings reset at power-on"): the board's reset keys held from the
 * start for KEY_RESET_HOLD_MS ask the store once, at the first sample of that time and not one
 * before; a release, another key, a late press or any hold while the board runs never does.
 * Key wake (spec/power/power.md KW1): one EV_KEY per debounced press in the dark, at its debounce,
 * and one per event on the lit display. Rocker direction (spec/keys/README.md): Reversed swaps the
 * events of each direction pair, from the next event on, and no other event.
 */
#include <stdio.h>

#include "lib/key_timing.h"
#include "lib/osd_menu.h"
#include "svc/svc_keys.c"
#include "tests/host/expect.h"

#define IDLE    0xF8u /* nominal samples */
#define CENTRE  0x10u
#define SIDE_A  0x28u
#define SIDE_B  0x40u
#define SETTLE  20u /* samples that end any press and its debounce */
#define HOLD    (2u * (KEY_LONG_MS + KEY_REPEAT_DELAY_MS) / KEY_DEBOUNCE_PERIOD_MS)
#define EV_LIST 64u

static uint16_t now;
static uint8_t line; /* the ADC value of the key line */
static bool lit;
static uint8_t state = MENU_ST_CLOSED;
static uint8_t got[EV_LIST];
static unsigned int n_got, ticks;
static unsigned int resets;               /* svc_set_reset() calls */
static unsigned int busy;                 /* svc_set_reset() answers E_BUSY this many more times */
static unsigned int wakes_dark, keys_lit; /* EV_KEY posts to the receiver, by the light */

void k_post(uint8_t svc, uint8_t ev)
{
	EXPECT(svc == SVC_HDMI && ev == EV_KEY, "post %u / %u", svc, ev);
	if (lit)
		keys_lit++;
	else
		wakes_dark++;
}

uint16_t k_now16(void)
{
	return now;
}

void k_timer_start(uint8_t id, uint16_t ms)
{
	EXPECT(id == TMR_KEYS && ms == KEY_DEBOUNCE_PERIOD_MS, "timer %u for %u ms", id, ms);
}

void sar_adc_start(void)
{
}

uint8_t sar_adc_read(uint8_t l)
{
	EXPECT(l == BOARD_KEY_ADC_LINE, "line %u", l);
	return line;
}

bool svc_panel_bl_lit(void)
{
	return lit;
}

/* the look the service asked for last (svc_osd_press) */
static uint8_t pressed_look;

uint8_t svc_menu_early(void) BANKED
{
	return state == MENU_ST_CLOSED ? KEY_EARLY_ALL : KEY_EARLY_NO;
}

void svc_osd_press(uint8_t on) BANKED
{
	pressed_look = on;
}

void svc_menu_start(void) BANKED
{
}

void svc_menu_key(uint8_t ev) BANKED
{
	EXPECT(lit, "event %02X on a dark display", ev);
	if (n_got < EV_LIST)
		got[n_got] = ev;
	n_got++;
}

static uint8_t rocker; /* the stored setting Rocker direction */

uint8_t svc_set_get(uint8_t id) BANKED
{
	EXPECT(id == SV_ROCKER, "setting %u", id);
	return rocker;
}

uint8_t svc_set_reset(void) BANKED
{
	resets++;
	if (busy == 0u)
		return E_OK;
	busy--;
	return E_BUSY;
}

void svc_menu_tick(uint16_t now_ms) BANKED
{
	EXPECT(now_ms == now, "%s", "the sample's time");
	ticks++;
}

/* @n samples of the key line at @v */
static void feed(uint8_t v, unsigned int n)
{
	line = v;
	while (n--) {
		svc_keys_run(EV_TIMER);
		now = (uint16_t)(now + KEY_DEBOUNCE_PERIOD_MS);
	}
}

/* idle keys, the light as asked, no events kept */
static void fresh(bool on)
{
	lit = on;
	feed(IDLE, SETTLE);
	n_got = 0u;
}

static const uint8_t keys[] = { CENTRE, SIDE_A, SIDE_B };

/* the display has not been lit since the start: nothing, then the first new press works */
static void test_start(void)
{
	lit = false;
	line = CENTRE;
	svc_keys_run(EV_START);
	EXPECT(keys_svc.err == E_OK, "start error %u", keys_svc.err);
	feed(CENTRE, HOLD);
	feed(IDLE, SETTLE);
	feed(SIDE_A, HOLD);
	feed(IDLE, SETTLE);
	EXPECT(n_got == 0u, "before the first light: %u events", n_got);
	EXPECT(ticks != 0u, "%s", "the menu's time goes on in the dark");
	lit = true;
	feed(IDLE, BOARD_KEY_IDLE_SAMPLES);
	feed(CENTRE, 10u);
	EXPECT(n_got == 1u && got[0] == KEV_OK, "first lit press: %u events", n_got);
}

static void test_lit(void)
{
	uint8_t i;

	for (i = 0u; i < sizeof(keys); i++) {
		fresh(true);
		feed(keys[i], 10u);
		feed(IDLE, SETTLE);
		EXPECT(n_got == 1u, "lit, key %02X: %u events", keys[i], n_got);
	}
	fresh(true);
	feed(SIDE_A, HOLD);
	EXPECT(n_got > 2u && got[1] == (got[0] | KEV_REPEAT), "lit, held: %u events", n_got);
}

/*
 * a key pressed @before samples before the light and held for a long time after it: no event at any
 * distance, also when the light comes before the debounce ends; then a new press acts
 */
static void test_dark_to_lit(void)
{
	unsigned int before;
	uint8_t i;
	uint8_t st;

	for (st = 0u; st < 2u; st++) {
		state = st != 0u ? MENU_ST_LIST : MENU_ST_CLOSED; /* event at press / release */
		for (i = 0u; i < sizeof(keys); i++) {
			for (before = 1u; before < 12u; before++) {
				fresh(false);
				feed(keys[i], before);
				lit = true;
				feed(keys[i], HOLD);
				feed(IDLE, SETTLE);
				EXPECT(n_got == 0u, "key %02X, %u samples before the light: %u",
				       keys[i], before, n_got);
				feed(keys[i], 10u);
				feed(IDLE, SETTLE);
				EXPECT(n_got == 1u, "key %02X, new press: %u", keys[i], n_got);
			}
		}
	}
	state = MENU_ST_CLOSED;
}

/*
 * the light comes while a dark press still bounces: the line is idle for less than the release
 * debounce at and after the light, the key then held: no event
 */
static void test_bounce(void)
{
	unsigned int before;
	unsigned int gap;
	uint8_t i;

	for (i = 0u; i < sizeof(keys); i++) {
		for (before = 1u; before < 12u; before++) {
			for (gap = 1u; gap < BOARD_KEY_IDLE_SAMPLES; gap++) {
				fresh(false);
				feed(keys[i], before);
				lit = true;
				feed(IDLE, gap);
				feed(keys[i], HOLD);
				feed(IDLE, SETTLE);
				EXPECT(n_got == 0u, "key %02X, %u before, gap %u: %u events",
				       keys[i], before, gap, n_got);
			}
		}
	}
}

/* released in the dark, then pressed on the lit display at once: that press acts */
static void test_dark_press_over(void)
{
	fresh(false);
	feed(SIDE_B, HOLD);
	feed(IDLE, SETTLE);
	lit = true;
	feed(IDLE, BOARD_KEY_IDLE_SAMPLES);
	feed(SIDE_B, 10u);
	EXPECT(n_got == 1u, "pressed after the light: %u", n_got);
}

/* a press on the lit display ends when it goes dark: no repeat, long press or release event */
static void test_lit_to_dark(void)
{
	unsigned int n;
	uint8_t i;
	uint8_t st;

	for (st = 0u; st < 2u; st++) {
		state = st != 0u ? MENU_ST_LIST : MENU_ST_CLOSED;
		for (i = 0u; i < sizeof(keys); i++) {
			fresh(true);
			feed(keys[i], 10u);
			n = n_got;
			lit = false;
			feed(keys[i], 5u);
			lit = true; /* a short dark time (a retrain), the key still held */
			feed(keys[i], HOLD);
			feed(IDLE, SETTLE);
			EXPECT(n_got == n, "key %02X held over the dark: %u events after it",
			       keys[i], n_got - n);
		}
	}
	state = MENU_ST_CLOSED;
}

/* samples of the whole reset hold, of the reset window */
#define RESET_SAMPLES  (KEY_RESET_HOLD_MS / KEY_DEBOUNCE_PERIOD_MS)
#define WINDOW_SAMPLES (KEY_RESET_WINDOW_MS / KEY_DEBOUNCE_PERIOD_MS)

/* the board's reset key (BOARD_KEY_RESET_MASK) as its nominal ladder sample */
static uint8_t reset_line(void)
{
	uint8_t i;
	uint8_t k;

	for (i = 0u; i < board_key_win_count; i++) {
		if (board_key_wins[i].mask != BOARD_KEY_RESET_MASK)
			continue;
		for (k = 0u; k < sizeof(keys); k++) {
			if (keys[k] >= board_key_wins[i].lo && keys[k] <= board_key_wins[i].hi)
				return keys[k];
		}
	}
	EXPECT(false, "no window gives the reset mask %02X", BOARD_KEY_RESET_MASK);
	return IDLE;
}

/* a power-on with the line at @v: EV_START, then samples until the hold starts (at most @max) */
static unsigned int start_with_line(uint8_t v, unsigned int max)
{
	unsigned int n = 0u;

	resets = 0u;
	busy = 0u;
	n_got = 0u;
	line = v;
	svc_keys_run(EV_START);
	while (keys_svc.reset == KR_WAIT && n < max) {
		feed(v, 1u);
		n++;
	}
	return n;
}

/* held from the power-on: the store is asked at the hold's end exactly, once; no key event */
static void test_reset_hold(void)
{
	unsigned int n;
	uint8_t st;

	EXPECT(BOARD_KEY_RESET_MASK != 0u, "%s", "the bench board has a reset key");
	for (st = 0u; st < 2u; st++) {
		lit = st != 0u; /* the hold counts in the dark as well */
		n = start_with_line(reset_line(), SETTLE);
		EXPECT(keys_svc.reset == KR_HOLD, "lit %u: hold after %u samples", lit, n);
		feed(reset_line(), RESET_SAMPLES - 1u);
		EXPECT(resets == 0u, "lit %u: asked before the hold's end", lit);
		feed(reset_line(), 1u);
		EXPECT(resets == 1u && keys_svc.reset_err == E_OK, "lit %u: %u asks", lit, resets);
		feed(reset_line(), 2u * RESET_SAMPLES);
		feed(IDLE, SETTLE);
		EXPECT(resets == 1u && n_got == 0u, "lit %u: %u asks, %u events after it", lit,
		       resets, n_got);
		lit = true;
		feed(IDLE, BOARD_KEY_IDLE_SAMPLES);
		feed(reset_line(), 10u);
		feed(IDLE, SETTLE);
		EXPECT(n_got == 1u, "lit %u: a new press after the reset: %u events", st, n_got);
	}
}

/* a store not read yet: asked at every sample until it takes the reset, then never again */
static void test_reset_busy(void)
{
	(void)start_with_line(reset_line(), SETTLE);
	busy = 3u;
	feed(reset_line(), RESET_SAMPLES);
	EXPECT(resets == 1u, "first ask: %u", resets);
	feed(reset_line(), 3u);
	EXPECT(resets == 4u && keys_svc.reset_err == E_OK, "after 3 busy: %u asks", resets);
	feed(reset_line(), RESET_SAMPLES);
	EXPECT(resets == 4u, "after it was taken: %u asks", resets);
	feed(IDLE, SETTLE);
}

/* released at any sample before the hold's end: no reset, and none by a later hold either */
static void test_reset_release(void)
{
	unsigned int at;

	lit = true;
	for (at = 1u; at < RESET_SAMPLES; at += 37u) {
		(void)start_with_line(reset_line(), SETTLE);
		feed(reset_line(), at);
		feed(IDLE, BOARD_KEY_IDLE_SAMPLES - 1u);
		feed(reset_line(), 2u * RESET_SAMPLES);
		feed(IDLE, SETTLE);
		/* a bounce shorter than the release debounce is no release: the hold goes on */
		EXPECT(resets == 1u, "bounce after %u samples: %u asks", at, resets);
		(void)start_with_line(reset_line(), SETTLE);
		feed(reset_line(), at);
		feed(IDLE, BOARD_KEY_IDLE_SAMPLES);
		feed(reset_line(), 2u * RESET_SAMPLES);
		feed(IDLE, SETTLE);
		EXPECT(resets == 0u, "released after %u samples: %u asks", at, resets);
	}
	/*
	 * the release counts at its last debounce sample: released so that the mask is 0 at the
	 * hold's last sample before its end, no reset; one sample later, the reset
	 */
	(void)start_with_line(reset_line(), SETTLE);
	feed(reset_line(), RESET_SAMPLES - BOARD_KEY_IDLE_SAMPLES);
	feed(IDLE, SETTLE);
	feed(reset_line(), 2u * RESET_SAMPLES);
	feed(IDLE, SETTLE);
	EXPECT(resets == 0u, "released at the last sample before the end: %u asks", resets);
	(void)start_with_line(reset_line(), SETTLE);
	feed(reset_line(), RESET_SAMPLES - BOARD_KEY_IDLE_SAMPLES + 1u);
	feed(IDLE, SETTLE);
	EXPECT(resets == 1u, "released at the end: %u asks", resets);
}

/*
 * no reset by: another key at the power-on, the reset key pressed after the window, any key held
 * long on the running board (closed menu, list: the long press, repeats and acceleration)
 */
static void test_reset_never(void)
{
	uint8_t i;
	uint8_t st;

	lit = true;
	for (i = 0u; i < sizeof(keys); i++) {
		if (keys[i] == reset_line())
			continue;
		(void)start_with_line(keys[i], SETTLE);
		EXPECT(keys_svc.reset == KR_OFF, "key %02X at the power-on: watch on", keys[i]);
		feed(keys[i], 20u);
		feed(reset_line(), 2u * RESET_SAMPLES);
		feed(IDLE, SETTLE);
		EXPECT(resets == 0u, "key %02X first: %u asks", keys[i], resets);
	}
	(void)start_with_line(IDLE, SETTLE);
	feed(IDLE, WINDOW_SAMPLES);
	EXPECT(keys_svc.reset == KR_OFF, "%s", "idle through the window: watch on");
	feed(reset_line(), 2u * RESET_SAMPLES);
	feed(IDLE, SETTLE);
	EXPECT(resets == 0u && n_got == 1u, "pressed after the window: %u asks, %u events", resets,
	       n_got);
	for (st = 0u; st < 2u; st++) {
		state = st != 0u ? MENU_ST_LIST : MENU_ST_CLOSED;
		for (i = 0u; i < sizeof(keys); i++) {
			feed(keys[i], 3u * RESET_SAMPLES);
			feed(IDLE, SETTLE);
		}
	}
	state = MENU_ST_CLOSED;
	EXPECT(resets == 0u, "keys held on the running board: %u asks", resets);
}

/* the reset key pressed within the window after an idle start still counts (the debounce lag) */
static void test_reset_late_in_window(void)
{
	(void)start_with_line(IDLE, 1u);
	feed(IDLE, WINDOW_SAMPLES / 2u);
	line = reset_line();
	while (keys_svc.reset == KR_WAIT)
		feed(line, 1u);
	EXPECT(keys_svc.reset == KR_HOLD, "%s", "pressed inside the window: no hold");
	feed(line, RESET_SAMPLES);
	feed(IDLE, SETTLE);
	EXPECT(resets == 1u, "pressed inside the window: %u asks", resets);
}

/*
 * KW1: a debounced press in the dark tells the receiver once (no event for the menu), a bounce
 * shorter than the debounce never; each event on the lit display tells it too (KW5)
 */
static void test_key_wake(void)
{
	uint8_t i;
	unsigned int n;

	for (i = 0u; i < sizeof(keys); i++) {
		fresh(false);
		wakes_dark = 0u;
		feed(keys[i], 1u);
		feed(IDLE, SETTLE);
		EXPECT(wakes_dark == 0u, "key %02X, one sample in the dark: %u wakes", keys[i],
		       wakes_dark);
		for (n = 0u; n < HOLD && wakes_dark == 0u; n++)
			feed(keys[i], 1u);
		EXPECT(wakes_dark == 1u && n <= 10u, "key %02X: wake after %u samples", keys[i], n);
		feed(keys[i], HOLD);
		feed(IDLE, SETTLE);
		EXPECT(wakes_dark == 1u, "key %02X held in the dark: %u wakes", keys[i],
		       wakes_dark);
		feed(keys[i], 10u);
		feed(IDLE, SETTLE);
		EXPECT(wakes_dark == 2u && n_got == 0u,
		       "key %02X, second dark press: %u wakes, %u ev", keys[i], wakes_dark, n_got);
	}
	fresh(true);
	wakes_dark = 0u;
	keys_lit = 0u;
	feed(SIDE_A, HOLD);
	feed(IDLE, SETTLE);
	EXPECT(wakes_dark == 0u && keys_lit == n_got && n_got > 2u,
	       "lit, held: %u posts for %u events (%u dark)", keys_lit, n_got, wakes_dark);
}

/* Reversed: each side gives the other one's events, held too; the centre and the rest stay */
static void test_rocker(void)
{
	static const uint8_t swapped[KEV_COUNT] = {
		[KEV_MENU] = KEV_MENU,  [KEV_UP] = KEV_DOWN,     [KEV_DOWN] = KEV_UP,
		[KEV_LEFT] = KEV_RIGHT, [KEV_RIGHT] = KEV_LEFT,  [KEV_OK] = KEV_OK,
		[KEV_BACK] = KEV_BACK,  [KEV_CLOSE] = KEV_CLOSE,
	};
	uint8_t normal[sizeof(keys)];
	uint8_t i;
	uint8_t n;

	for (i = 0u; i < sizeof(keys); i++) {
		fresh(true);
		feed(keys[i], 10u);
		feed(IDLE, SETTLE);
		normal[i] = got[0];
	}
	EXPECT(normal[1] != normal[2], "the sides differ: %u", normal[1]);
	rocker = 1u;
	for (i = 0u; i < sizeof(keys); i++) {
		fresh(true);
		feed(keys[i], 10u);
		feed(IDLE, SETTLE);
		EXPECT(n_got == 1u && got[0] == swapped[normal[i]], "reversed, key %02X: %02X",
		       keys[i], got[0]);
	}
	/* a side held over the change: its repeats go on, in the new direction */
	fresh(true);
	feed(SIDE_A, HOLD);
	n = (uint8_t)n_got;
	rocker = 0u;
	feed(SIDE_A, HOLD);
	EXPECT(n > 2u && got[n - 1u] == (swapped[normal[1]] | KEV_REPEAT) && n_got > n &&
		       got[n] == (normal[1] | KEV_REPEAT),
	       "held over the change: %02X then %02X", got[n - 1u], got[n]);
	/* every event code, also those no key of this board gives */
	rocker = 1u;
	fresh(true);
	for (i = KEV_MENU; i < KEV_POWER; i++)
		act(i);
	for (i = KEV_MENU; i < KEV_POWER; i++)
		EXPECT(got[i - KEV_MENU] == swapped[i], "event %u: %u", i, got[i - KEV_MENU]);
	rocker = 0u;
	fresh(true);
}

int main(void)
{
	test_start();
	test_lit();
	test_rocker();
	test_dark_to_lit();
	test_bounce();
	test_dark_press_over();
	test_lit_to_dark();
	test_key_wake();
	test_reset_hold();
	test_reset_busy();
	test_reset_release();
	test_reset_never();
	test_reset_late_in_window();
	return expect_summary("test_svc_keys");
}
