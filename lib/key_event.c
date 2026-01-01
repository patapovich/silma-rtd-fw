// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Logical key events: press kinds of spec/keys/README.md (short, long, repeat), one key at a time.
 * Pure; host tests tests/host/test_key_event.c and tests/host/test_osd_menu.c.
 */
#include "lib/key_event.h"
#include "lib/key_timing.h"

static struct {
	const struct key_def CODE *set;
	uint8_t count;
	uint8_t key; /* index of the key being tracked */
	/* bytes, not bools: a bool here costs the LAB image IRAM bits it does not have (OSEG) */
	uint8_t held;      /* a key is tracked (pressed, and the press not finished) */
	uint8_t done;      /* KE_*: what its press gave already */
	uint8_t early;     /* a key with a long event gives its short event at the press */
	uint8_t wait_up;   /* ignore keys until the mask is 0 (second key, or after begin) */
	uint16_t press_ms; /* time of the press */
	uint16_t next_ms;  /* repeat key: time of the next repeat */
} PDATA ke;

/* ke.done (interface codes) */
#define KE_OPEN 0u /* it may give more */
#define KE_DONE 1u /* it gave all it gives: wait for all keys up */
#define KE_LONG 2u /* its long event: held on, KEV_CLOSE at KEY_MENU_CLOSE_MS is left */
STATIC_ASSERT(KEY_MENU_CLOSE_MS > KEY_LONG_MS, "the menu closes after the step back");

/**
 * key_event_begin() - start with a key set
 * @set: key set; index = the key's bit in the pressed mask
 * @count: keys in the set (at most KEY_SET_MAX)
 *
 * Keys pressed at the start give nothing until all keys are up once.
 *
 * Context: main.
 * Return: E_OK, or E_ARG for no set, no keys, a set that is too large, an event outside the KEV_*
 * codes, or a repeat key with a long event.
 */
uint8_t key_event_begin(const struct key_def CODE *set, uint8_t count)
{
	uint8_t i;

	ke.set = 0;
	ke.count = 0u;
	ke.held = 0u;
	ke.done = KE_OPEN;
	ke.early = 0u;
	ke.wait_up = 1u;
	if (!set || !count || count > KEY_SET_MAX)
		return E_ARG;
	for (i = 0u; i < count; i++) {
		if (set[i].short_ev >= KEV_COUNT || set[i].long_ev >= KEV_COUNT)
			return E_ARG;
		if (set[i].repeat && set[i].long_ev != KEV_NONE)
			return E_ARG;
	}
	ke.set = set;
	ke.count = count;
	return E_OK;
}

/* the bit of key i in the pressed mask */
static uint8_t key_bit(uint8_t i)
{
	return (uint8_t)(1u << i);
}

/* lowest pressed key of the set, or count when none */
static uint8_t key_first(uint8_t pressed)
{
	uint8_t i;

	for (i = 0u; i < ke.count; i++) {
		if (pressed & key_bit(i))
			return i;
	}
	return ke.count;
}

/* a new press of key k at now_ms */
static uint8_t key_press(uint8_t k, uint16_t now_ms)
{
	const struct key_def CODE *d = &ke.set[k];

	ke.key = k;
	ke.held = 1u;
	ke.done = KE_OPEN;
	ke.press_ms = now_ms;
	ke.next_ms = now_ms + KEY_REPEAT_DELAY_MS;
	if (d->long_ev != KEV_NONE && ke.early == 0u)
		return KEV_NONE; /* short or long: known at the release or at the long time */
	if (!d->repeat)
		ke.done = ke.early == KEY_EARLY_BACK && d->long_ev != KEV_NONE ? KE_LONG : KE_DONE;
	return d->short_ev;
}

