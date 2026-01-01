// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Main stream attribute check of the DP input (lib/dp_msa.h): Silma's own, from VESA DisplayPort
 * 1.2 sections 2.2.4 (the attributes, MISC0 / MISC1 codes) and 2.2.5 (stream clock = M / N x link
 * symbol clock). Pure: no register, no state beyond the work arena; it writes only the caller's
 * records.
 */
#include "lib/dp_msa.h"
#include "lib/dp_clk.h" /* the limits of the made timing */
#include "lib/dpcd.h"   /* rate codes, DPCD_LANES_MAX */
#include "lib/work_arena.h"
#include "lib/xcopy.h" /* XDATA_COPY */

/* link symbol clock per unit of the rate code: code x 0.27 Gbit/s, 10 bits a symbol */
#define KHZ_PER_BW 27000ul
/* M and N are 24-bit values */
#define MN_BITS 24u
#define MN_MASK 0xFFFFFFul
/* one symbol carries 8 bits of the stream after 8b/10b coding */
#define BITS_PER_SYMBOL 8u
/*
 * overflow guard of the pixel clock: M / N at or above this is refused before the
 * multiply; the link capacity check bounds real streams far lower (at least 6 bits a pixel)
 */
#define RATIO_MAX (DPCD_LANES_MAX * BITS_PER_SYMBOL)

/* MISC0 bits 7:5 colour depth, bits 2:1 component format */
#define MISC0_FMT_M 0x03u
/* the reserved component format code of MISC0 */
#define FMT_RESERVED 3u
/*
 * bits per component of the depth codes: codes 0-3 = 6, 8, 10, 12 (6 + 2 x code), code 4
 * = 16, codes 5-7 reserved
 */
#define DEPTH_BASE    6u
#define DEPTH_STEP    2u
#define DEPTH_CODE_16 4u
#define DEPTH_BITS_16 16u
/*
 * components a pixel carries: RGB / 4:4:4 three, 4:2:2 two on average, one component
 * one
 */
#define COMP_THREE 3u
#define COMP_TWO   2u

/*
 * Every 32-bit temporary of this module, in the shared work arena (lib/work_arena.h), each written
 * before it is read within one call of a public verb: SDCC would otherwise spill them to internal
 * RAM, which the image has no room for (design:memory-map)
 */
struct msa_work {
	uint32_t a;            /* mul_div: the factor a, then a / c */
	uint32_t ar;           /* a % c */
	uint32_t b;            /* the factor taken bit by bit */
	uint32_t c;            /* the divisor */
	uint32_t q;            /* quotient so far */
	uint32_t r;            /* remainder so far, below c */
	uint32_t bit;          /* the bit of b taken now */
	uint32_t khz;          /* the pixel clock of the attributes */
	uint32_t need;         /* stream bits per ms: pixel clock x bits per pixel */
	uint32_t cap;          /* link bits per ms: lanes x symbol clock x 8 */
	uint16_t room;         /* one axis: the total minus the start */
	struct dp_msa m;       /* the caller's attributes, copied in */
	struct video_timing t; /* the record, copied out when every check passed */
	uint8_t bpp;           /* dp_msa_refusal(): bits per pixel of the copied attributes */
	uint8_t reason;        /* dp_msa_refusal(): POLICY_REASON_* */
	uint8_t unit;          /* dp_msa_refusal(): POLICY_UNIT_* of sc.q (value), sc.cap (limit) */
};

WORK_ARENA_FITS(struct msa_work);

#define sc (*WORK_ARENA(struct msa_work))

/* sc.r < sc.c after a doubling or an addition: one subtraction keeps it so, the quotient counts */
static void carry(void)
{
	if (sc.r >= sc.c) {
		sc.r -= sc.c;
		sc.q++;
	}
}

/*
 * (sc.a x sc.b) / sc.c rounded to the nearest whole number without a 64-bit product: b is taken
 * one bit at a time from its top (bit MN_BITS - 1), quotient and remainder doubled and a / c added
 * per set bit, the remainder kept below c. Needs b < 2^MN_BITS, 0 < c < 2^31 and a result below
 * 2^32. Result in sc.q.
 */
static void mul_div(void)
{
	sc.ar = sc.a % sc.c;
	sc.a = sc.a / sc.c;
	sc.q = 0u;
	sc.r = 0u;
	for (sc.bit = (uint32_t)1u << (MN_BITS - 1u); sc.bit != 0u; sc.bit >>= 1) {
		sc.q <<= 1;
		sc.r <<= 1;
		carry();
		if ((sc.b & sc.bit) != 0u) {
			sc.q += sc.a;
			sc.r += sc.ar;
			carry();
		}
	}
	/* round half up: 2 r >= c counts one more */
	sc.r <<= 1;
	carry();
}

