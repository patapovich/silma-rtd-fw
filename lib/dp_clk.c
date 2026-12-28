// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Stream clock and made timing of the DP receiver (lib/dp_clk.h). The rules are facts read from
 * the factory firmware's register values over modes and link rates; the
 * arithmetic is Silma's.
 */
#include "lib/dp_clk.h"
#include "lib/long_div.h"
#include "lib/work_arena.h"

/* the PLL's reference: the link clock over the rate code, 13.5 MHz at every link rate */
#define REF_KHZ 13500u
/* the VCO runs from 270 to 600 MHz; a slower pixel clock is divided down from it */
#define VCO_MIN_KHZ 270000ul
#define VCO_MAX_KHZ 600000ul
/* the smallest M whose VCO, 10 % up, still reaches the wanted one */
#define REF_UP_KHZ 14850u
/* the PLL's codes hold the divider less 2 */
#define CODE_LESS 2u
/* the largest second divider, and the lowest pixel clock it reaches (VCO_MIN_KHZ / 32) */
#define DIV_S_MAX     16u
#define PIXEL_MIN_KHZ 8500ul
/* the offset's unit is 1 / 2^21 of the clock, taken in two divisions of 16 and 5 bits */
#define OFFS_BITS_HI 16u
#define OFFS_BITS_LO 5u
/* proportional code of the settled tracking: 2 x offset / 31 - 2 */
#define TRACK_DIV  31u
#define TRACK_LESS 2u
/* half a line in 27 MHz clocks = h_total x 13.5 MHz / pixel clock; 12 bits */
#define HALF_LINE_MAX 0x0FFFu
/* line rate over 33 kHz, from the half line: 13500 / 33 */
#define EVERY_NUM 409u
#define EVERY_MAX 15u
/* below this pixel clock the wide phase error limit */
#define SLOW_KHZ 50000ul
/*
 * The made V sync comes DP_CLK_V_LESS() lines, 8 pixels and the video FIFO's fill after the
 * source's blank mark; the fill is 6144 bits of the stream in whole pixels: 256 pixels of three
 * components of 8 bits, 384 of a 4:2:2 stream's two
 */
#define FILL(bits) (6144u / (bits))
static const uint16_t CODE fill[] = {
	FILL(18u), FILL(24u), FILL(30u), FILL(36u), FILL(48u), /* three components */
	FILL(12u), FILL(16u), FILL(20u), FILL(24u), FILL(32u), /* DP_CLK_HALF */
};

/* half link clocks in a pixel: rate code x 13.5 MHz / pixel clock, halved to fit 32 bits */
#define HALF_REF_KHZ (REF_KHZ / 2u)

/*
 * The working values live in the shared work arena (lib/work_arena.h), each written before it is
 * read within one dp_clk_plan(): 32-bit locals would spill into internal RAM
 */
struct clk_work {
	struct long_div div; /* first: LDIV */
	uint32_t vco;        /* the wanted VCO clock in kHz */
	uint32_t a;          /* a sum in steps */
	uint32_t pixel_khz;  /* the source's pixel clock */
	uint16_t h_total;    /* and line */
	uint16_t khz;        /* a clock in 16 kHz steps: enough for the limits */
	uint16_t blank;      /* pixels or lines, then the kHz from M x 13.5 MHz to the VCO */
	uint8_t m;
	uint8_t v_less; /* lines from the source's blank to the made V sync */
};

LONG_DIV_FIRST(struct clk_work, div);
WORK_ARENA_FITS(struct clk_work);

#define w (*WORK_ARENA(struct clk_work))

/* pixel clock limits in steps of w.khz, one compare in 16 bits */
#define KHZ16(khz) ((uint16_t)((khz) >> 4u))

/* the output dividers for the pixel clock in w.vco, which becomes the VCO's clock */
static void dividers(struct dp_clk XDATA *c)
{
	uint8_t s = 0u;

	c->div_o = 0u;
	if (w.khz < KHZ16(VCO_MIN_KHZ)) {
		c->div_o = 1u;
		w.vco <<= 1u;
		w.khz <<= 1u;
	}
	while (w.khz < KHZ16(VCO_MIN_KHZ) && s < DIV_S_MAX) {
		s = (s == 0u) ? 1u : (uint8_t)(s << 1u);
		w.vco <<= 1u;
		w.khz <<= 1u;
	}
	c->div_s = s;
}

/* M, the offset from M x 13.5 MHz to the wanted VCO clock, the settled tracking's code */
static void pll(struct dp_clk XDATA *c)
{
	w.div.n = w.vco;
	w.div.n += REF_UP_KHZ - 1u;
	w.div.d = REF_UP_KHZ;
	long_div_far();
	w.m = (uint8_t)w.div.q;
	c->pll_m = w.m - CODE_LESS;
	w.div.d = REF_KHZ;
	w.div.d *= w.m;
	/* 0 to 54545: M is the smallest one that reaches the VCO clock 10 % up */
	w.blank = (uint16_t)w.vco;
	w.blank -= (uint16_t)w.div.d;
	w.div.n = w.blank;
	w.div.n <<= OFFS_BITS_HI;
	long_div_far();
	w.a = w.div.q;
	w.a <<= OFFS_BITS_LO;
	w.div.n <<= OFFS_BITS_LO; /* the remainder goes on */
	long_div_far();
	/* below 32: into the bits just shifted in; both compilers keep the low byte first */
	*(uint8_t XDATA *)&w.a |= (uint8_t)w.div.q;
	c->offs_hi = HI8_24(w.a);
	c->offs_mid = HI8(w.a);
	c->offs_lo = LO8(w.a);
	w.a <<= 1u;
	w.div.n = w.a;
	w.div.d = TRACK_DIV;
	long_div_far();
	c->track_p = (uint16_t)w.div.q - TRACK_LESS;
}

