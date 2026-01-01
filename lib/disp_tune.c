// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display clock fine tune from the active-region counts, see seq/dpll_plan.tsv steps 14-15
 * and lib/disp_tune.h. All math is 32 bits: ratios near one are built 4 fraction bits at a time
 * (lib/long_div.h, its operands at the start of the work arena within one call; no value of this
 * module is kept there), and the correction is applied to the N.F value as a small signed part.
 */
#include "lib/disp_tune.h"
#include "chip/chip.h"
#include "lib/long_div.h"
#include "lib/work_arena.h"

/* fraction bits of a ratio near one (one step = 0.06 ppm) */
#define TUNE_FRAC_BITS 24u
#define TUNE_ONE       (1UL << TUNE_FRAC_BITS)
/* fraction bits of a line count (whole lines + the active width / H total) */
#define LINE_FRAC_BITS 16u
/* fraction bits divided out per round; TUNE_FRAC_BITS is a multiple of it */
#define DIGIT_BITS 4u
/*
 * the largest V total the tune takes. A divisor below 2^(32 - DIGIT_BITS) keeps
 * remainder x 2^DIGIT_BITS in 32 bits; a total of this many lines in 1/2^LINE_FRAC_BITS lines
 * stays below it (checked below)
 */
#define TUNE_TOTAL_MAX 4095u
STATIC_ASSERT(((uint32_t)TUNE_TOTAL_MAX + 1u) << LINE_FRAC_BITS <= 1UL << (32u - DIGIT_BITS),
	      "a line count fits the digit division");
/* counts above 3 bytes are refused (the width of the counters, design:display-path) */
#define TUNE_COUNT_BITS 24u
#define TUNE_COUNT_MAX  ((1UL << TUNE_COUNT_BITS) - 1u)
/*
 * the N.F value the tune takes is below 2^TUNE_NF_BITS (every register code is: 28 bits on
 * the RL6492, 2^15 at most on the RL6432): the product below then stays in 32 bits
 */
#define TUNE_NF_BITS  (17u + CHIP_DPLL_NF_CUT)
#define TUNE_CODE_MAX ((1UL << TUNE_NF_BITS) - CHIP_DPLL_NF_BASE - 1u)
/* parts per million */
#define PPM_DIV 1000000UL
/* DISP_TUNE_MAX_PPM in 1/TUNE_ONE, split so no product leaves 32 bits */
#define TUNE_E_MAX \
	(TUNE_ONE / PPM_DIV * DISP_TUNE_MAX_PPM + TUNE_ONE % PPM_DIV * DISP_TUNE_MAX_PPM / PPM_DIV)
/*
 * each part of the ratio (counts, active fractions) may be further from one than the
 * whole, up to 2^15 / TUNE_ONE (1953 ppm): the product of two parts then stays below 2^30
 */
#define TUNE_PART_BITS 15u
#define TUNE_PART_MAX  ((1L << TUNE_PART_BITS) - 1)
/*
 * the N.F value and the correction are cut by these shifts before their product, which
 * then stays in 32 bits (N.F < 2^TUNE_NF_BITS, |e| < 2^15); the cut costs about 2^NF_CUT / N.F
 * of the correction (1/7800 at N30) and the floor up to one step. Without a cut (CHIP_DPLL_NF_CUT
 * 0) a step is 32 ppm, some 120 clocks of a frame: the count is then rounded to the nearest one
 */
#define NF_CUT    CHIP_DPLL_NF_CUT
#define ERR_CUT   (TUNE_FRAC_BITS - NF_CUT)
#define STEP_HALF (1UL << (ERR_CUT - 1u))
/* largest trim step count (dpll_trim takes int16_t) */
#define TUNE_STEPS_MAX ((uint32_t)INT16_MAX)

/*
 * Arithmetic scratch (main context only). File scope on purpose, the recipe of lib/disp_plan.c:
 * SDCC keeps a local, a loop counter, a pointer or a truth value that lives across a 32-bit
 * library call or a long test in internal RAM spill slots, and internal RAM is full
 * (design:memory-map); a member of this XDATA struct costs no internal RAM byte. No local lives
 * across a 32-bit call and no truth value is kept across one, so this module has no internal RAM
 * area at all (checked in its .rel: DSEG, OSEG, BSEG 0). Every member is written before it is read
 * in one disp_tune_steps() (lib/work_arena.h WORK_OWN).
 */
