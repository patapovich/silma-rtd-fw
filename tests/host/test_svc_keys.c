// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of svc/svc_keys.c with the real debounce and press kinds on the board's windows: while
 * the backlight is off no key gives an event (spec/power/power.md "Keys on a dark display"), and a
 * press that began in the dark gives none later, at every distance from the light. A press on the
 * lit display gives its events; one held into the dark ends there.
 */
#include <stdio.h>

#include "lib/key_timing.h"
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

uint8_t osd_menu_state(void)
{
	return state;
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

int main(void)
{
	test_start();
	test_lit();
	test_dark_to_lit();
	test_bounce();
	test_dark_press_over();
	test_lit_to_dark();
	return expect_summary("test_svc_keys");
}
