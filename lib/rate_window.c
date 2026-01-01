// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Sliding event count of lib/rate_window.h (HR2 glitches_60s). Integer math only; the tick time
 * may wrap: the age of the newest bucket is an unsigned difference.
 */
#include "lib/rate_window.h"

/* empty window starting now; the plain body of the BANKED entry, for calls inside the bank */
static void window_empty(struct rate_window XDATA *w, uint32_t now_ms)
{
	uint8_t i;

	for (i = 0u; i < LQ_RATE_BUCKETS; i++)
		w->bucket[i] = 0u;
	w->cur = 0u;
	w->start_ms = now_ms;
}

/**
 * rate_window_begin() - empty window starting now
 * @w: the window
 * @now_ms: tick time in ms
 *
 * Context: main (pure); BANKED: code bank 7.
 */
void rate_window_begin(struct rate_window XDATA *w, uint32_t now_ms) BANKED
{
	window_empty(w, now_ms);
}

/* events in the window, saturating at UINT8_MAX */
static uint8_t rate_window_sum(const struct rate_window XDATA *w)
{
	uint16_t sum = 0u;
	uint8_t i;

	for (i = 0u; i < LQ_RATE_BUCKETS; i++)
		sum += w->bucket[i];
	if (sum > UINT8_MAX)
		return UINT8_MAX;
	return (uint8_t)sum;
}

/* move the window to @now_ms and count its events; plain body of rate_window_tick() */
static uint8_t window_move(struct rate_window XDATA *w, uint32_t now_ms)
{
	if (now_ms - w->start_ms >= RW_WINDOW_MS) {
		window_empty(w, now_ms);
		return 0u;
	}
	/* less than a whole window: at most LQ_RATE_BUCKETS - 1 steps */
	while (now_ms - w->start_ms >= RW_BUCKET_MS) {
		w->cur = (uint8_t)((w->cur + 1u) % LQ_RATE_BUCKETS);
		w->bucket[w->cur] = 0u;
		w->start_ms += RW_BUCKET_MS;
	}
	return rate_window_sum(w);
}

/**
 * rate_window_tick() - move the window to @now_ms and count the events in it
 * @w: the window
 * @now_ms: tick time in ms (not older than the last call)
 *
 * Every whole RW_BUCKET_MS since the newest bucket began opens an empty bucket and drops the
 * oldest; a gap of a whole window or more empties the window.
 *
 * Return: events in the last LQ_RATE_WINDOW_S seconds (saturating at UINT8_MAX).
 *
 * Context: main (pure); BANKED: code bank 7.
 */
uint8_t rate_window_tick(struct rate_window XDATA *w, uint32_t now_ms) BANKED
{
	return window_move(w, now_ms);
}

/**
 * rate_window_add() - count one event at @now_ms
 * @w: the window
 * @now_ms: tick time in ms
 *
 * Return: events in the last LQ_RATE_WINDOW_S seconds with this one (saturating at UINT8_MAX).
 *
 * Context: main (pure); BANKED: code bank 7.
 */
uint8_t rate_window_add(struct rate_window XDATA *w, uint32_t now_ms) BANKED
{
	(void)window_move(w, now_ms);
	if (w->bucket[w->cur] != UINT8_MAX)
		w->bucket[w->cur]++;
	return rate_window_sum(w);
}
