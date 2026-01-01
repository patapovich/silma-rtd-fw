// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Keys service (spec/keys/README.md): from RUN on (EV_START, posted by the clock service) reads the
 * board's AD key ladder every KEY_DEBOUNCE_PERIOD_MS, debounces it per position (lib/key_scan),
 * turns the stable mask into logical events (lib/key_event), counts them and hands them to the
 * firmware menu (svc/svc_menu.c: menu pages, quick brightness card), with the sample time at every
 * sample (idle close, card hide). POWER switches the display off (svc/power_key.h). The counters
 * are the bench's idle proof (no phantom keys). While the backlight is off no press becomes an
 * event (spec/power/power.md "Keys on a dark display"); in power saving such a press wakes the
 * panel (key wake, KW1). A board's reset keys held at power-on reset
 * the settings (spec/keys/README.md "Settings reset at power-on").
 */
#include "kernel/k.h"
#include "ip/sar_adc/sar_adc.h"
#include "keys_cfg.h"
#include "lib/key_event.h"
#include "lib/key_scan.h"
#include "lib/key_timing.h"
#include "lib/settings_values.h"
#include "svc/power_key.h"
#include "svc/svc.h"
#include "svc/svc_cec.h"
#include "svc/svc_ir.h"

STATIC_ASSERT(BOARD_KEY_ADC_LINE < SAR_ADC_LINES, "the key line is a SAR ADC line");
#ifdef BOARD_KEY_ADC_LINE2
STATIC_ASSERT(BOARD_KEY_ADC_LINE2 < SAR_ADC_LINES, "the second key line is a SAR ADC line");
#endif

/*
 * (BL-164, no extra state byte): keys_svc.dark in the dark once a press told the receiver
 * (spec/power/power.md KW1): the next press tells it again only after a release. The lit display
 * counts it down like BOARD_KEY_IDLE_SAMPLES (a press held into the light restarts that count).
 */
#define KEYS_DARK_TOLD (BOARD_KEY_IDLE_SAMPLES + 1u)
STATIC_ASSERT(KEYS_DARK_TOLD <= U8_MAX, "the told mark fits keys_svc.dark");

/* L12: the one state of the service; the bench reads it by symbol (DEBUG images) */
static struct {
	uint8_t err;                 /* E_* of the start (a bad board table) */
	uint8_t sample;              /* last ADC sample; two lines: KEY_SCAN_CODE() */
	uint8_t stable;              /* debounced pressed mask */
	uint8_t last_ev;             /* last KEV_* given, with KEV_REPEAT */
	uint8_t dark;                /* keys are dropped for this many lit idle samples more */
	uint16_t ticks;              /* samples taken (wraps): the period runs */
	uint16_t in_window;          /* samples inside a key window, debounced or not (wraps) */
	uint8_t ev_count[KEV_COUNT]; /* events per KEV_* code, saturating */
	uint8_t reset;               /* enum key_reset_state of the settings reset hold */
	uint8_t reset_err;           /* svc_set_reset()'s last answer, E_OK once taken */
	uint16_t reset_t0;           /* k_now16() of the first sample, then of the hold's start */
#if SVC_POWER_KEY
	uint8_t off_held; /* the POWER press that switched the display off is not over (OF1) */
#endif
} XDATA keys_svc;

#if SVC_POWER_KEY
#define OFF_HELD_SET() (keys_svc.off_held = 1u)
/* the held POWER press that switched the display off counts as told: it wakes nothing (OF1) */
static void off_held_step(void)
{
	if (keys_svc.stable == 0u)
		keys_svc.off_held = 0u;
	else if (keys_svc.off_held != 0u)
		keys_svc.dark = KEYS_DARK_TOLD;
}
#else
#define OFF_HELD_SET()  ((void)0)
#define off_held_step() ((void)0)
#endif

/* the settings reset hold at power-on (spec/keys/README.md "Settings reset at power-on") */
enum key_reset_state {
	KR_OFF,  /* no watch: the board has no reset keys, the watch ended, or the reset is taken */
	KR_WAIT, /* the first samples: the reset keys may still come (KEY_RESET_WINDOW_MS) */
	KR_HOLD, /* the reset keys are held alone since reset_t0 */
	KR_ASK,  /* the hold is complete: ask the store until it takes the reset */
};

/**
 * reset_step() - one sample of the settings reset hold
 * @now: the sample's k_now16()
 *
 * While the reset keys are held for the reset (and until the store takes it) no key gives an
 * event; a release before the hold's end, another key, or the end of the window stops the watch.
 *
 * Context: main, after key_scan_step(), before key_event_step().
 */
static void reset_step(uint16_t now)
{
	if (keys_svc.reset == KR_WAIT) {
		if (keys_svc.stable == BOARD_KEY_RESET_MASK) {
			keys_svc.reset = KR_HOLD;
			keys_svc.reset_t0 = now;
		} else if (keys_svc.stable != 0u ||
			   (uint16_t)(now - keys_svc.reset_t0) >= KEY_RESET_WINDOW_MS) {
			keys_svc.reset = KR_OFF;
		}
	} else if (keys_svc.reset == KR_HOLD) {
		if (keys_svc.stable != BOARD_KEY_RESET_MASK)
			keys_svc.reset = KR_OFF;
		else if ((uint16_t)(now - keys_svc.reset_t0) >= KEY_RESET_HOLD_MS)
			keys_svc.reset = KR_ASK;
	}
	if (keys_svc.reset == KR_OFF)
		return;
	/* the held reset keys open no menu: no event until all keys are up once */
	key_event_drop();
	if (keys_svc.reset != KR_ASK)
		return;
	/* E_BUSY: the store is not read yet (DEBUG before the read arm); ask again next sample */
	keys_svc.reset_err = svc_set_reset();
	if (keys_svc.reset_err != E_BUSY)
		keys_svc.reset = KR_OFF;
}

