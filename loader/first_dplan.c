// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The plan of loader/first_dplan.h in 32-bit integers. The rules are those of spec/video and
 * seq/disp_timing.tsv for a picture without memory; tests/host/test_first_dplan.c compares it
 * with lib/mode_policy.c and lib/disp_plan.c, which are proven on another board.
 */
#include "loader/first_dplan.h"

/* spec/first.md: one count of the clock detector */
#define DP_COUNT_HZ 26984UL

/*
 * the panel's range (spec/panel/lp097qx1.md): data sheet, line rate
 * the rest
 */
#define DP_DCLK_AIM  205210000UL /* 2208 x 1549 x 60 Hz, the panel's own clock */
#define DP_DH_MIN    2160u
#define DP_DH_MAX    2348u
#define DP_LINE_MAX  101200UL /* Hz */
#define DP_LINE_MIN  32000UL  /* 1080p at 24 Hz gives 38400 */
#define DP_IN_MAX    200000UL /* Hz, above it the 32 bits would not do */
#define DP_DH_STEP   4u       /* as seq/display_freerun.tsv */
#define DP_LAST_LESS 150u     /* spec/video/disp_plan.tsv: the last line is so much shorter */

/* the display PLL */
#define DP_M_LESS   2u          /* the register has the factor less 2 */
#define DP_PLL_LOW  142000000UL /* the lowest PLL clock; the factory's: 140.75 */
#define DP_PLL_STEP 3579545UL   /* crystal 14.31818 MHz / 4 */
#define DP_PLL_WANT 3355823UL   /* the step x 15 / 16, so that the offset has room */
#define DP_DIV_MAX  2u
#define DP_LOOP     0x7Au
#define DP_M_LOOP1  0x2Fu /* the loop's charge pump goes up by one from here on */
#define DP_M_LOOP2  0x3Du
#define DP_M_LOOP3  0x4Bu

/* the capture (seq/disp_capture.tsv step 3) */
#define DP_H_START_MIN 10u
#define DP_H_DELAY_MAX 973u

#define DP_BUF_LINES   2u /* whole lines in the buffer, and half a one more */
#define DP_V_START_MIN 4u /* with 2.5 lines more it is past the display's start of 6 */

#define DP_HALF   2u     /* half a divisor is added first: rounded to the nearest */
#define DP_BITS   20u    /* of a fraction, a millionth */
#define DP_FAR    16384u /* counts an error of the clock may have, at most 1 percent */
#define DP_FAR_OF 100u   /* that 1 percent */

struct first_dplan_in XDATA first_dplan_in;
struct first_dplan XDATA first_dplan;

/* @num / @den as a fraction of @bits bits; @num < @den < 2 to the power of 31 */
static uint32_t dp_frac(uint32_t num, uint32_t den, uint8_t bits)
{
	uint32_t q = 0u;

	while (bits-- != 0u) {
		num <<= 1;
		q <<= 1;
		if (num >= den) {
			num -= den;
			q |= 1u;
		}
	}
	return q;
}

/* the PLL for @hz */
static void dp_pll(uint32_t hz)
{
	uint32_t top;
	uint8_t n;

	first_dplan.div = 0u;
	while (hz < DP_PLL_LOW && first_dplan.div != DP_DIV_MAX) {
		hz <<= 1;
		first_dplan.div++;
	}
	n = (uint8_t)((hz + DP_PLL_WANT / DP_HALF) / DP_PLL_WANT);
	top = n * DP_PLL_STEP;
	first_dplan.offset = (uint16_t)dp_frac(top - hz, top, DPLAN_OFFSET_BITS);
	first_dplan.m = n - DP_M_LESS;
	first_dplan.loop = DP_LOOP;
	if (first_dplan.m >= DP_M_LOOP1)
		first_dplan.loop++;
	if (first_dplan.m >= DP_M_LOOP2)
		first_dplan.loop++;
	if (first_dplan.m >= DP_M_LOOP3)
		first_dplan.loop++;
}

/* input lines of @lines display lines, in clocks of the input */
static uint32_t dp_lines_in(uint16_t lines)
{
	return (uint32_t)first_dplan_in.h_total * lines * first_dplan_in.height / DPLAN_HEIGHT;
}

/*
 * the delay from the input V sync to the display's: the line buffer has some lines when the first
 * is shown (seq/disp_sync_delay.tsv)
 */
