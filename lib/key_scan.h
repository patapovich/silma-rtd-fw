/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * AD key debounce (spec/keys/README.md "Key reading facts"): one ADC sample of a resistor key
 * ladder in, the stable mask of the pressed keys out. Pure: the caller reads the ADC every
 * KEY_DEBOUNCE_PERIOD_MS and passes the sample. A position counts after its own number of equal
 * samples in a row (spec/keys/keysets.tsv column samples): a release
 * ramp that crosses another window for a sample or two gives nothing.
 *
 * A board with its keys on two ADC lines passes KEY_SCAN_CODE() of the line that is not idle
 * instead of the plain sample; its windows are in the same codes (spec/keys/README.md "Keys on two
 * lines").
 */
#ifndef SILMA_LIB_KEY_SCAN_H
#define SILMA_LIB_KEY_SCAN_H

#include <stddef.h> /* offsetof */
#include "port/compiler.h"
#include "lib/records.h" /* bool, E_* */

/*
 * the line number in bits 7:5 over the 5-bit value of a sample (its bits 7:3, the low three read 0:
 * spec/chip/<chip>/regs.tsv MCU_SARADC_LINE0): one 8-bit scale for the windows of all lines.
 * @line: 0..3
 */
#define KEY_SCAN_CODE(line, sample) ((uint8_t)((uint8_t)((line) << 5) | (uint8_t)((sample) >> 3)))

/* one value window of the ladder (generated build/board/<board>/keys_cfg.c) */
struct key_win {
	uint8_t lo;      /* lowest sample (or KEY_SCAN_CODE()) of the window */
	uint8_t hi;      /* highest one of the window (inclusive) */
	uint8_t mask;    /* key bit(s) of the pressed mask this window gives */
	uint8_t samples; /* equal samples in a row before the window counts */
};

STATIC_ASSERT(offsetof(struct key_win, samples) + sizeof(uint8_t) == sizeof(struct key_win),
	      "struct key_win is 4 bytes");

uint8_t key_scan_begin(const struct key_win CODE *wins, uint8_t count, uint8_t idle_samples);
uint8_t key_scan_step(uint8_t sample);
uint8_t key_scan_in_window(void);

#endif /* SILMA_LIB_KEY_SCAN_H */