WORK_OWN struct tune_work {
	const struct disp_tune_in XDATA *in; /* the caller's counts and geometry */
	uint8_t i;                           /* frac(): digit round */
	uint32_t quo;                        /* frac(): quotient so far */
	uint32_t q_dc;                       /* count_disp / count_in, 1/TUNE_ONE */
	uint32_t f_in;                       /* input active fraction, 1/TUNE_ONE */
	uint32_t f_dp;                       /* display active fraction, 1/TUNE_ONE */
	uint32_t q_fr;                       /* f_in / f_dp, 1/TUNE_ONE */
	int32_t e_dc;                        /* q_dc - one */
	int32_t e_fr;                        /* q_fr - one */
	int32_t err;                         /* the whole ratio - one */
	uint32_t mag;                        /* |err|, then the step count */
} XDATA tn;
STATIC_ASSERT(WORK_ABS_FITS(struct tune_work, WORK_ABS_TN),
	      "the work struct fits its place in kernel/work_arena_abs.s");

/*
 * On the RL6432 this file is in another code bank than the long division (spec/build/modules.tsv):
 * its images have the frame memory's plans in the mode policy, and bank 4 has no room for both
 */
#if CHIP_DISP_TUNE_FAR
#define tune_div() long_div_far()
#else
#define tune_div() long_div()
#endif

/* num x TUNE_ONE / den, rounded down; den < 2^(32 - DIGIT_BITS), num / den below 2^8 */
static uint32_t frac(uint32_t num, uint32_t den)
{
	LDIV.n = num;
	LDIV.d = den;
	tune_div();
	tn.quo = LDIV.q;
	for (tn.i = 0u; tn.i < TUNE_FRAC_BITS / DIGIT_BITS; tn.i++) {
		LDIV.n <<= DIGIT_BITS; /* the remainder, below den */
		tune_div();
		tn.quo <<= DIGIT_BITS;
		tn.quo |= LDIV.q;
	}
	return tn.quo;
}

/* what a field is longer than its V total, in the same units: half a line */
#if POLICY_BOB
#define TUNE_IN_HALF() (tn.in->in_half != 0u ? 1UL << (LINE_FRAC_BITS - 1u) : 0UL)
#else
#define TUNE_IN_HALF() 0UL
#endif

/* (lines - 1) whole lines + width / total, in 1/2^LINE_FRAC_BITS lines */
static uint32_t region_lines(uint16_t lines, uint16_t width, uint16_t total)
{
	LDIV.n = (uint32_t)width << LINE_FRAC_BITS;
	LDIV.d = total;
	tune_div();
	return ((uint32_t)(lines - 1u) << LINE_FRAC_BITS) + LDIV.q;
}

/* a total not 0, at most max, and an active size within it */
static bool size_ok(uint16_t active, uint16_t total, uint16_t max)
{
	if (!total || total > max)
		return false;
	if (active > total)
		return false;
	return true;
}

/*
 * a geometry the math takes: sizes not 0, every active size within its total (no fraction of one
 * or more reaches frac()), V totals up to TUNE_TOTAL_MAX, the short frame positive
 */
static bool geom_ok(void)
{
	if (!tn.in->in_v_active || !tn.in->win_h)
		return false;
	if (!size_ok(tn.in->in_v_active, tn.in->in_v_total, TUNE_TOTAL_MAX))
		return false;
	if (!size_ok(tn.in->win_h, tn.in->dv_total, TUNE_TOTAL_MAX))
		return false;
	if (!size_ok(tn.in->in_h_active, tn.in->in_h_total, UINT16_MAX))
		return false;
	if (!size_ok(tn.in->win_w, tn.in->dh_total, UINT16_MAX))
		return false;
	if (tn.in->dh_total <= DISP_TUNE_LAST_SHORT)
		return false;
	return true;
}

