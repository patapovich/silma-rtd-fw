// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of svc/svc_keys.c on a board with its keys on two ADC lines (spec/keys/README.md "Keys
 * on two lines"): the board rtd2556t_97, five buttons. Every pair of samples of the two lines gives
 * the key that the factory firmware's windows give (written here a second time) or none;
 * every key gives its events; POWER switches the display off, closes the menu and never reaches it,
 * and wakes a dark display as every key; a second key on the other line gives nothing while the
 * first is held; the reset hold is MENU's.
 */
#include <stdio.h>

#include "board/rtd2556t_97/keys_cfg.h"
#include "lib/key_timing.h"
#include "lib/osd_menu.h"
#include "svc/svc_keys.c"
#include "tests/host/expect.h"

#define IDLE    0xF8u
#define SETTLE  20u /* samples that end any press and its debounce */
#define PRESS   10u /* samples of a short press */
#define SAMPLES 256u
#define EV_LIST 64u

static uint16_t now;
static uint8_t line0, line1; /* the ADC values of the two lines */
static bool lit;
static uint8_t state = MENU_ST_CLOSED;
static uint8_t got[EV_LIST];
static unsigned int n_got, resets, wakes_dark, keys_lit, offs;

void k_post(uint8_t svc, uint8_t ev)
{
	EXPECT(svc == SVC_HDMI && (ev == EV_KEY || ev == EV_POWER_KEY), "post %u / %u", svc, ev);
	if (ev == EV_POWER_KEY) {
		EXPECT(lit, "%s", "off from a dark display");
		offs++;
	} else if (lit) {
		keys_lit++;
	} else {
		wakes_dark++;
	}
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
	EXPECT(l == 0u || l == 1u, "line %u", l);
	return l == 0u ? line0 : line1;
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
	EXPECT((ev & KEV_EVENT_MASK) != KEV_POWER, "%s", "POWER reached the menu");
	if (n_got < EV_LIST)
		got[n_got] = ev;
	n_got++;
}

uint8_t svc_set_get(uint8_t id) BANKED
{
	EXPECT(id == SV_ROCKER, "setting %u", id);
	return 0u;
}

uint8_t svc_set_reset(void) BANKED
{
	resets++;
	return E_OK;
}

void svc_menu_tick(uint16_t now_ms) BANKED
{
	EXPECT(now_ms == now, "%s", "the sample's time");
}

/* @n samples of the two lines */
static void feed(uint8_t v0, uint8_t v1, unsigned int n)
{
	line0 = v0;
	line1 = v1;
	while (n--) {
		svc_keys_run(EV_TIMER);
		now = (uint16_t)(now + KEY_DEBOUNCE_PERIOD_MS);
	}
}

static void fresh(void)
{
	lit = true;
	feed(IDLE, IDLE, SETTLE);
	n_got = 0u;
	keys_lit = 0u;
	wakes_dark = 0u;
	offs = 0u;
}

/* the five keys: the factory firmware's window (first and last sample), the bit in the mask */
static const struct {
	const char *name;
	uint8_t line, lo, hi, bit, ev;
} keys[] = {
	{ "power", 1u, 0xCEu, 0xD1u, 0x01u, KEV_POWER },
	{ "menu", 0u, 0x45u, 0x54u, 0x02u, KEV_OK },
	{ "plus", 0u, 0x85u, 0x8Eu, 0x04u, KEV_UP },
	{ "minus", 0u, 0xC9u, 0xD1u, 0x08u, KEV_DOWN },
	{ "exit", 0u, 0x00u, 0x04u, 0x10u, KEV_BACK },
};

#define KEYS ARRAY_LEN(keys)

static void start(void)
{
	line0 = IDLE;
	line1 = IDLE;
	svc_keys_run(EV_START);
	EXPECT(keys_svc.err == E_OK, "board table refused: %u", keys_svc.err);
	fresh();
}