/* the event codes of a direction pair differ in this bit (KEY_PAIR in act()) */
#define KEY_PAIR 1u
STATIC_ASSERT((KEV_UP ^ KEY_PAIR) == KEV_DOWN && (KEV_LEFT ^ KEY_PAIR) == KEV_RIGHT &&
		      KEV_DOWN == KEV_UP + 1u && KEV_LEFT == KEV_DOWN + 1u,
	      "the four directions in a row, two pairs");

/**
 * act() - count one logical event and act on it
 * @ev: KEV_* with KEV_REPEAT
 *
 * The setting Rocker direction (spec/keys/README.md "Rocker direction") swaps the directions here,
 * so a key held over the change goes on in the new direction and nothing before this sees it.
 *
 * Context: main.
 */
static void act(uint8_t ev)
{
	uint8_t code = (uint8_t)(ev & KEV_EVENT_MASK);

	if (code >= KEV_UP && code <= KEV_RIGHT && svc_set_get(SV_ROCKER) != 0u) {
		ev ^= KEY_PAIR;
		code ^= KEY_PAIR;
	}
	keys_svc.last_ev = ev;
	if (keys_svc.ev_count[code] != U8_MAX)
		keys_svc.ev_count[code]++;
	if (SVC_POWER_KEY && code == KEV_POWER) {
		OFF_HELD_SET();
		svc_power_key_off();
		return;
	}
	k_post(SVC_HDMI, EV_KEY); /* a key-woken panel stays on (spec/power/power.md KW1, KW5) */
	if (code != KEV_POWER)
		svc_menu_key(ev);
}

/**
 * dark_step() - drop the keys of a dark display
 *
 * The dark time ends once the lit display has seen the key line idle for a whole release debounce:
 * a press that began in the dark gives nothing, also one not yet debounced or bouncing when the
 * light came. A debounced press in the dark tells the receiver service, which owns the power
 * state: in power saving it wakes the panel (spec/power/power.md KW1), else nothing. The POWER
 * press that switched the display off is no press in the dark, however long it is held (OF1).
 *
 * Context: main, after key_scan_step().
 */
static void dark_step(void)
{
	off_held_step();
	if (!svc_panel_bl_lit()) {
		if (keys_svc.stable == 0u) {
			keys_svc.dark = BOARD_KEY_IDLE_SAMPLES;
		} else if (keys_svc.dark != KEYS_DARK_TOLD) {
			k_post(SVC_HDMI, EV_KEY);
			keys_svc.dark = KEYS_DARK_TOLD;
		}
	} else if (keys_svc.dark != 0u && key_scan_in_window()) {
		keys_svc.dark = BOARD_KEY_IDLE_SAMPLES;
	} else if (keys_svc.dark != 0u) {
		keys_svc.dark--;
	}
	if (keys_svc.dark != 0u)
		key_event_drop();
}

#ifdef BOARD_KEY_ADC_LINE2
/**
 * read_lines() - one sample of a board with its keys on two lines (spec/keys/README.md "Keys on two
 * lines")
 *
 * One position at a time, as on one line: the second line counts while the first is idle.
 *
 * Context: main.
 * Return: KEY_SCAN_CODE() of the line that is not idle, the second line's with both idle.
 */
static uint8_t read_lines(void)
{
	uint8_t v = sar_adc_read(BOARD_KEY_ADC_LINE);

	if (v < BOARD_KEY_ADC_IDLE)
		return KEY_SCAN_CODE(BOARD_KEY_ADC_LINE, v);
	v = sar_adc_read(BOARD_KEY_ADC_LINE2);
	return KEY_SCAN_CODE(BOARD_KEY_ADC_LINE2, v);
}
#else
#define read_lines() sar_adc_read(BOARD_KEY_ADC_LINE)
#endif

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
	keys_svc.sample = read_lines();
	keys_svc.stable = key_scan_step(keys_svc.sample);
	if (key_scan_in_window())
		keys_svc.in_window++;
	dark_step();
	reset_step(k_now16());
	/*
	 * the closed menu and a row that goes back have no use for a held press, so the press
	 * itself acts there, not the release (spec/keys/README.md "Press kinds")
	 */
	key_event_early(svc_menu_early());
	ev = key_event_step(keys_svc.stable, k_now16());
	svc_osd_press(key_event_waits());
	if (ev != KEV_NONE)
		act(ev);
	ev = svc_ir_tick(); /* the infrared remote (spec/ir/README.md) */
	if (ev != KEV_NONE)
		act(ev);
	svc_cec_tick(); /* HDMI CEC (spec/cec/README.md) */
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
			keys_svc.reset_t0 = k_now16();
			/* the watch starts with the first sample; KR_OFF = 0 is the cleared state
			 */
			if (BOARD_KEY_RESET_MASK != 0u)
				keys_svc.reset = KR_WAIT;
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