/* counts the math takes: not 0, within the counters, a ratio below 2 (8 whole bits of frac()) */
static bool count_ok(void)
{
	if (!tn.in->count_in || !tn.in->count_disp)
		return false;
	if (tn.in->count_in > TUNE_COUNT_MAX || tn.in->count_disp > TUNE_COUNT_MAX)
		return false;
	tn.mag = tn.in->count_in << 1;
	if (tn.in->count_disp >= tn.mag)
		return false;
	return true;
}

/* tn.mag = |x| */
static void set_mag(int32_t x)
{
	tn.mag = (uint32_t)x;
	if (x < 0)
		tn.mag = 0u - tn.mag;
}

/* tn.mag = |x|; true when it is at most lim */
static bool err_ok(int32_t x, uint32_t lim)
{
	set_mag(x);
	if (tn.mag > lim)
		return false;
	return true;
}

uint8_t disp_tune_steps(const struct disp_tune_in XDATA *in, int16_t XDATA *steps) BANKED
{
	tn.in = in;
	if (!geom_ok() || !count_ok() || tn.in->code > TUNE_CODE_MAX)
		return E_MEAS;
	tn.q_dc = frac(tn.in->count_disp, tn.in->count_in);
	/* input region over the input frame (lines over lines) */
	tn.f_in = region_lines(tn.in->in_v_active, tn.in->in_h_active, tn.in->in_h_total);
	tn.f_in = frac(tn.f_in, ((uint32_t)tn.in->in_v_total << LINE_FRAC_BITS) + TUNE_IN_HALF());
	/* display region over the target frame: dv_total lines less the short last line */
	LDIV.n = (uint32_t)DISP_TUNE_LAST_SHORT << LINE_FRAC_BITS;
	LDIV.d = tn.in->dh_total;
	tune_div();
	tn.f_dp = ((uint32_t)tn.in->dv_total << LINE_FRAC_BITS) - LDIV.q;
	tn.f_dp = frac(region_lines(tn.in->win_h, tn.in->win_w, tn.in->dh_total), tn.f_dp);
	/* refused: a fraction of one or more, a ratio of 2 or more (8 whole bits of frac()) */
	if (tn.f_in >= TUNE_ONE || tn.f_dp >= TUNE_ONE || !tn.f_dp)
		return E_MEAS;
	tn.mag = tn.f_dp << 1;
	if (tn.f_in >= tn.mag)
		return E_MEAS;
	tn.q_fr = frac(tn.f_in, tn.f_dp);
	tn.e_dc = (int32_t)tn.q_dc - (int32_t)TUNE_ONE;
	tn.e_fr = (int32_t)tn.q_fr - (int32_t)TUNE_ONE;
	if (!err_ok(tn.e_dc, TUNE_PART_MAX))
		return E_MEAS;
	if (!err_ok(tn.e_fr, TUNE_PART_MAX))
		return E_MEAS;
	/* (1 + a)(1 + b) - 1 = a + b + ab; |ab| < 2^30 */
	tn.err = tn.e_dc * tn.e_fr;
	/*
	 * ab / TUNE_ONE toward zero, as a signed division would round it, from the magnitude: the
	 * signed 32-bit library division brings internal RAM of its own (design:memory-map)
	 */
	set_mag(tn.err);
	tn.mag >>= TUNE_FRAC_BITS;
	tn.err = tn.err < 0 ? -(int32_t)tn.mag : (int32_t)tn.mag;
	tn.err += tn.e_dc;
	tn.err += tn.e_fr;
	/* leaves tn.mag = |err| */
	if (!err_ok(tn.err, TUNE_E_MAX))
		return E_MEAS;
	tn.mag *= (tn.in->code + CHIP_DPLL_NF_BASE) >> NF_CUT;
	if (!NF_CUT)
		tn.mag += STEP_HALF;
	tn.mag >>= ERR_CUT;
	if (tn.mag > TUNE_STEPS_MAX)
		return E_MEAS;
	*steps = tn.err < 0 ? -(int16_t)tn.mag : (int16_t)tn.mag;
	return E_OK;
}
