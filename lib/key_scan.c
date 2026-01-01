// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * AD key debounce: a stable pressed mask from ADC samples (lib/key_scan.h). Pure; host test
 * tests/host/test_key_scan.c.
 */
#include "lib/key_scan.h"

static struct {
	const struct key_win CODE *wins;
	uint8_t count;
	uint8_t idle;   /* equal idle samples before a release counts */
	uint8_t cand;   /* window index of the last sample; count = idle (no window) */
	uint8_t run;    /* equal samples of cand in a row, saturating */
	uint8_t stable; /* the pressed mask that counts */
} ks;

/**
 * key_scan_begin() - start with the windows of a board
 * @wins: value windows, no two overlapping (precondition: tools/gen_keys.py refuses overlaps; not
 *        checked here)
 * @count: windows in @wins (1..254)
 * @idle_samples: equal samples outside every window before a release counts (1..254)
 *
 * The stable mask starts at 0 (no key) with a full idle run behind it.
 *
 * Context: main.
 * Return: E_OK, or E_ARG for no windows, a window with lo > hi or 0 samples, or idle_samples 0.
 */
uint8_t key_scan_begin(const struct key_win CODE *wins, uint8_t count, uint8_t idle_samples)
{
	uint8_t i;

	ks.wins = 0;
	ks.count = 0u;
	ks.stable = 0u;
	if (!wins || !count || count == U8_MAX || !idle_samples || idle_samples == U8_MAX)
		return E_ARG;
	for (i = 0u; i < count; i++)
		if (wins[i].lo > wins[i].hi || !wins[i].samples)
			return E_ARG;
	ks.wins = wins;
	ks.count = count;
	ks.idle = idle_samples;
	ks.cand = count;
	ks.run = idle_samples;
	return E_OK;
}

/* index of the window that holds @sample, or ks.count for none (idle) */
static uint8_t window_of(uint8_t sample)
{
	uint8_t i;

	for (i = 0u; i < ks.count; i++)
		if (sample >= ks.wins[i].lo && sample <= ks.wins[i].hi)
			return i;
	return ks.count;
}

/**
 * key_scan_step() - one ADC sample, taken KEY_DEBOUNCE_PERIOD_MS after the last
 * @sample: the 8-bit ADC result of the key line
 *
 * A sample in another window (or outside all) than the last starts a new run; the stable mask
 * changes once a run is as long as its window's samples (idle_samples for no window).
 *
 * Context: main.
 * Return: the stable pressed mask (0 before key_scan_begin() or after it failed).
 */
uint8_t key_scan_step(uint8_t sample)
{
	uint8_t w;
	uint8_t need;

	if (!ks.wins)
		return 0u;
	w = window_of(sample);
	if (w != ks.cand) {
		ks.cand = w;
		ks.run = 0u;
	}
	if (ks.run != U8_MAX)
		ks.run++;
	need = w == ks.count ? ks.idle : ks.wins[w].samples;
	if (ks.run >= need)
		ks.stable = w == ks.count ? 0u : ks.wins[w].mask;
	return ks.stable;
}

/**
 * key_scan_in_window() - the last sample was inside a window (a raw key reading, debounced or not)
 *
 * Context: main.
 * Return: not 0 when the last key_scan_step() sample lay in a window (a byte, not a bool: no IRAM
 * bit).
 */
uint8_t key_scan_in_window(void)
{
	if (!ks.wins || ks.cand == ks.count)
		return 0u;
	return 1u;
}
