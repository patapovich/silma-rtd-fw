// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Keys service (spec/keys/README.md): from RUN on (EV_START, posted by the clock service) reads the
 * board's AD key ladder every KEY_DEBOUNCE_PERIOD_MS, debounces it per position (lib/key_scan),
 * turns the stable mask into logical events (lib/key_event), counts them and hands them to the
 * firmware menu (svc/svc_menu.c: menu pages, quick brightness card), with the sample time at every
 * sample (idle close, card hide). POWER is counted only (no power key consumer yet). The counters
 * are the bench's idle proof (no phantom keys). While the backlight is off no press becomes an
 * event (spec/power/power.md "Keys on a dark display").
 */
#include "kernel/k.h"
#include "ip/sar_adc/sar_adc.h"
#include "keys_cfg.h"
#include "lib/key_event.h"
#include "lib/key_scan.h"
#include "lib/key_timing.h"
#include "lib/osd_menu.h"
#include "svc/svc.h"

STATIC_ASSERT(BOARD_KEY_ADC_LINE < SAR_ADC_LINES, "the key line is a SAR ADC line");

/* L12: the one state of the service; the bench reads it by symbol (DEBUG images) */
static struct {
	uint8_t err;                 /* E_* of the start (a bad board table) */
	uint8_t sample;              /* last ADC sample of the key line */
	uint8_t stable;              /* debounced pressed mask */
	uint8_t last_ev;             /* last KEV_* given, with KEV_REPEAT */
	uint8_t dark;                /* keys are dropped for this many lit idle samples more */
	uint16_t ticks;              /* samples taken (wraps): the period runs */
	uint16_t in_window;          /* samples inside a key window, debounced or not (wraps) */
	uint8_t ev_count[KEV_COUNT]; /* events per KEV_* code, saturating */
} XDATA keys_svc;

/**
 * act() - count one logical event and act on it
 * @ev: KEV_* with KEV_REPEAT
 *
 * Context: main.
 */
static void act(uint8_t ev)
{
	uint8_t code = (uint8_t)(ev & KEV_EVENT_MASK);

	keys_svc.last_ev = ev;
	if (keys_svc.ev_count[code] != U8_MAX)
		keys_svc.ev_count[code]++;
	if (code != KEV_POWER)
		svc_menu_key(ev);
}

/**
 * dark_step() - drop the keys of a dark display
 *
 * The dark time ends once the lit display has seen the key line idle for a whole release debounce:
 * a press that began in the dark gives nothing, also one not yet debounced or bouncing when the
 * light came.
 *
 * Context: main, after key_scan_step().
 */
static void dark_step(void)
{
	if (!svc_panel_bl_lit() || (keys_svc.dark != 0u && key_scan_in_window()))
		keys_svc.dark = BOARD_KEY_IDLE_SAMPLES;
	else if (keys_svc.dark != 0u)
		keys_svc.dark--;
	if (keys_svc.dark != 0u)
		key_event_drop();
}

/**
 * tick() - one key sample: re-arm the period, read, debounce, give the event
 *
 * Context: main (EV_TIMER of TMR_KEYS).
 */
static void tick(void)
{
	uint8_t ev;

	k_timer_start(TMR_KEYS, KEY_DEBOUNCE_PERIOD_MS);
	keys_svc.ticks++;
	keys_svc.sample = sar_adc_read(BOARD_KEY_ADC_LINE);
	keys_svc.stable = key_scan_step(keys_svc.sample);
	if (key_scan_in_window())
		keys_svc.in_window++;
	dark_step();
	/*
	 * the closed menu has no use for a held press, so the press itself opens it, not the
	 * release (spec/keys/README.md "Press kinds")
	 */
	key_event_early(osd_menu_state() == MENU_ST_CLOSED ? 1u : 0u);
	ev = key_event_step(keys_svc.stable, k_now16());
	if (ev != KEV_NONE)
		act(ev);
	svc_menu_tick(k_now16());
}

void svc_keys_run(uint8_t ev) BANKED
{
	switch (ev) {
	case EV_START:
		sar_adc_start();
		keys_svc.err =
			key_scan_begin(board_key_wins, board_key_win_count, BOARD_KEY_IDLE_SAMPLES);
		if (keys_svc.err == E_OK)
			keys_svc.err = key_event_begin(board_keys, board_key_count);
		if (keys_svc.err == E_OK) {
			svc_menu_start();
			k_timer_start(TMR_KEYS, KEY_DEBOUNCE_PERIOD_MS);
		}
		break;
	case EV_TIMER:
		tick();
		break;
	default:
		break;
	}
}