static void dp_delay(void)
{
	uint32_t d;
	uint32_t before;
	uint16_t h = first_dplan_in.h_start;

	/* 2.5 lines, 3 when lines are made between them */
	d = (uint32_t)first_dplan_in.h_total * (first_dplan_in.v_start + DP_BUF_LINES);
	d += first_dplan_in.height == DPLAN_HEIGHT ? first_dplan_in.h_total / DP_HALF :
						     first_dplan_in.h_total;
	d += h > DP_H_DELAY_MAX + DP_H_START_MIN ? h - DP_H_DELAY_MAX : DP_H_START_MIN;
	before = (uint32_t)first_dplan.dh * DPLAN_V_START + DPLAN_H_START;
	before = before * first_dplan_in.height / DPLAN_HEIGHT * first_dplan_in.h_total /
		 first_dplan.dh;
	d -= before;
	/* the display V sync has to end before the capture starts */
	h = (uint16_t)((d + dp_lines_in(DPLAN_V_SYNC)) / first_dplan_in.h_total) + 1u;
	first_dplan.shift = 0u;
	if (h >= first_dplan_in.v_start) {
		h = h - first_dplan_in.v_start + 1u;
		first_dplan.shift =
			(uint16_t)((uint32_t)h * DPLAN_HEIGHT / first_dplan_in.height) + 1u;
		d -= dp_lines_in(first_dplan.shift);
	}
	first_dplan.lines = (uint16_t)(d / first_dplan_in.h_total);
	first_dplan.rest = (uint16_t)(d - (uint32_t)first_dplan.lines * first_dplan_in.h_total);
}

bool first_dplan_make(void)
{
	uint32_t hz = first_dplan_in.clock * DP_COUNT_HZ;
	uint32_t t;
	uint16_t n;

	if (first_dplan_in.width == 0u || first_dplan_in.height == 0u ||
	    first_dplan_in.width > DPLAN_WIDTH || first_dplan_in.height > DPLAN_HEIGHT ||
	    first_dplan_in.width >= first_dplan_in.h_total ||
	    first_dplan_in.height >= first_dplan_in.v_total ||
	    first_dplan_in.v_start < DP_V_START_MIN ||
	    first_dplan_in.v_start >= first_dplan_in.v_total)
		return false;
	/* the display's line rate, then a line as long as the panel's own clock allows */
	hz /= first_dplan_in.h_total;
	if (hz > DP_IN_MAX)
		return false;
	hz = hz * DPLAN_HEIGHT / first_dplan_in.height;
	if (hz > DP_LINE_MAX || hz < DP_LINE_MIN)
		return false;
	first_dplan.dh = (uint16_t)(DP_DCLK_AIM / hz + DP_DH_STEP / DP_HALF) &
			 (uint16_t)~(DP_DH_STEP - 1u);
	if (first_dplan.dh < DP_DH_MIN)
		first_dplan.dh = DP_DH_MIN;
	if (first_dplan.dh > DP_DH_MAX)
		first_dplan.dh = DP_DH_MAX;
	/* whole lines before the short one, the nearest number to the length of the input frame */
	t = (uint32_t)first_dplan_in.v_total * DPLAN_HEIGHT;
	n = (uint16_t)(t / first_dplan_in.height);
	t -= (uint32_t)n * first_dplan_in.height;
	if (t * first_dplan.dh + (uint32_t)DP_LAST_LESS * first_dplan_in.height <
	    (uint32_t)first_dplan_in.height * (first_dplan.dh / DP_HALF))
		n--;
	first_dplan.dv = n + 1u;
	if (n <= DPLAN_HEIGHT + DPLAN_V_START)
		return false;
	first_dplan.frame = (uint32_t)first_dplan.dv * first_dplan.dh - DP_LAST_LESS;
	dp_pll(hz * first_dplan.dh);
	dp_delay();
	return first_dplan.dv > DPLAN_HEIGHT + DPLAN_V_START + first_dplan.shift;
}

uint32_t first_dplan_want(uint32_t count)
{
	/* the active part of a frame, of the display and of the input */
	uint32_t d = dp_frac((DPLAN_HEIGHT - 1u) * (uint32_t)first_dplan.dh + DPLAN_WIDTH,
			     first_dplan.frame, DP_BITS);
	uint32_t i = dp_frac((first_dplan_in.height - 1u) * (uint32_t)first_dplan_in.h_total +
				     first_dplan_in.width,
			     (uint32_t)first_dplan_in.h_total * first_dplan_in.v_total, DP_BITS);

	/* they differ by half a display line at most: some hundred of a million */
	return d >= i ? count + count * (d - i) / i : count - count * (i - d) / i;
}

bool first_dplan_trim(uint32_t count, uint32_t want)
{
	bool slow = count > want;
	uint32_t by = slow ? count - want : want - count;

	if (count == 0u || by >= DP_FAR || by > want / DP_FAR_OF)
		return false;
	/* the clock is DPLAN_OFFSET_ONE - offset parts of the PLL */
	by = (by * (DPLAN_OFFSET_ONE - first_dplan.offset) + count / DP_HALF) / count;
	if (slow) {
		if (by > first_dplan.offset)
			return false;
		first_dplan.offset -= (uint16_t)by;
	} else {
		if (first_dplan.offset + by > DPLAN_OFFSET_MAX)
			return false;
		first_dplan.offset += (uint16_t)by;
	}
	return true;
}