/* the pixel clock of M = sc.b and N = sc.c on a rate code, into sc.q (0: M / N fits no link) */
static void pixel_khz(uint8_t link_bw)
{
	sc.b &= MN_MASK;
	sc.c &= MN_MASK;
	sc.q = 0u;
	if (sc.c == 0u || sc.b / sc.c >= RATIO_MAX)
		return;
	sc.a = (uint32_t)link_bw * KHZ_PER_BW;
	mul_div();
}

uint32_t dp_msa_pixel_khz(uint8_t link_bw, uint32_t mvid, uint32_t nvid)
{
	sc.b = mvid;
	sc.c = nvid;
	pixel_khz(link_bw);
	return sc.q;
}

uint8_t dp_msa_depth(uint8_t misc0)
{
	uint8_t depth = (uint8_t)(misc0 >> DP_MSA_MISC0_DEPTH_SHIFT);

	if (depth > DEPTH_CODE_16)
		return 0u;
	if (depth == DEPTH_CODE_16)
		return DEPTH_BITS_16;
	return (uint8_t)(DEPTH_BASE + DEPTH_STEP * depth);
}

uint8_t dp_msa_comp(uint8_t misc0, uint8_t misc1)
{
	uint8_t fmt = (uint8_t)((misc0 >> DP_MSA_MISC0_FMT_SHIFT) & MISC0_FMT_M);

	if ((misc1 & DP_MSA_MISC1_Y_ONLY) != 0u)
		return DP_MSA_COMP_Y_ONLY;
	if (fmt == FMT_RESERVED)
		return DP_MSA_COMP_RESERVED;
	return fmt;
}

uint8_t dp_msa_bpp(uint8_t misc0, uint8_t misc1)
{
	uint8_t depth = dp_msa_depth(misc0);
	uint8_t comp = dp_msa_comp(misc0, misc1);

	if (comp == DP_MSA_COMP_Y_ONLY)
		return depth;
	if (comp == DP_MSA_COMP_YCC422)
		return (uint8_t)(depth * COMP_TWO);
	if (comp == DP_MSA_COMP_RESERVED)
		return 0u;
	return (uint8_t)(depth * COMP_THREE);
}

/*
 * The checks below read the copied attributes in small functions, each value once, and give a
 * result code, not a bool: SDCC keeps a value loaded earlier in the same function, or a bool
 * result, in internal RAM otherwise, and the image has none left
 */

/* one axis: start + active within the total, the sync within the start (16-bit, no carry) */
static uint8_t axis_check(uint16_t total, uint16_t start, uint16_t active, uint16_t sync,
			  uint8_t bad)
{
	if (start > total || sync > start)
		return bad;
	sc.room = total - start;
	if (active > sc.room)
		return bad;
	return DP_MSA_OK;
}

/* a total, an active size, a sync width, M or N of 0 */
static uint8_t zero_check(void)
{
	if (sc.m.h_total == 0u || sc.m.h_active == 0u || sc.m.h_sync == 0u)
		return DP_MSA_ZERO;
	if (sc.m.v_total == 0u || sc.m.v_active == 0u || sc.m.v_sync == 0u)
		return DP_MSA_ZERO;
	sc.b = sc.m.mvid & MN_MASK;
	if (sc.b == 0u)
		return DP_MSA_ZERO;
	sc.c = sc.m.nvid & MN_MASK;
	if (sc.c == 0u)
		return DP_MSA_ZERO;
	return DP_MSA_OK;
}

/* the sizes of the copied attributes: DP_MSA_OK or the first failed check */
static uint8_t frame_check(void)
{
	uint8_t res = zero_check();

	if (res != DP_MSA_OK)
		return res;
	res = axis_check(sc.m.h_total, sc.m.h_start, sc.m.h_active, sc.m.h_sync, DP_MSA_H);
	if (res != DP_MSA_OK)
		return res;
	return axis_check(sc.m.v_total, sc.m.v_start, sc.m.v_active, sc.m.v_sync, DP_MSA_V);
}

/* the record of the copied attributes and the pixel clock in sc.khz */
static void record_fill(void)
{
	sc.t.h_total = sc.m.h_total;
	sc.t.v_total = sc.m.v_total;
	sc.t.h_active = sc.m.h_active;
	sc.t.v_active = sc.m.v_active;
	sc.t.h_sync = sc.m.h_sync;
	sc.t.v_sync = sc.m.v_sync;
	sc.t.h_period = 0u;
	sc.t.v_period = 0u;
	sc.t.pixel_khz = sc.khz;
	sc.t.polarity = sc.m.polarity;
}

uint8_t dp_msa_check(const struct dp_msa XDATA *m, uint8_t link_bw, uint8_t lanes,
		     struct video_timing XDATA *t) BANKED
{
	uint8_t res;