/* the tracked key is still down at now_ms */
static uint8_t key_hold_step(uint16_t now_ms)
{
	const struct key_def CODE *d = &ke.set[ke.key];

	if (ke.done == KE_DONE)
		return KEV_NONE;
	if (ke.done == KE_LONG) {
		/* held on after the step back: out of the whole menu, once */
		if ((uint16_t)(now_ms - ke.press_ms) < KEY_MENU_CLOSE_MS)
			return KEV_NONE;
		ke.done = KE_DONE;
		return KEV_CLOSE;
	}
	if (d->repeat) {
		/* signed distance: the repeat time is reached once now - next is not negative */
		if ((int16_t)(now_ms - ke.next_ms) < 0)
			return KEV_NONE;
		ke.next_ms += KEY_REPEAT_PERIOD_MS;
		/*
		 * after a stalled sampler (a long redraw) the next repeat is a period after
		 * this sample, not a burst of one event per sample until the time catches up
		 */
		if ((int16_t)(now_ms - ke.next_ms) >= 0)
			ke.next_ms = now_ms + KEY_REPEAT_PERIOD_MS;
		return (uint8_t)(d->short_ev | KEV_REPEAT);
	}
	if ((uint16_t)(now_ms - ke.press_ms) < KEY_LONG_MS)
		return KEV_NONE;
	ke.done = KE_LONG;
	return d->long_ev;
}

/**
 * key_event_step() - logical event of one sample of the keys
 * @pressed: mask of the pressed keys (bit i = key i of the set)
 * @now_ms: the caller's millisecond clock (wraps; differences only)
 *
 * Call it at every key sample (a few ms apart; repeats and the long press come at the first sample
 * at or after their time). One key at a time: keys pressed beside the tracked key are ignored until
 * all keys are up. A release in the same sample as the long time is a short press (the release is
 * seen first).
 *
 * Context: main.
 * Return: KEV_* (KEV_NONE: nothing this sample), with KEV_REPEAT set on the repeats of a held key.
 */
uint8_t key_event_step(uint8_t pressed, uint16_t now_ms)
{
	uint8_t k;
	uint8_t ev = KEV_NONE;

	if (!ke.set)
		return KEV_NONE;
	if (ke.held && !(pressed & key_bit(ke.key))) {
		/* release of the tracked key: a key with a long event gives its short event now */
		if (ke.done == KE_OPEN && ke.set[ke.key].long_ev != KEV_NONE)
			ev = ke.set[ke.key].short_ev;
		ke.held = 0u;
		ke.wait_up = pressed;
		return ev;
	}
	if (ke.held)
		return key_hold_step(now_ms);
	if (ke.wait_up) {
		ke.wait_up = pressed;
		return KEV_NONE;
	}
	k = key_first(pressed);
	if (k >= ke.count)
		return KEV_NONE;
	return key_press(k, now_ms);
}

/**
 * key_event_early() - the short event of a key with a long event at the press, not at the release
 * @on: KEY_EARLY_ALL while the caller has no use for the long event (the closed menu),
 *      KEY_EARLY_BACK while the short event does what the long one does (a row that goes back),
 *      else KEY_EARLY_NO
 *
 * A press taken that way gives nothing at its release or at KEY_LONG_MS; with KEY_EARLY_BACK it
 * still gives KEV_CLOSE when held KEY_MENU_CLOSE_MS. It holds for presses from now on; a press
 * already tracked goes on as it began.
 *
 * Context: main.
 */
void key_event_early(uint8_t on)
{
	ke.early = on;
}

/**
 * key_event_waits() - a key is down whose short event comes at its release
 *
 * Context: main.
 * Return: 1 from its press until its release or its long event, else 0.
 */
uint8_t key_event_waits(void)
{
	if (!ke.held || ke.done != KE_OPEN || ke.set[ke.key].long_ev == KEV_NONE)
		return 0u;
	return 1u;
}

/**
 * key_event_drop() - forget the tracked press; no key gives an event until all keys are up once
 *
 * For a time in which no key may act: called before every key_event_step() of that time, it makes
 * a key held over the end of it need a release and a new press.
 *
 * Context: main.
 */
void key_event_drop(void)
{
	ke.held = 0u;
	ke.wait_up = 1u;
}