/* every sample the factory firmware takes for a key gives that key here; idle on both gives none */
static void test_windows(void)
{
	unsigned int v;
	unsigned int k;

	for (k = 0u; k < KEYS; k++) {
		for (v = keys[k].lo; v <= keys[k].hi; v++) {
			/* the converter gives codes of 8 */
			feed(IDLE, IDLE, SETTLE);
			feed(keys[k].line ? IDLE : (uint8_t)v, keys[k].line ? (uint8_t)v : IDLE,
			     PRESS);
			if (v % 8u == 0u)
				EXPECT(keys_svc.stable == keys[k].bit, "%s at %02X: mask %02X",
				       keys[k].name, v, keys_svc.stable);
		}
	}
	for (v = 0xF0u; v < SAMPLES; v++) {
		feed((uint8_t)v, (uint8_t)v, SETTLE);
		EXPECT(keys_svc.stable == 0u, "idle %02X: mask %02X", v, keys_svc.stable);
	}
}

/*
 * every pair of codes: at most one key, line 0 before line 1, and a line 1 code never read as the
 * key of line 0 with the same value
 */
static void test_pairs(void)
{
	unsigned int a;
	unsigned int b;
	uint8_t want;
	uint8_t m;

	for (a = 0u; a < SAMPLES; a += 8u) {
		for (b = 0u; b < SAMPLES; b += 8u) {
			feed(IDLE, IDLE, SETTLE);
			feed((uint8_t)a, (uint8_t)b, PRESS);
			m = keys_svc.stable;
			if (a >= 0xE8u)
				want = b >= 0xC8u && b <= 0xD8u ? 0x01u : 0u;
			else
				want = a <= 0x08u               ? 0x10u :
				       a >= 0x40u && a <= 0x58u ? 0x02u :
				       a >= 0x80u && a <= 0x90u ? 0x04u :
				       a >= 0xC8u               ? 0x08u :
								  0u;
			if (a > 0xD8u && a < 0xE8u)
				want = 0u;
			EXPECT(m == want, "lines %02X %02X: mask %02X, want %02X", a, b, m, want);
		}
	}
}

static void press(unsigned int k, unsigned int n)
{
	uint8_t v = (uint8_t)(keys[k].lo + 7u) & 0xF8u;

	feed(keys[k].line ? IDLE : v, keys[k].line ? v : IDLE, n);
}

/* one event a press with the menu closed and open; the held keys */
static void test_events(void)
{
	unsigned int k;
	uint8_t st;
	uint8_t power;

	for (st = 0u; st < 2u; st++) {
		state = st != 0u ? MENU_ST_LIST : MENU_ST_CLOSED;
		for (k = 0u; k < KEYS; k++) {
			fresh();
			power = keys_svc.ev_count[KEV_POWER];
			press(k, PRESS);
			feed(IDLE, IDLE, SETTLE);
			EXPECT(keys_lit == (keys[k].ev == KEV_POWER ? 0u : 1u) &&
				       offs == (keys[k].ev == KEV_POWER ? 1u : 0u),
			       "%s: %u posts to the receiver, %u offs", keys[k].name, keys_lit,
			       offs);
			EXPECT(keys_svc.last_ev == keys[k].ev, "%s: event %02X", keys[k].name,
			       keys_svc.last_ev);
			if (keys[k].ev == KEV_POWER)
				EXPECT(n_got == 1u && got[0] == KEV_CLOSE &&
					       keys_svc.ev_count[KEV_POWER] == power + 1u,
				       "POWER: %u menu events", n_got);
			else
				EXPECT(n_got == 1u && got[0] == keys[k].ev, "%s: %u events, %02X",
				       keys[k].name, n_got, got[0]);
		}
	}
	/* MENU held on an open menu closes it, EXIT held steps back once, plus repeats */
	fresh();
	press(1u, KEY_LONG_MS / KEY_DEBOUNCE_PERIOD_MS + PRESS);
	EXPECT(n_got == 1u && got[0] == KEV_MENU, "MENU held: %u events, %02X", n_got, got[0]);
	fresh();
	press(4u, KEY_LONG_MS / KEY_DEBOUNCE_PERIOD_MS + PRESS);
	EXPECT(n_got == 1u, "EXIT held: %u events", n_got);
	fresh();
	press(2u, KEY_LONG_MS / KEY_DEBOUNCE_PERIOD_MS + PRESS);
	EXPECT(n_got > 1u && got[1] == (KEV_UP | KEV_REPEAT), "plus held: %u events", n_got);
	state = MENU_ST_CLOSED;
}