	if (link_bw != DPCD_LINK_BW_1_62 && link_bw != DPCD_LINK_BW_2_7 &&
	    link_bw != DPCD_LINK_BW_5_4)
		return DP_MSA_LINK;
	if (lanes != 1u && lanes != DPCD_LANES_MAX >> 1 && lanes != DPCD_LANES_MAX)
		return DP_MSA_LINK;
	/* one copy: the fields at fixed addresses, no pointer temporaries */
	XDATA_COPY(sc.m, *m);
	res = frame_check();
	if (res != DP_MSA_OK)
		return res;
	res = dp_msa_bpp(sc.m.misc0, sc.m.misc1);
	if (res == 0u)
		return DP_MSA_FMT;
	/* 0 = M / N beyond any link; else pixel clock x bits per pixel <= lanes x symbol clock x 8
	 */
	/* M and N are in sc.b and sc.c since zero_check() */
	pixel_khz(link_bw);
	sc.khz = sc.q;
	record_fill();
	XDATA_COPY(*t, sc.t);
	if (sc.khz == 0u)
		return DP_MSA_BW;
	sc.need = sc.khz * res;
	sc.cap = (uint32_t)link_bw * KHZ_PER_BW;
	sc.cap *= (uint8_t)(lanes * BITS_PER_SYMBOL);
	if (sc.need > sc.cap)
		return DP_MSA_BW;
	return DP_MSA_OK;
}

/*
 * The facts of a stream the link cannot carry, from the copied attributes: its pixel clock in
 * sc.q, the highest clock the link carries at its bits per pixel in sc.cap. clock x bpp > lanes x
 * symbol clock x 8 <=> clock > floor(that / bpp), so the value is above the limit.
 */
static void bw_facts(uint8_t link_bw, uint8_t lanes)
{
	sc.bpp = dp_msa_bpp(sc.m.misc0, sc.m.misc1);
	sc.b = sc.m.mvid;
	sc.c = sc.m.nvid;
	pixel_khz(link_bw);
	if (sc.q == 0u || sc.bpp == 0u) {
		sc.q = 0u;
		return;
	}
	sc.cap = (uint32_t)link_bw * KHZ_PER_BW;
	sc.cap *= (uint8_t)(lanes * BITS_PER_SYMBOL);
	sc.cap /= sc.bpp;
	sc.unit = POLICY_UNIT_KHZ;
}

/* the facts of a stream without a made timing (dp_clk_plan()), from the copied attributes */
static void made_facts(void)
{
	if (sc.m.h_total > DP_CLK_H_TOTAL_MAX) {
		sc.reason = POLICY_REASON_HT_COUNTER;
		sc.unit = POLICY_UNIT_PX;
		sc.q = sc.m.h_total;
		sc.cap = DP_CLK_H_TOTAL_MAX;
		return;
	}
	sc.room = sc.m.h_total - sc.m.h_active;
	if (sc.room <= DP_CLK_H_BLANK_LESS) {
		sc.reason = POLICY_REASON_NO_BLANK;
		sc.unit = POLICY_UNIT_PX;
		sc.q = sc.m.h_active;
		if (sc.m.h_total > DP_CLK_H_BLANK_LESS)
			sc.cap = sc.m.h_total - DP_CLK_H_BLANK_LESS - 1u;
		return;
	}
	sc.room = sc.m.v_total - sc.m.v_active;
	if (sc.room < DP_CLK_V_BLANK_MIN) {
		sc.reason = POLICY_REASON_NO_BLANK;
		sc.unit = POLICY_UNIT_LINES;
		sc.q = sc.m.v_active;
		if (sc.m.v_total > DP_CLK_V_BLANK_MIN)
			sc.cap = sc.m.v_total - DP_CLK_V_BLANK_MIN;
	}
}

uint8_t dp_msa_refusal(uint8_t why, const struct dp_msa XDATA *m, uint8_t link_bw, uint8_t lanes,
		       struct mode_decision XDATA *d)
{
	if (why == DP_MSA_OK)
		return E_ARG;
	sc.reason = POLICY_REASON_STREAM;
	sc.unit = POLICY_UNIT_NONE;
	sc.q = 0u;
	sc.cap = 0u;
	if (why == DP_MSA_BW) {
		XDATA_COPY(sc.m, *m);
		sc.reason = POLICY_REASON_LINK_BW;
		bw_facts(link_bw, lanes);
	} else if (why == DP_MSA_MADE) {
		XDATA_COPY(sc.m, *m);
		made_facts();
	}
	d->reason = sc.reason;
	d->unit = sc.unit;
	d->meas = sc.q;
	d->lim_lo = 0u;
	d->lim_hi = sc.cap;
	return E_POLICY;
}
