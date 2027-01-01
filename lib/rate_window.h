/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Sliding event count over the last LQ_RATE_WINDOW_S seconds in LQ_RATE_BUCKETS steps (HR2
 * glitches_60s, design:hr-block). Pure: no registers, the caller passes the tick time in ms.
 * An event leaves the count between one bucket short of the window and the whole window after it.
 */
#ifndef SILMA_LIB_RATE_WINDOW_H
#define SILMA_LIB_RATE_WINDOW_H

#include "port/compiler.h"
#include "lib/lq_limits.h"

/* (unit conversion: a unit, not a hardware value): milliseconds in one second */
#define RW_MS_PER_S 1000UL

/* lq_limits.rate_window: ms of the whole window */
#define RW_WINDOW_MS (LQ_RATE_WINDOW_S * RW_MS_PER_S)
/* lq_limits.rate_window/rate_buckets: ms of one bucket */
#define RW_BUCKET_MS (RW_WINDOW_MS / LQ_RATE_BUCKETS)

/* the window: one count per bucket, the newest at @cur, started at @start_ms */
struct rate_window {
	uint32_t start_ms;
	uint8_t cur;
	uint8_t bucket[LQ_RATE_BUCKETS];
};

/**
 * rate_window_begin() - empty window starting now
 * @w: the window
 * @now_ms: tick time in ms
 *
 * Context: main (pure); BANKED: code bank 7.
 */
void rate_window_begin(struct rate_window XDATA *w, uint32_t now_ms) BANKED;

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
uint8_t rate_window_tick(struct rate_window XDATA *w, uint32_t now_ms) BANKED;

/**
 * rate_window_add() - count one event at @now_ms
 * @w: the window
 * @now_ms: tick time in ms
 *
 * Return: events in the last LQ_RATE_WINDOW_S seconds with this one (saturating at UINT8_MAX).
 *
 * Context: main (pure); BANKED: code bank 7.
 */
uint8_t rate_window_add(struct rate_window XDATA *w, uint32_t now_ms) BANKED;

#endif /* SILMA_LIB_RATE_WINDOW_H */