/* half a line, and how often the tracking looks */
static void line(struct dp_clk XDATA *c)
{
	uint8_t n = EVERY_MAX;

	w.div.n = w.h_total;
	w.div.n *= REF_KHZ;
	w.div.d = w.pixel_khz;
	long_div_far();
	c->half_line = HALF_LINE_MAX;
	if (w.div.q < HALF_LINE_MAX)
		c->half_line = (uint16_t)w.div.q;
	if (c->half_line > EVERY_NUM / EVERY_MAX)
		n = (uint8_t)(EVERY_NUM / c->half_line);
	c->every = n;
}

/* the delay of the made V sync */
static void delay(uint8_t link_bw, uint8_t depth, struct dp_clk XDATA *c)
{
	w.div.n = w.h_total;
	w.div.n *= w.v_less;
	w.div.n += DP_CLK_H_START_LESS;
	w.div.n += fill[depth];
	w.div.n *= link_bw;
	w.div.n *= HALF_REF_KHZ;
	w.div.d = w.pixel_khz;
	w.div.d >>= 1u;
	long_div_far();
	c->vs_delay = (uint16_t)w.div.q;
	c->vs_delay_hi = HI8_24(w.div.q);
}

#if POLICY_BOB
void dp_clk_field(const struct video_timing XDATA *t, uint8_t link_bw, uint8_t depth, uint8_t less,
		  struct dp_clk XDATA *c)
{
	w.h_total = t->h_total;
	w.pixel_khz = t->pixel_khz;
	w.v_less = less;
	w.v_less++;
	delay(link_bw, depth, c);
	c->vs_late = c->vs_delay;
	c->vs_late_hi = c->vs_delay_hi;
	w.v_less = less;
	delay(link_bw, depth, c);
}
#endif

uint16_t dp_clk_vary(const struct video_timing XDATA *t, uint8_t depth)
{
	uint16_t n = t->h_active >> 1u;

	if (n > fill[depth])
		n = fill[depth];
	n += t->h_total - t->h_active - DP_CLK_VARY_H_START;
	return n >> 1u;
}

bool dp_clk_plan(const struct video_timing XDATA *t, uint8_t link_bw, uint8_t depth,
		 struct dp_clk XDATA *c)
{
	if (t->pixel_khz >= VCO_MAX_KHZ || t->h_total > DP_CLK_H_TOTAL_MAX)
		return false;
	w.pixel_khz = t->pixel_khz;
	w.h_total = t->h_total;
	w.vco = w.pixel_khz;
	w.a = w.vco;
	w.a >>= 4u;
	w.khz = (uint16_t)w.a;
	if (w.khz < KHZ16(PIXEL_MIN_KHZ))
		return false;
	/* the made syncs need their widths before the active area */
	w.blank = w.h_total;
	w.blank -= t->h_active;
	if (w.blank <= DP_CLK_H_BLANK_LESS)
		return false;
	w.blank = t->v_total;
	w.blank -= t->v_active;
	if (w.blank < DP_CLK_V_BLANK_MIN)
		return false;
	w.v_less = DP_CLK_V_LESS(w.blank);
	c->slow = (w.khz < KHZ16(SLOW_KHZ)) ? 1u : 0u;
	dividers(c);
	pll(c);
	line(c);
	delay(link_bw, depth, c);
	return true;
}

/*
 * The factory's code from M and the VCO's gain, which falls from 1 to 0.57 over the calibration
 * codes; in 256ths of a step, then a fixed line through its values (they agree at every M of the
 * PLL's range, 19 to 45)
 */
#define PUMP_GAIN_MAX  65u
#define PUMP_GAIN_CAL2 46u
#define PUMP_GAIN_CAL3 37u
#define PUMP_SHIFT     8u
#define PUMP_MUL       4u
#define PUMP_SUB       5u
#define PUMP_DIV       10u

uint8_t dp_clk_pump(uint8_t pll_m, uint8_t cal)
{
	uint8_t gain = PUMP_GAIN_MAX;
	uint8_t n;

	if (cal == 2u)
		gain = PUMP_GAIN_CAL2;
	else if (cal == 3u)
		gain = PUMP_GAIN_CAL3;
	n = (uint8_t)((uint16_t)((uint16_t)(pll_m + CODE_LESS) * gain) >> PUMP_SHIFT);
	n = (uint8_t)(n * PUMP_MUL);
	if (n < PUMP_SUB)
		return 0u;
	return (uint8_t)((uint8_t)(n - PUMP_SUB) / PUMP_DIV);
}
