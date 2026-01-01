// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * HR block of the debug view (DEBUG builds only; release does not link this file): the receiver
 * service's state, counters, measured link and timing at XDATA DA00-DAFF (svc/svc_hdmi_hr.h).
 * Main context only; plain RAM, read by the debug port (peek row PK.RAM.FIXED).
 */
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "svc/svc_hdmi_hr.h"
#include "svc/hr2.h"
#include "svc/svc_hdmi_learn.h"
#include "lib/cdr_learn.h"
#include "ip/hdmi_rx/clkdet_irq.h"
#include "ip/hdmi_rx/port3.h" /* RX_PORT3 */
#include "lib/rate_window.h"

#define HR_SAT8  UINT8_MAX
#define HR_SAT16 UINT16_MAX
/*
 * AVI data byte 1 bits 6:5 = colour format, data byte 5 bits 3:0 = pixel repetition (CTA-861;
 * HR keeps the fields unshifted)
 */
#define AVI_COLOUR_SHIFT  5u
#define AVI_COLOUR_MASK   0x03u
#define AVI_REPEAT_MASK   0x0Fu
#define HR_KHZ_PER_100KHZ 100u /* unit change: 100 kHz -> kHz */

static volatile uint8_t XDATA __at(X_HDMI_HR) hr[HR_SIZE];
static volatile uint8_t XDATA __at(X_HDMI_HR2) hr2[HR2_SIZE];

/* HR2 glitch-rate window (glitches_60s) and the start of the open glitch black period */
static struct {
	struct rate_window rate;
	uint32_t black_t0; /* tick ms of the park, valid while black_on */
	bool black_on;
} XDATA hr2s;

static uint16_t hr_get16(uint8_t off)
{
	return U16(hr[off], hr[(uint8_t)(off + 1u)]);
}

/* the big-endian 16-bit counter at p one up, saturating at HR_SAT16 (HR and HR2 alike) */
static void blk_inc16(volatile uint8_t XDATA *p)
{
	uint16_t v = U16(p[0], p[1]);

	if (v == HR_SAT16)
		return;
	v++;
	p[0] = HI8(v);
	p[1] = LO8(v);
}

/**
 * hr_init() - clear the HR block and write its header ('H' 'R' version)
 *
 * Context: main, once at the service's EV_START.
 */
void hr_init(void)
{
	uint16_t i;

	for (i = 0u; i < HR_SIZE; i++)
		hr[i] = 0u;
	hr[0] = 'H';
	hr[1] = 'R';
	hr[HR_LAYOUT] = HR_VERSION;
	for (i = 0u; i < HR2_SIZE; i++)
		hr2[i] = 0u;
	hr2[HR2_TAG] = HR2_TAG_HI;
	hr2[HR2_TAG + 1u] = HR2_TAG_LO;
	rate_window_begin(&hr2s.rate, k_now_ms());
	hr2s.black_on = false;
}

/**
 * hr2_put8() - write one byte of the HR2 block
 * @off: HR2_* offset (spec/video/hr2.tsv)
 * @v: the value
 *
 * Context: main (DEBUG builds; release builds compile the hook away).
 */
void hr2_put8(uint8_t off, uint8_t v) BANKED
{
	hr2[off] = v;
}

/**
 * hr2_inc16() - count one up in a big-endian 16-bit HR2 counter, saturating
 * @off: HR2_* offset of the high byte
 *
 * Context: main (DEBUG builds).
 */
void hr2_inc16(uint8_t off)
{
	blk_inc16(&hr2[off]);
}

/* the big-endian 16-bit HR2 value at @off */
static uint16_t hr2_get16(uint8_t off)
{
	return U16(hr2[off], hr2[(uint8_t)(off + 1u)]);
}

/* one big-endian 16-bit HR2 field */
static void hr2_put16(uint8_t off, uint16_t v)
{
	hr2[off] = HI8(v);
	hr2[(uint8_t)(off + 1u)] = LO8(v);
}

/**
 * hr2_flags() - set and clear bits of the HR2 flags byte
 * @set: HR2_FLAG_* bits to set
 * @clr: HR2_FLAG_* bits to clear (cleared first)
 *
 * Context: main (DEBUG builds).
 */
