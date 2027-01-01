/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Video timing of an input as the measure block reports it, and the comparisons the receiver
 * service needs before it publishes a timing. Pure.
 */
#ifndef SILMA_LIB_VIDEO_TIMING_H
#define SILMA_LIB_VIDEO_TIMING_H

#include <stddef.h> /* offsetof */
#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* struct video_timing.polarity bits: 1 = the sync pulse is high-going */
#define VIDEO_HSYNC_POSITIVE 0x01u
#define VIDEO_VSYNC_POSITIVE 0x02u

/**
 * struct video_timing - measured timing of one input
 * @h_total: pixels per line
 * @v_total: lines per frame
 * @h_active: active pixels per line
 * @v_active: active lines per frame
 * @h_sync: H sync pulse width in pixels (the short phase, video_sync_pulse())
 * @v_sync: V sync pulse width in lines (the short phase)
 * @h_period: line period in measure clock cycles
 * @v_period: frame period in lines of the measure
 * @pixel_khz: pixel clock in kHz (0 = not known)
 * @polarity: VIDEO_HSYNC_POSITIVE | VIDEO_VSYNC_POSITIVE
 */
struct video_timing {
	uint16_t h_total;
	uint16_t v_total;
	uint16_t h_active;
	uint16_t v_active;
	uint16_t h_period;
	uint8_t polarity;
	uint16_t h_sync; /* struct pop_vote keeps the members before this one */
	uint16_t v_sync;
	uint16_t v_period;
	uint32_t pixel_khz;
};

/**
 * struct video_window - active area found by the boundary search
 * @h_start: first active pixel of a line
 * @h_end: last active pixel of a line
 * @v_start: first active line of a frame
 * @v_end: last active line of a frame
 */
struct video_window {
	uint16_t h_start;
	uint16_t h_end;
	uint16_t v_start;
	uint16_t v_end;
};

/*
 * the active size of the search may differ from the measure by this many pixels or lines
 * (design)
 */
#define VIDEO_ACTIVE_SLACK 2u

/* two measures of one mode may differ by this many line-period counts (measure jitter) */
#define VIDEO_PERIOD_SLACK 2u

/*
 * the V total is a measured period too (the frame in lines, ip/measure) and may differ by this
 * many lines between two pops of one mode; video_timing_near_rate() only (the glitch decision),
 * never plan values: (HR2 DB1F trigger 4 in 189 of
 * 190 reads at N30, the pop's DB0A V total 1544 / 1546 against 1545, every other field equal)
 */
#define VIDEO_VTOTAL_SLACK 1u

/**
 * struct pop_vote - debounce state of the off-line measure pops (video_pop_vote())
 * @cand: the other timing the last counting pops agreed on: the members of struct video_timing the
 *        vote compares, those before h_sync
 * @agree: consecutive counting pops that agreed on @cand (0 = no vote open)
 */
struct pop_vote {
	union {
		uint32_t align; /* host builds: read through a struct video_timing pointer */
		uint8_t key[offsetof(struct video_timing, h_sync)];
	} cand;
	uint8_t agree;
};

/* video_pop_vote results (software codes) */
#define POP_SAME   0u /* the pop shows the held timing */
#define POP_BAD    1u /* the pop does not count: a glitch */
#define POP_WAIT   2u /* another timing, fewer agreeing pops than asked so far */
#define POP_CHANGE 3u /* enough agreeing pops on another timing: a timing change */
#define POP_STEP   4u /* the held timing but its V total one line off: no glitch, no good pop */

bool video_timing_same_field(const struct video_timing XDATA *a,
			     const struct video_timing XDATA *b) BANKED;
bool video_timing_same(const struct video_timing XDATA *a,
		       const struct video_timing XDATA *b) BANKED;
bool video_timing_same_rate(const struct video_timing XDATA *a,
			    const struct video_timing XDATA *b) BANKED;
/* not BANKED: only video_pop_vote() of the same bank calls it (host tests too) */
bool video_timing_near_rate(const struct video_timing XDATA *a, const struct video_timing XDATA *b);
uint8_t video_pop_vote(struct pop_vote XDATA *v, const struct video_timing XDATA *pop,
		       const struct video_timing XDATA *held, bool counting, uint8_t agree,
		       uint8_t step) BANKED;
bool video_window_fits(const struct video_window XDATA *w,
		       const struct video_timing XDATA *t) BANKED;
uint16_t video_sync_pulse(uint16_t phase, uint16_t period) BANKED;
bool video_timing_counting(const struct video_timing XDATA *t, uint16_t count,
			   uint8_t tol_shift) BANKED;

#endif /* SILMA_LIB_VIDEO_TIMING_H */