/* a second key on the other line: nothing until all are up */
static void test_two_keys(void)
{
	fresh();
	press(0u, PRESS); /* POWER, then plus as well */
	feed(0x88u, 0xD0u, PRESS);
	feed(IDLE, IDLE, SETTLE);
	EXPECT(n_got == 1u && keys_lit == 0u && offs == 1u,
	       "POWER then plus: %u menu events, %u posts, %u offs", n_got, keys_lit, offs);
	fresh();
	press(2u, PRESS); /* plus, then POWER as well; plus let go first */
	feed(0x88u, 0xD0u, PRESS);
	feed(IDLE, 0xD0u, PRESS);
	feed(IDLE, IDLE, SETTLE);
	EXPECT(n_got == 1u && keys_lit == 1u, "plus then POWER: %u menu events, %u posts", n_got,
	       keys_lit);
}

/* in the dark every key wakes and none acts */
static void test_dark(void)
{
	unsigned int k;

	for (k = 0u; k < KEYS; k++) {
		fresh();
		lit = false;
		press(k, PRESS);
		feed(IDLE, IDLE, SETTLE);
		EXPECT(wakes_dark == 1u && n_got == 0u, "%s in the dark: %u wakes, %u events",
		       keys[k].name, wakes_dark, n_got);
	}
}

/*
 * spec/power/power.md OF1, OF3: the POWER press that switched the display off wakes nothing,
 * however long it is held and whenever the light goes; the next press wakes once and is no second
 * off when the light comes under it; the press after that is
 */
static void test_power_held(void)
{
	unsigned int late;

	for (late = 0u; late < 2u * PRESS; late++) {
		fresh();
		press(0u, PRESS);
		EXPECT(offs == 1u, "%u offs at the press", offs);
		press(0u, late); /* the light goes that much later */
		lit = false;
		press(0u, 500u);
		EXPECT(offs == 1u && wakes_dark == 0u, "held (%u late): %u offs, %u wakes", late,
		       offs, wakes_dark);
		feed(IDLE, IDLE, SETTLE);
		EXPECT(offs == 1u && wakes_dark == 0u, "let go: %u offs, %u wakes", offs,
		       wakes_dark);
		press(0u, PRESS);
		EXPECT(wakes_dark == 1u, "the next press: %u wakes", wakes_dark);
		lit = true;
		press(0u, 200u);
		feed(IDLE, IDLE, SETTLE);
		EXPECT(offs == 1u && wakes_dark == 1u && keys_lit == 0u,
		       "held into the light: %u offs, %u wakes, %u posts", offs, wakes_dark,
		       keys_lit);
		press(0u, PRESS);
		EXPECT(offs == 2u, "the press after that: %u offs", offs);
	}
	/* let go before the light goes, another key as it goes: that one wakes */
	fresh();
	press(0u, PRESS);
	feed(IDLE, IDLE, SETTLE);
	lit = false;
	press(2u, PRESS);
	EXPECT(offs == 1u && wakes_dark == 1u, "plus in the dark: %u offs, %u wakes", offs,
	       wakes_dark);
}

/* the settings reset hold at power-on: MENU and no other key */
static void test_reset(void)
{
	unsigned int k;
	uint8_t v;

	for (k = 0u; k < KEYS; k++) {
		resets = 0u;
		v = (uint8_t)(keys[k].lo + 7u) & 0xF8u;
		line0 = keys[k].line ? IDLE : v;
		line1 = keys[k].line ? v : IDLE;
		svc_keys_run(EV_START);
		press(k, KEY_RESET_HOLD_MS / KEY_DEBOUNCE_PERIOD_MS + SETTLE);
		EXPECT(resets == (keys[k].bit == 0x02u ? 1u : 0u),
		       "%s held from the start: %u resets", keys[k].name, resets);
		feed(IDLE, IDLE, SETTLE);
	}
}

int main(void)
{
	start();
	test_windows();
	test_pairs();
	test_events();
	test_two_keys();
	test_dark();
	test_power_held();
	test_reset();
	return expect_summary("test_svc_keys_lines");
}