void hr2_flags(uint8_t set, uint8_t clr) BANKED
{
	hr2[HR2_FLAGS] = (uint8_t)((hr2[HR2_FLAGS] & (uint8_t)~clr) | set);
}

/**
 * hr2_clear_trial() - set bits of the HR2 clear_trial byte
 * @set: HR2_CLEAR_* bits to set
 *
 * Context: main (DEBUG builds).
 */
void hr2_clear_trial(uint8_t set)
{
	hr2[HR2_CLEAR_TRIAL] |= set;
}

/**
 * hr2_bad() - record the trigger and the pop of a glitch entry
 * @trig: HR2_TRIG_* code of the trigger
 * @pop: the newest watch pop (the V period, heights and widths as measured)
 *
 * Context: main (DEBUG builds).
 */
void hr2_bad(uint8_t trig, const struct video_timing XDATA *pop) BANKED
{
	hr2[HR2_TRIGGER] = trig;
	hr2_put16(HR2_BAD_V_PERIOD, pop->v_period);
	hr2_put16(HR2_BAD_V_HEIGHT, pop->v_active);
	hr2_put16(HR2_BAD_H_WIDTH, pop->h_active);
	hr2_put16(HR2_BAD_H_PERIOD, pop->h_period);
	hr2_put16(HR2_BAD_H_TOTAL, pop->h_total);
	hr2[HR2_BAD_POLARITY] = pop->polarity;
}

/**
 * hr2_glitch() - count a glitch entry: HR2 glitches and glitches_60s
 *
 * Context: main (svc_hdmi_glitch; DEBUG builds).
 */
void hr2_glitch(void) BANKED
{
	hr2_inc16(HR2_GLITCHES);
	hr2[HR2_GLITCHES_60S] = rate_window_add(&hr2s.rate, k_now_ms());
}

/**
 * hr2_glitch_tick() - slide the glitches_60s window to now (old glitches leave it)
 *
 * Context: main (svc_hdmi_lq, once a link-quality window; DEBUG builds).
 */
void hr2_glitch_tick(void)
{
	hr2[HR2_GLITCHES_60S] = rate_window_tick(&hr2s.rate, k_now_ms());
}

/**
 * hr2_black() - open or close the black period of a park: HR2 black_ms, black_max_ms
 * @start: true at a park (glitch or quiet; the first park counts), false when the picture shows
 *
 * The period runs from the first park to the next shown picture, a glitch that escalates to a
 * quiet input included (design:glitch: the black time the viewer sees). Every park opens it, so a
 * later park never closes it early; a show without an open period (first picture after boot)
 * writes nothing. black_max_ms therefore holds losses and mode changes too: the glitch black
 * check reads black_ms of the glitch itself. Saturates at HR_SAT16.
 *
 * Context: main (svc_disp_dbg; DEBUG builds).
 */
void hr2_black(bool start)
{
	uint32_t ms;
	uint16_t ms16;

	if (start) {
		if (!hr2s.black_on)
			hr2s.black_t0 = k_now_ms();
		hr2s.black_on = true;
		return;
	}
	if (!hr2s.black_on)
		return;
	hr2s.black_on = false;
	ms = k_now_ms() - hr2s.black_t0;
	ms16 = ms > HR_SAT16 ? HR_SAT16 : (uint16_t)ms;
	hr2_put16(HR2_BLACK_MS, ms16);
	if (ms16 > hr2_get16(HR2_BLACK_MAX_MS))
		hr2_put16(HR2_BLACK_MAX_MS, ms16);
}

void hr_state(uint8_t state, uint8_t err)
{
	hr[HR_STATE] = state;
	hr[HR_ERROR] = err;
}

void hr_flags(uint8_t set, uint8_t clr)
{
	hr[HR_FLAGS] = (uint8_t)((hr[HR_FLAGS] & (uint8_t)~clr) | set);
}

void hr_put8(uint8_t off, uint8_t v)
{
	hr[off] = v;
}

void hr_put16(uint8_t off, uint16_t v)
{
	hr[off] = HI8(v);
	hr[(uint8_t)(off + 1u)] = LO8(v);
}

