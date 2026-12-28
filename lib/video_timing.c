// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Video timing comparisons (lib/video_timing.h). Pure: no register, no state. Build-time chip
 * constants, as in lib/tmds_rate.c: video_timing_counting() takes the measure clock
 * (CHIP_MEAS_CLK_KHZ) and its halving edge (CHIP_MEAS_DIV2_100KHZ) from chip/chip.h, the chip of
 * the build; no other chip value and no register is used here. Preconditions (enforced by
 * svc_hdmi: YCbCr -> E_FMT_CS, deep colour -> E_FMT_DEPTH): 8-bit colour, TMDS clock = pixel clock
 * (design:hdmi-deep: the caller hands in the pixel clock's count).
 */
#include "chip/chip.h"
#include "lib/long_div.h"
#include "lib/tmds_rate.h"
#include "lib/video_timing.h"
#include "lib/xcopy.h"

/* unit conversion of tmds_rate_100khz() to kHz */
#define KHZ_PER_100KHZ 100UL /* unit 100 kHz = 100 x 1 kHz */

/* distance of two counts (pure) */
static uint16_t count_diff(uint16_t a, uint16_t b)
{
	return a > b ? (uint16_t)(a - b) : (uint16_t)(b - a);
}

/* equal H total, active size and sync polarities: the totals that are not counted per frame */
static bool same_shape(const struct video_timing XDATA *a, const struct video_timing XDATA *b)
{
	return a->h_total == b->h_total && a->h_active == b->h_active &&
	       a->v_active == b->v_active && a->polarity == b->polarity;
}

/**
 * video_timing_same() - do two measures show the same mode, exactly
 * @a: one measure
 * @b: the other measure
 *
 * Same = equal H and V totals, equal active size and equal sync polarities; the periods and the
 * sync widths may move by one count between two measures and are not compared. This is the rule
 * for plan values (the stable measure, the stored plan): a V total one line off is another plan
 * (a plan made from the V total 1546 of the 1545-line mode, the return
 * by the fast path then ended in DS_HOLD E_FIFO). Context: any (pure).
 *
 * Return: true when the two describe the same mode.
 */
bool video_timing_same(const struct video_timing XDATA *a,
		       const struct video_timing XDATA *b) BANKED
{
	return same_shape(a, b) && a->v_total == b->v_total;
}

/**
 * video_timing_same_field() - do two measures of an interlaced input show the same mode
 * @a: one measure
 * @b: the other measure
 *
 * video_timing_same() with the V total within VIDEO_VTOTAL_SLACK: the measure's V period is one
 * VS period, so the two fields of an interlaced input read N and N + 1 lines
 * (spec/video/interlace.md D6, R2; CTA-861 field totals). Only for an input both field checks
 * call interlaced (design:interlace); the caller keeps the shorter field. Context: any (pure).
 *
 * Return: true when the two describe the same interlaced mode.
 */
bool video_timing_same_field(const struct video_timing XDATA *a,
			     const struct video_timing XDATA *b) BANKED
{
	/* if / return, no compare return (SDCC bit area) */
	if (!same_shape(a, b) || count_diff(a->v_total, b->v_total) > VIDEO_VTOTAL_SLACK)
		return false;
	return true;
}

/**
 * video_timing_same_rate() - same mode at the same line rate, exactly
 * @a: one measure
 * @b: the other measure
 *
 * video_timing_same() and line periods within VIDEO_PERIOD_SLACK: 2048x1536 at 30 and at 60 Hz
 * have the same totals and differ only in the line period (H period 1892 at N30,
 * 946 at N60), so the plan (DPLL clock, stream) is the same only when this holds. Context: any
 * (pure).
 *
 * Return: true when one display plan serves both.
 */
bool video_timing_same_rate(const struct video_timing XDATA *a,
			    const struct video_timing XDATA *b) BANKED
{
	/* video_timing_same() spelled out: a call of the BANKED form costs a trampoline round trip
	 */
	return same_shape(a, b) && a->v_total == b->v_total &&
	       count_diff(a->h_period, b->h_period) <= VIDEO_PERIOD_SLACK;
}

/**
 * video_timing_near_rate() - could a pop be the held mode (the glitch decision only)
 * @a: one measure (the pop)
 * @b: the other measure (the held timing or the vote candidate)
 *
 * video_timing_same_rate() with the V total within VIDEO_VTOTAL_SLACK: the off-line pop counts
 * the frame in lines and moves by one line (1544 / 1546 pops of the
 * 1545-line mode raised the glitch class). Never a rule for plan values. Context: any (pure).
 *
 * Return: true when the pop does not show another mode.
 */
bool video_timing_near_rate(const struct video_timing XDATA *a, const struct video_timing XDATA *b)
{
	return same_shape(a, b) && count_diff(a->v_total, b->v_total) <= VIDEO_VTOTAL_SLACK &&
	       count_diff(a->h_period, b->h_period) <= VIDEO_PERIOD_SLACK;
}

/**
 * video_sync_pulse() - sync pulse width from the measured width of one sync phase
 * @phase: the measured phase, in the unit of @period
 * @period: the line period (H) or the frame in lines (V)
 *
 * The pulse is the shorter of the two phases whatever the polarity: a negative sync measures the
 * long phase (H 1863 of 1892 counts, V 1540 of 1545 lines at
 * 2048x1536@30, pulse 29 counts = 32 px and 5 lines). Context: any (pure).
 *
 * Return: the pulse width in the unit of @period.
 */
uint16_t video_sync_pulse(uint16_t phase, uint16_t period) BANKED
{
	uint16_t rest = period - phase;

	return rest < phase ? rest : phase;
}

/* |x - y| <= VIDEO_ACTIVE_SLACK */
static bool near(uint16_t x, uint16_t y)
{
	uint16_t diff = x > y ? (uint16_t)(x - y) : (uint16_t)(y - x);

	return diff <= VIDEO_ACTIVE_SLACK;
}

/**
 * video_window_fits() - does the active area of the search agree with the measure
 * @w: active area from the boundary search (inclusive start and end)
 * @t: the measure
 *
 * Sanity check before a timing is published: width and height of @w within VIDEO_ACTIVE_SLACK of
 * the measured active size, and the area inside the totals. Context: any (pure).
 *
 * Return: true when it fits.
 */
bool video_window_fits(const struct video_window XDATA *w,
		       const struct video_timing XDATA *t) BANKED
{
	if (w->h_end < w->h_start || w->v_end < w->v_start)
		return false;
	if (w->h_end >= t->h_total || w->v_end >= t->v_total)
		return false;
	return near((uint16_t)(w->h_end - w->h_start + 1u), t->h_active) &&
	       near((uint16_t)(w->v_end - w->v_start + 1u), t->v_active);
}

/**
 * video_timing_counting() - does a measured timing count toward a timing change
 * @t: the measured timing (measure_read())
 * @count: TMDS clock detector count of the same moment (hdmirx_clkdet_count())
 * @tol_shift: tolerance as a shift of the clock: +- (clock >> tol_shift) (design:measure: 6)
 *
 * design:measure (reference build run-time monitor step): a counting pop has an H period above 0, a
 * V period longer than its active height, an H total longer than its active width, and H total x
 * line rate equal to the detector's clock within the tolerance. Line rate = CHIP_MEAS_CLK_KHZ / H
 * period, the measure clock halved above CHIP_MEAS_DIV2_100KHZ (seq/rx_measure.tsv step 15).
 * Precondition (enforced by svc_hdmi): 8-bit colour, TMDS clock = pixel clock. Context: main
 * (writes the long division's operands, lib/long_div.h).
 *
 * Return: true when the pop counts.
 */
bool video_timing_counting(const struct video_timing XDATA *t, uint16_t count,
			   uint8_t tol_shift) BANKED
{
	uint16_t rate_100khz = tmds_rate_100khz(count);

	if (!t->h_period || t->v_period <= t->v_active || t->h_total <= t->h_active)
		return false;
	/*
	 * the long division (lib/long_div.h); its operands also hold the 32-bit steps after it, so
	 * the compiler needs no temporaries in internal RAM for them
	 */
	if (rate_100khz >= CHIP_MEAS_DIV2_100KHZ)
		LDIV.n = t->h_total * (CHIP_MEAS_CLK_KHZ >> 1);
	else
		LDIV.n = t->h_total * CHIP_MEAS_CLK_KHZ;
	LDIV.d = t->h_period;
	long_div_far(); /* LDIV.q: H total x line rate, kHz */
	LDIV.d = rate_100khz * KHZ_PER_100KHZ;
	if (LDIV.q < LDIV.d)
		LDIV.n = LDIV.d - LDIV.q;
	else
		LDIV.n = LDIV.q - LDIV.d;
	LDIV.d >>= tol_shift;
	if (LDIV.n > LDIV.d) /* further apart than the tolerance */
		return false;
	return true;
}

/**
 * video_pop_vote() - debounce one off-line measure pop against the held timing
 * @v: vote state of this input (zeroed at RX_ACTIVE entry)
 * @pop: the timing of the pop
 * @held: the timing the display plan was made for
 * @counting: video_timing_counting() of @pop
 * @agree: consecutive counting pops that make a timing change (POP_AGREE)
 * @step: the same for the held mode with a V total one line off
 *
 * design:measure (reference build run-time monitor step): a pop that does not count is garbled
 *(POP_BAD, a glitch); a counting pop on the held timing (video_timing_near_rate()) resets the vote
 *(POP_SAME); a counting pop on another timing starts or extends the vote for that timing (POP_WAIT)
 *and @agree agreeing pops in a row are a timing change (POP_CHANGE). A pop on a third timing
 *restarts the vote, so disagreeing pops never count.
 *
 * A pop one line off the held V total is no glitch (POP_STEP), but it votes for that V total:
 * jitter goes back to the held one or to its other side (two lines apart, the vote restarts), a
 * source that changed its V total by one line stays, and the held plan does not fit it
 *. @step such pops in a row are a timing change. Context: any (pure).
 *
 * Return: POP_SAME, POP_BAD, POP_WAIT, POP_CHANGE or POP_STEP.
 */
uint8_t video_pop_vote(struct pop_vote XDATA *v, const struct video_timing XDATA *pop,
		       const struct video_timing XDATA *held, bool counting, uint8_t agree,
		       uint8_t step) BANKED
{
	uint8_t other = POP_WAIT;

	if (!counting) {
		v->agree = 0u;
		return POP_BAD;
	}
	if (video_timing_near_rate(pop, held)) {
		if (pop->v_total == held->v_total) {
			v->agree = 0u;
			return POP_SAME;
		}
		other = POP_STEP;
		agree = step;
	}
	if (v->agree && video_timing_near_rate(pop, (const struct video_timing XDATA *)&v->cand)) {
		v->agree++;
	} else {
		xdata_copy(v->cand.key, (const uint8_t XDATA *)pop, sizeof(v->cand.key));
		v->agree = 1u;
	}
	return v->agree >= agree ? POP_CHANGE : other;
}
