/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Logical key events from samples of the pressed physical keys (spec/keys/README.md). Pure: the
 * caller reads the keys and passes the mask and its millisecond clock; no timer inside. A key set
 * (spec/keys/keysets.tsv, generated tables) maps each key bit to its short and long event and
 * whether it repeats; lib/key_timing.h holds the long press and repeat times.
 */
#ifndef SILMA_LIB_KEY_EVENT_H
#define SILMA_LIB_KEY_EVENT_H

#include <stddef.h> /* offsetof */
#include "port/compiler.h"
#include "lib/records.h" /* bool, E_* */

/* logical events (interface codes, spec/keys/README.md "Logical events") */
#define KEV_NONE  0u
#define KEV_MENU  1u
#define KEV_UP    2u
#define KEV_DOWN  3u
#define KEV_LEFT  4u
#define KEV_RIGHT 5u
#define KEV_OK    6u
#define KEV_BACK  7u
#define KEV_CLOSE 8u /* closes the open menu, nothing else: a key held KEY_MENU_CLOSE_MS */
#define KEV_POWER 9u
#define KEV_COUNT 10u /* one past the last event */
/*
 * flag bit of key_event_step: the event is a repeat of a held key, not its press; the
 * menu takes repeats only for row and value steps (spec/keys/README.md "Press kinds")
 */
#define KEV_REPEAT     (1u << 7u)
#define KEV_EVENT_MASK 0x7Fu /* the KEV_* code without the flag */

/* one bit per physical key in a byte mask */
#define KEY_SET_MAX 8u

/* one physical key of a key set; the index in the set is the key's bit in the pressed mask */
struct key_def {
	uint8_t short_ev; /* KEV_* of a short press */
	uint8_t long_ev;  /* KEV_* of a long press, KEV_NONE = no long event */
	bool repeat;      /* the event comes at the press and again while held (no long event) */
};

/* the tables are in CODE: no padding (SDCC keeps a bool in one byte) */
STATIC_ASSERT(offsetof(struct key_def, repeat) + sizeof(bool) == sizeof(struct key_def),
	      "struct key_def is 3 bytes");

uint8_t key_event_begin(const struct key_def CODE *set, uint8_t count);
uint8_t key_event_step(uint8_t pressed, uint16_t now_ms);
/* key_event_early @on (interface codes) */
#define KEY_EARLY_NO   0u
#define KEY_EARLY_ALL  1u
#define KEY_EARLY_BACK 2u
void key_event_early(uint8_t on);
uint8_t key_event_waits(void);
void key_event_drop(void);

#endif /* SILMA_LIB_KEY_EVENT_H */