void hr_det_state(uint8_t off)
{
	if (RX_PORT3)
		hr[off] = hdmirx3_clkdet_flags();
	else
		hr[off] = hdmirx_clkdet_state();
	hr[HR_INT0_OTHER] = k_int0_other;
}

void hr_inc8(uint8_t off)
{
	if (hr[off] != HR_SAT8)
		hr[off]++;
}

void hr_inc16(uint8_t off)
{
	blk_inc16(&hr[off]);
}

/* the 32-bit ms tick, big-endian, at off */
void hr_time(uint8_t off)
{
	uint8_t XDATA now[HR_TIME_BYTES];
	uint8_t i;

	k_now32(now);
	for (i = 0u; i < HR_TIME_BYTES; i++)
		hr[(uint8_t)(off + i)] = now[i];
}

/* detector count, pixel clock in kHz from the TMDS rate (100 kHz units), band row */
void hr_count(uint16_t count, uint16_t rate_100khz, uint8_t band)
{
	uint32_t khz = (uint32_t)rate_100khz * HR_KHZ_PER_100KHZ;

	hr_put16(HR_COUNT, count);
	hr_put16(HR_PIXEL_KHZ, (uint16_t)(khz >> 16));
	hr_put16(HR_PIXEL_KHZ_LO, (uint16_t)khz);
	hr[HR_BAND] = band;
}

void hr_avi(const uint8_t XDATA *pb5)
{
	uint8_t i;

	for (i = 0u; i < HR_AVI_BYTES; i++)
		hr[(uint8_t)(HR_AVI + i)] = pb5[i];
	hr[HR_COLOUR] = (uint8_t)((pb5[0] >> AVI_COLOUR_SHIFT) & AVI_COLOUR_MASK);
	hr[HR_REPEAT] = (uint8_t)(pb5[4] & AVI_REPEAT_MASK);
	hr[HR_PKT] = HR_PKT_AVI;
}

/* published timing; V total min / max over every publish since the boot */
void hr_timing(const struct video_timing XDATA *t, const struct video_window XDATA *w)
{
	uint16_t vmin = hr_get16(HR_V_TOTAL_MIN);

	hr_put16(HR_H_TOTAL, t->h_total);
	if (vmin == 0u || t->v_total < vmin)
		hr_put16(HR_V_TOTAL_MIN, t->v_total);
	if (t->v_total > hr_get16(HR_V_TOTAL_MAX))
		hr_put16(HR_V_TOTAL_MAX, t->v_total);
	hr_put16(HR_H_PERIOD, t->h_period);
	hr_put16(HR_V_PERIOD, t->v_period);
	hr_put16(HR_H_SYNC, t->h_sync);
	hr_put16(HR_V_SYNC, t->v_sync);
	hr[HR_POLARITY] = t->polarity;
	hr_put16(HR_H_START, w->h_start);
	hr_put16(HR_H_END, w->h_end);
	hr_put16(HR_V_START, w->v_start);
	hr_put16(HR_V_END, w->v_end);
	hr_put16(HR_H_ACTIVE, t->h_active);
	hr_put16(HR_V_ACTIVE, t->v_active);
}

/* single bytes of the learning export (svc/hr2.h, design:cdr-learning); the score map follows them
 */
static const uint8_t CODE hr2_learn_off[] = {
	HR2_LEARN_STATE,  HR2_LEARN_SCORE,   HR2_CACHE_HITS,
	HR2_CACHE_MISSES, HR2_CACHE_ENTRIES, HR2_LEARN_ROW,
};

/**
 * hr2_learn() - copy the learning state of svc_hdmi_learn.c into HR2
 *
 * design:cdr-learning HR2 export: state, pick score, cache hits / misses / entries, row and the
 * score map of the last search; through the BANKED getter svc_hdmi_learn_hr2().
 *
 * Context: main (svc_hdmi, at a learning begin and at the PHY lock end).
 */
void hr2_learn(void)
{
	uint8_t i;

	for (i = 0u; i < sizeof(hr2_learn_off); i++)
		hr2_put8(hr2_learn_off[i], svc_hdmi_learn_hr2(hr2_learn_off[i]));
	for (i = 0u; i < LEARN_CELLS; i++)
		hr2_put8(HR2_SCORE_MAP + i, svc_hdmi_learn_hr2(HR2_SCORE_MAP + i));
}
