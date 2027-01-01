// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display plan arithmetic (lib/disp_plan.h; the kernel-doc is at the prototypes). No register; one
 * scratch struct (main context). Every product stays in 32 bits (quotient and remainder split, kHz
 * where Hz would overflow): a 64-bit helper needed more internal-RAM spill bytes than the linked
 * image has free (link map of the build, "OSEG 12 bytes", 2026-12-09).
 *
 * The math runs as steps on one 32-bit accumulator: plan_load(), plan_mul(), plan_div() (quotient
 * and remainder at once), plan_div_round(), plan_add(), plan_store(), plan_lines() and
 * plan_scale(). A step names its operand by a one-byte index (PV_* value slot, PK_* constant or
 * PI() field of the input copies), so a step costs a few bytes where an inline 32-bit statement
 * cost tens; the 32-bit multiply has one call site in the file, and every division is one call of
 * the long division (lib/long_div.h, quotient and remainder in one pass).
 * Every step keeps the operand order and the 32-bit wrap of the statement it replaced: the results
 * are the same bit for bit as the bench-proven version (equivalence sweep, the size shrink of M1b
 * beta-1).
 */
#include <stddef.h> /* offsetof */
#include "lib/disp_plan.h"
#include "chip/chip.h"
#include "lib/dpcd.h"
#include "lib/long_div.h"
#include "lib/mode_policy.h" /* struct mode_decision, POLICY_DT_UNIT */
#include "lib/work_arena.h"
#include "lib/xcopy.h"

/* the crystal in Hz, the divisor of the N.F code (VCO / crystal) */
#define NF_XTAL_HZ (CHIP_XTAL_KHZ * HZ_PER_KHZ)
/*
 * the N.F fraction is divided out 4 bits at a time; it must divide CHIP_DPLL_FRAC_BITS.
 * bound: remainder < crystal < 2^24, so remainder x 2^4 < 2^28 stays in 32 bits.
 */
#define NF_DIGIT_BITS 4u
/* the plan fields before the DPLL pair (disp_dpll_nf writes that pair itself) */
#define PLAN_GEOM_BYTES offsetof(struct disp_plan, dpll_p)
/* largest size whose factor product size x one fits 32 bits (both passes) */
#define SCALE_SIZE_MAX (UINT32_MAX / CHIP_SD_FACTOR_ONE)
STATIC_ASSERT(CHIP_SU_FACTOR_ONE <= CHIP_SD_FACTOR_ONE, "SCALE_SIZE_MAX covers the scale-up");
/* PI() operand of entry @a of a per-axis uint16_t array @field of the input copies */
#define PI_AXIS(field, a) ((uint8_t)(PI(field) + (a) * sizeof(uint16_t)))

/*
 * Value slots of the steps (dm.val), named by role; all 32 bits wide. The first five are the
 * operands of the long division (lib/long_div.h, struct long_div n, d, q, h, k): the remainder,
 * the divisor and the accumulator are its n, d and q, so a division moves only the dividend.
 */
enum plan_val {
	PV_REM, /* remainder of the last division (long division n: dividend, then remainder) */
	PV_DIV, /* divisor of the last division (long division d) */
	PV_ACC, /* accumulator (long division q: the quotient) */
	PV_DIV_HALF,    /* the long division's own (h) */
	PV_DIV_SHIFTS,  /* the long division's own (k) */
	PV_QUOT,        /* plan_scale(): accumulator / divisor before the scaling */
	PV_WHOLE,       /* plan_scale(): quotient x factor */
	PV_PIXEL_KHZ,   /* input pixel clock, kHz */
	PV_FRAME_IN,    /* one input frame in display clocks */
	PV_CAP_V,       /* capture V start, lines */
	PV_SHIFT_LINES, /* disp_sync_delay(): lines the capture start moves down */
	PV_IN_START,    /* input V sync to capture start, input clocks */
	PV_DISP_START,  /* display V sync to panel start, input clocks */
	/*
	 * disp_sync_delay(): display lines of the V shift (display V shift,
	 * seq/disp_sync_delay.tsv step 5)
	 */
	PV_DV_SHIFT,
	PV_NF_CODE,   /* N.F, built 4 fraction bits at a time */
	PV_NF_DIGIT,  /* next 4 fraction bits */
	PV_DCLK_KHZ,  /* display clock, kHz */
	PV_LINK_RATE, /* link rate code (x DP_LS_UNIT_KHZ) */
	PV_LANES,     /* link lanes */
	PV_TU_SIZE,   /* transfer unit size, symbols */
	PV_BPC,       /* bits per colour */
	PV_LINK_KHZ,  /* link symbol clock (one lane / DP_MVID_REDUCE, or all lanes), kHz */
	PV_COUNT
};

#define PV_MASK 0x1Fu /* the bits of a slot number */
STATIC_ASSERT((PV_COUNT & ~PV_MASK) == 0u, "the mask keeps every slot");

/* Constant operands of the steps (plan_k[]), index PK_BASE and up. */
enum plan_const {
	PK_BASE = PV_COUNT,
	PK_HZ_PER_KHZ = PK_BASE,
	PK_XTAL_HZ,
	PK_NF_RADIX,
	PK_DT_UNIT,
	PK_DT_PER_LINE,
	PK_DT_DRIFT,
	PK_SYNC_MIN_LINES,
	PK_LS_PER_REDUCE,
	PK_NVID_PER_REDUCE,
	PK_LS_UNIT_KHZ,
	PK_COLOURS,
	PK_ONE,
	PK_SD_ONE,
	PK_SU_ONE,
	PK_SU_PHASE,
	PK_END
};

static const uint32_t CODE plan_k[] = {
	[PK_HZ_PER_KHZ - PK_BASE] = HZ_PER_KHZ,
	[PK_XTAL_HZ - PK_BASE] = NF_XTAL_HZ,
	/* x 2^NF_DIGIT_BITS shifts one fraction digit in */
	[PK_NF_RADIX - PK_BASE] = 1UL << NF_DIGIT_BITS,
	[PK_DT_UNIT - PK_BASE] = POLICY_DT_UNIT,
	[PK_DT_PER_LINE - PK_BASE] = CHIP_SYNC_DT_PER_LINE,
	[PK_DT_DRIFT - PK_BASE] = CHIP_SYNC_DT_DRIFT,
	[PK_SYNC_MIN_LINES - PK_BASE] = CHIP_SYNC_MIN_LINES,
	[PK_LS_PER_REDUCE - PK_BASE] = DP_LS_UNIT_KHZ / DP_MVID_REDUCE,
	[PK_NVID_PER_REDUCE - PK_BASE] = DP_NVID / DP_MVID_REDUCE,
	[PK_LS_UNIT_KHZ - PK_BASE] = DP_LS_UNIT_KHZ,
	[PK_COLOURS - PK_BASE] = DP_COLOURS,
	/* one: the N.F round up, the lines of the V shift (disp_sync_delay()) */
	[PK_ONE - PK_BASE] = 1u,
	[PK_SD_ONE - PK_BASE] = CHIP_SD_FACTOR_ONE,
	[PK_SU_ONE - PK_BASE] = CHIP_SU_FACTOR_ONE,
	[PK_SU_PHASE - PK_BASE] = CHIP_SU_PHASE_UNIT,
};

STATIC_ASSERT(sizeof(plan_k) == (PK_END - PK_BASE) * sizeof(plan_k[0]), "plan_k[] has every PK_*");

/*
 * Copies of the caller's inputs (main context): a field of a static is one absolute address, a
 * field behind a pointer parameter reloads the pointer every time.
 */
struct plan_in {
	struct video_timing t;
	struct video_window w;
	struct disp_panel_geom g;
	struct disp_plan plan;
	struct dp_link link;
	struct scale_sizes sz;
	uint16_t mid[SCALE_AXES]; /* line-buffer size */
};

/*
 * Input operands: PI(field) names a 16-bit field of the copies (dm.in) by its byte offset from
 * PI_BASE; plan_operand() widens it to 32 bits like a value slot.
 */
#define PI_BASE   PK_END
#define PI(field) ((uint8_t)(PI_BASE + offsetof(struct plan_in, field)))
STATIC_ASSERT(PI_BASE + sizeof(struct plan_in) - 1u <= UINT8_MAX, "PI() fits one byte");

/*
 * Working values (main context only, never an interrupt). File scope on purpose: SDCC keeps a
 * local in registers and spills it to internal RAM (DSEG, never freed) when it lives across a
 * 32-bit library call; a static is reloaded after every call, so each step works on these
 * members and costs no spill byte (link map of the build, "OSEG 12 bytes", 2026-12-09).
 */
struct dp_work {
	union {
		struct long_div dv;     /* the running division (lib/long_div.h) */
		uint32_t val[PV_COUNT]; /* value slots, enum plan_val (the first ones alias dv) */
	} op;
	uint8_t factor;           /* plan_scale(): operand index of the factor */
	uint8_t divisor;          /* plan_scale(): operand index of the divisor */
	uint8_t post;             /* disp_dpll_nf(): post divider exponent */
	uint8_t bits;             /* disp_dpll_nf(): fraction bits done */
	struct plan_in in;        /* copies of the inputs, operands PI() */
	struct scale_pass down;   /* disp_scale_plan(): the scale-down pass */
	struct scale_pass up;     /* disp_scale_plan(): the scale-up pass */
	struct mode_decision dec; /* disp_plan_scaled(): copy of the decision */
};

/*
 * In the shared work arena (lib/work_arena.h): each public verb writes the members it reads before
 * it reads them and keeps nothing for a later call (host proof: make host-test-arena).
 */
WORK_ARENA_FITS(struct dp_work);
LONG_DIV_FIRST(struct dp_work, op.dv);
STATIC_ASSERT(offsetof(struct long_div, n) == PV_REM * sizeof(uint32_t) &&
		      offsetof(struct long_div, d) == PV_DIV * sizeof(uint32_t) &&
		      offsetof(struct long_div, q) == PV_ACC * sizeof(uint32_t) &&
		      sizeof(struct long_div) <=
			      PV_DIV_SHIFTS * sizeof(uint32_t) + sizeof(uint32_t),
	      "the long division operands are the first value slots");
#define dm (*WORK_ARENA(struct dp_work))

/* plan_operand() - the value of operand @idx: a PV_* slot, a PK_* constant or a PI() field */
static uint32_t plan_operand(uint8_t idx)
{
	if (idx >= PI_BASE)
		return *(const uint16_t XDATA *)((const uint8_t XDATA *)&dm.in + (idx - PI_BASE));
	if (idx >= PK_BASE)
		return plan_k[idx - PK_BASE];
	return dm.op.val[idx];
}

/* plan_load_long() - accumulator = the 32-bit field @src of the input copies */
static void plan_load_long(const uint32_t XDATA *src)
{
	dm.op.val[PV_ACC] = *src;
}

/* plan_load() - accumulator = operand @idx */
static void plan_load(uint8_t idx)
{
	dm.op.val[PV_ACC] = plan_operand(idx);
}

/*
 * plan_store() - slot @idx = accumulator. The mask bounds the write for the gate neverwrite, which
 * does not know @idx: in some images the arena is just below the DDC RAM.
 */
static void plan_store(uint8_t idx)
{
	dm.op.val[idx & PV_MASK] = dm.op.val[PV_ACC];
}

/* plan_mul() - accumulator *= operand @idx (32-bit wrap as a uint32_t product) */
static void plan_mul(uint8_t idx)
{
	dm.op.val[PV_ACC] *= plan_operand(idx);
}

/* plan_add() - accumulator += operand @idx */
static void plan_add(uint8_t idx)
{
	dm.op.val[PV_ACC] += plan_operand(idx);
}

/*
 * plan_divide() - PV_REM = accumulator % PV_DIV, then accumulator /= PV_DIV: the long division
 * on the first slots (lib/long_div.h: n = PV_REM, d = PV_DIV, q = PV_ACC)
 */
static void plan_divide(void)
{
	dm.op.val[PV_REM] = dm.op.val[PV_ACC];
	long_div_far();
}

/* plan_div() - PV_REM = accumulator % operand @idx, then accumulator /= operand @idx */
static void plan_div(uint8_t idx)
{
	dm.op.val[PV_DIV] = plan_operand(idx);
	plan_divide();
}

/* plan_div_round() - accumulator = (accumulator + operand / 2) / operand, round half up */
static void plan_div_round(uint8_t idx)
{
	dm.op.val[PV_DIV] = plan_operand(idx);
	dm.op.val[PV_REM] = dm.op.val[PV_DIV] >> 1; /* the division below overwrites it */
	plan_add(PV_REM);
	plan_divide();
}

/* plan_lines() - accumulator = input H total x operand @idx (input clocks of so many lines) */
static void plan_lines(uint8_t idx)
{
	plan_load(PI(t.h_total));
	plan_mul(idx);
}

/*
 * plan_scale() - accumulator = accumulator x @factor / @divisor (operand indexes), kept in 32 bits
 * as q x factor + r x factor / divisor (q, r = accumulator / divisor, % divisor); PV_QUOT = q.
 */
static void plan_scale(uint8_t factor, uint8_t divisor)
{
	dm.factor = factor;
	dm.divisor = divisor;
	plan_div(dm.divisor);
	plan_store(PV_QUOT);
	plan_mul(dm.factor);
	plan_store(PV_WHOLE);
	plan_load(PV_REM);
	plan_mul(dm.factor);
	plan_div(dm.divisor);
	plan_add(PV_WHOLE);
}

/*
 * dpll_nf() - the body of disp_dpll_nf(), called directly by the bank 1 planners below.
 * (key MCU.FFFF.PBANK_SWITCH): a MOVX read of FFFF gives 0 while bank 1 is mapped,
 * so a banked call made FROM bank 1 saved bank 0 and its return mapped bank 0 under bank 1 code
 * (disp_plan_1to1 -> disp_dpll_nf, J3: both lives died at 2010 ms). The trampoline now keeps
 * the bank in a shadow (kernel/bankcall.s, gate_xbank X7), so a nested call is correct; the
 * direct call stays as one trampoline round trip less.
 */
#if CHIP_DPLL_STEPS
/* no N.F code on this chip: its PLL makes its own plan from the clock (ip/dpll/dpll_mn.c) */
static uint8_t dpll_nf(uint32_t dclk_hz, uint8_t XDATA *post, uint32_t XDATA *code)
{
	if (!dclk_hz || dclk_hz > CHIP_DPLL_HZ_MAX)
		return E_PLAN_DPLL;
	*post = 0u;
	*code = 0u;
	return E_OK;
}
#else
static uint8_t dpll_nf(uint32_t dclk_hz, uint8_t XDATA *post, uint32_t XDATA *code)
{
	if (!dclk_hz || dclk_hz > (CHIP_DPLL_VCO_MAX_HZ >> 1))
		return E_PLAN_DPLL;
	/*
	 * The largest post (<= P_MAX) with DCLK <= VCO max >> (post + 1), i.e. DCLK x 2^(post + 1)
	 * <= VCO max (the same for whole numbers); the accumulator doubles while the next
	 * step stays at or under VCO max, so it ends as DCLK << (post + 1). Doubling = adding the
	 * accumulator to itself; no wrap, the accumulator stays at or under VCO max.
	 */
	dm.op.val[PV_ACC] = dclk_hz << 1;
	for (dm.post = 0u; dm.post < CHIP_DPLL_P_MAX; dm.post++) {
		if (dm.op.val[PV_ACC] > (CHIP_DPLL_VCO_MAX_HZ >> 1))
			break;
		plan_add(PV_ACC);
	}
	plan_div(PK_XTAL_HZ);
	plan_store(PV_NF_CODE);
	for (dm.bits = 0u; dm.bits < CHIP_DPLL_FRAC_BITS; dm.bits += NF_DIGIT_BITS) {
		/* next digit = remainder x 2^NF_DIGIT_BITS / crystal */
		plan_load(PV_REM);
		plan_mul(PK_NF_RADIX);
		plan_div(PK_XTAL_HZ);
		plan_store(PV_NF_DIGIT);
		/* code = code x 2^NF_DIGIT_BITS + digit (the digit is below the radix) */
		plan_load(PV_NF_CODE);
		plan_mul(PK_NF_RADIX);
		plan_add(PV_NF_DIGIT);
		plan_store(PV_NF_CODE);
	}
	/* round half up (the accumulator holds the code: the last step stored it) */
	if (dm.op.val[PV_REM] >= NF_XTAL_HZ - dm.op.val[PV_REM])
		plan_add(PK_ONE);
	*post = dm.post;
	*code = dm.op.val[PV_ACC] - CHIP_DPLL_NF_BASE;
	return E_OK;
}
#endif

uint8_t disp_dpll_nf(uint32_t dclk_hz, uint8_t XDATA *post, uint32_t XDATA *code) BANKED
{
	return dpll_nf(dclk_hz, post, code);
}

/*
 * plan_frame() - DV totals of the plan from the frame-sync DV total @dv (free run and watchdog,
 * seq/disp_bypass.tsv), display V shift 0
 */
static void plan_frame(uint16_t dv)
{
	dm.in.plan.dv_total = dv;
	dm.in.plan.fr_dv_setup = dv + CHIP_DISP_FR_DV_SETUP_LINES;
	dm.in.plan.wd_dv_total = dm.in.plan.fr_dv_setup + CHIP_DISP_WDOG_DV_MARGIN;
	dm.in.plan.fr_dv_active = dm.in.plan.wd_dv_total + CHIP_DISP_FR_DV_ACTIVE_LINES;
	/* no V shift before disp_sync_delay(): the arena keeps nothing */
	dm.in.plan.dv_shift = 0u;
}

/*
 * plan_cap_h() - capture H start and H sync delay of the input pixel @h_start: the delay takes
 * up to CHIP_CAP_H_DELAY_MAX, the start keeps at least CHIP_CAP_H_START_MIN
 */
static void plan_cap_h(uint16_t h_start)
{
	uint16_t cap_h_start = CHIP_CAP_H_START_MIN;

	if (h_start > CHIP_CAP_H_START_MIN + CHIP_CAP_H_DELAY_MAX)
		cap_h_start = h_start - CHIP_CAP_H_DELAY_MAX;
	dm.in.plan.cap_h_start = cap_h_start;
	dm.in.plan.cap_h_delay = h_start - cap_h_start;
}

/*
 * plan_geometry() - checks and the copied fields of disp_plan_1to1() on dm.in.t, .w, .g and
 * dm.in.plan.dh_total; fills dm.in.plan up to the display clock and loads the pixel clock
 * (kHz, into the accumulator). Return: E_OK, E_MEAS, E_ARG or E_PLAN_SIZE as
 * disp_plan_1to1().
 */
static uint8_t plan_geometry(void)
{
	if (!dm.in.t.pixel_khz || !dm.in.t.h_total)
		return E_MEAS;
	if (dm.in.t.h_active != dm.in.g.width || dm.in.t.v_active != dm.in.g.height)
		return E_PLAN_SIZE;
	if (dm.in.plan.dh_total < dm.in.g.width || !dm.in.plan.dh_total)
		return E_ARG;
	plan_frame(dm.in.t.v_total);
	plan_cap_h(dm.in.w.h_start);
	dm.in.plan.width = dm.in.g.width;
	dm.in.plan.height = dm.in.g.height;
	dm.in.plan.cap_v_start = dm.in.w.v_start;
	dm.in.plan.disp_h_start = dm.in.g.h_start;
	dm.in.plan.disp_v_start = dm.in.g.v_start;
	dm.in.plan.win_w = dm.in.g.width;
	dm.in.plan.win_h = dm.in.g.height;
	/* 1:1 = both passes bypassed: the bypass latency (disp_plan.sync_dt_bypass) */
	dm.in.plan.dt = CHIP_SYNC_DT_BYPASS;
	plan_load_long(&dm.in.t.pixel_khz);
	return E_OK;
}

uint8_t disp_plan_1to1(const struct video_timing XDATA *t, const struct video_window XDATA *w,
		       const struct disp_panel_geom XDATA *g, uint16_t dh_total,
		       struct disp_plan XDATA *plan) BANKED
{
	uint8_t err;

	XDATA_COPY(dm.in.t, *t);
	XDATA_COPY(dm.in.w, *w);
	XDATA_COPY(dm.in.g, *g);
	dm.in.plan.dh_total = dh_total;
	err = plan_geometry();
	if (err != E_OK)
		return err;
	/* DH x PCLK in kHz fits 32 bits; x HZ_PER_KHZ / IH total gives the display clock in Hz */
	plan_mul(PI(plan.dh_total));
	plan_scale(PK_HZ_PER_KHZ, PI(t.h_total));
	dm.in.plan.dclk_hz = dm.op.val[PV_ACC];
	/* the caller's plan changes only after every check passed, as before */
	xdata_copy((uint8_t XDATA *)plan, (const uint8_t XDATA *)&dm.in.plan, PLAN_GEOM_BYTES);
	return dpll_nf(dm.in.plan.dclk_hz, &plan->dpll_p, &plan->dpll_code);
}

/*
 * plan_scaled_ok() - the crop lies inside the input, the window inside the panel, DH >= window.
 * Sums in 32 bits: int has 16 bits on the target, so start + size could wrap there.
 */
static bool plan_scaled_ok(void)
{
	return dm.dec.dh >= dm.dec.win_w &&
	       (uint32_t)dm.dec.win_x + dm.dec.win_w <= dm.in.g.width &&
	       (uint32_t)dm.dec.win_y + dm.dec.win_h <= dm.in.g.height &&
	       (uint32_t)dm.dec.cap_x + dm.dec.cap_w <= dm.in.t.h_active &&
	       (uint32_t)dm.dec.cap_y + dm.dec.cap_h <= dm.in.t.v_active;
}

#if POLICY_BOB
/* half an input line in the terms of the drift */
#define PLAN_DT_HALF()                                            \
	do {                                                      \
		if (dm.dec.in_half != 0u)                         \
			dm.in.plan.dt -= CHIP_SYNC_DT_DRIFT / 2u; \
	} while (0)
#else
#define PLAN_DT_HALF() ((void)0)
#endif

/* out of the frame memory with longer lines than the input's: no line buffer, no drift */
#if SILMA_FRAMEMEM
#define PLAN_LONG_LINES() \
	(dm.dec.own_rate == POLICY_OWN_LINES || dm.dec.own_rate == POLICY_OWN_BARS)
#else
#define PLAN_LONG_LINES() 0
#endif

/*
 * plan_dt_up() - Dt of a height scale-up, inside the room the line buffer leaves
 * (spec/video/disp_plan.tsv sync_dt_up, sync_dt_drift). The display V total is a
 * whole number of lines, so over a frame the display runs DV x input lines / shown lines - input V
 * total lines ahead of the input, at most half a line either way; both ends of the room move with
 * that, and Dt with them. In 16 bits: the two large terms wrap, their difference is small.
 */
static void plan_dt_up(void)
{
	plan_load(PI(plan.dv_total));
	plan_mul(PI(plan.height));
	plan_scale(PK_DT_DRIFT, PI(plan.win_h));
	dm.in.plan.dt = (uint16_t)dm.op.val[PV_ACC] + CHIP_SYNC_DT_UP -
			dm.in.t.v_total * CHIP_SYNC_DT_DRIFT;
	PLAN_DT_HALF(); /* a field: half a line more than its V total */
}

uint8_t disp_plan_scaled(const struct video_timing XDATA *t, const struct video_window XDATA *w,
			 const struct disp_panel_geom XDATA *g,
			 const struct mode_decision XDATA *dec, struct disp_plan XDATA *plan) BANKED
{
	XDATA_COPY(dm.in.t, *t);
	XDATA_COPY(dm.in.w, *w);
	XDATA_COPY(dm.in.g, *g);
	XDATA_COPY(dm.dec, *dec);
	if (!dm.in.t.pixel_khz || !dm.in.t.h_total)
		return E_MEAS;
	if (!plan_scaled_ok())
		return E_ARG;
	dm.in.plan.dh_total = dm.dec.dh;
	plan_frame(dm.dec.dv);
	plan_cap_h(dm.in.w.h_start + dm.dec.cap_x);
	dm.in.plan.width = dm.dec.cap_w;
	dm.in.plan.height = dm.dec.cap_h;
	dm.in.plan.cap_v_start = dm.in.w.v_start + dm.dec.cap_y;
	dm.in.plan.disp_h_start = dm.in.g.h_start + dm.dec.win_x;
	dm.in.plan.disp_v_start = dm.in.g.v_start + dm.dec.win_y;
	dm.in.plan.win_w = dm.dec.win_w;
	dm.in.plan.win_h = dm.dec.win_h;
	/* Dt normal branch (design:mode-policy), 1/POLICY_DT_UNIT -> 1/DT_PER_LINE lines */
	dm.op.val[PV_ACC] = dm.dec.dt_x256;
	plan_mul(PK_DT_PER_LINE);
	plan_div(PK_DT_UNIT);
	dm.in.plan.dt = (uint16_t)dm.op.val[PV_ACC];
	if (dm.in.plan.win_h > dm.in.plan.height && !PLAN_LONG_LINES())
		plan_dt_up();
	plan_load_long(&dm.dec.dclk_khz);
	plan_mul(PK_HZ_PER_KHZ);
	dm.in.plan.dclk_hz = dm.op.val[PV_ACC];
	xdata_copy((uint8_t XDATA *)plan, (const uint8_t XDATA *)&dm.in.plan, PLAN_GEOM_BYTES);
	return dpll_nf(dm.in.plan.dclk_hz, &plan->dpll_p, &plan->dpll_code);
}

/*
 * scale_down_axis() - scale-down of axis @a from the input to the line buffer
 * (seq/disp_scale.tsv steps 3-11): factor = round(one x input / line
 * buffer), initial phase (factor >> shift) - (one >> shift), at most the field maximum.
 */
static void scale_down_axis(uint8_t a)
{
	plan_load(PI_AXIS(sz.in, a));
	plan_mul(PK_SD_ONE);
	plan_div_round(PI_AXIS(mid, a));
	dm.down.factor[a] = dm.op.val[PV_ACC];
	dm.op.val[PV_ACC] = (dm.op.val[PV_ACC] >> CHIP_SD_INIT_SHIFT) -
			    (CHIP_SD_FACTOR_ONE >> CHIP_SD_INIT_SHIFT);
	dm.down.init[a] = dm.op.val[PV_ACC] > CHIP_SD_INIT_MAX ? CHIP_SD_INIT_MAX :
								 (uint8_t)dm.op.val[PV_ACC];
}

/*
 * scale_up_axis() - scale-up of axis @a from the line buffer to the window
 * (seq/disp_scale.tsv steps 18-25):
 * factor = round(one x line buffer / window), initial phase ((line buffer + window) x unit /
 * window) mod 256; both as the reference writes them.
 */
static void scale_up_axis(uint8_t a)
{
	plan_load(PI_AXIS(mid, a));
	plan_mul(PK_SU_ONE);
	plan_div_round(PI_AXIS(sz.out, a));
	dm.up.factor[a] = dm.op.val[PV_ACC];
	plan_load(PI_AXIS(mid, a));
	plan_add(PI_AXIS(sz.out, a));
	plan_mul(PK_SU_PHASE);
	plan_div(PI_AXIS(sz.out, a));
	dm.up.init[a] = (uint8_t)dm.op.val[PV_ACC];
}

/*
 * (design:interlace): half an input line (bob: the second field's delay,
 * seq/disp_sync_delay.tsv 19)
 */
#define SYNC_HALF_DIV 2u

uint8_t disp_sync_bob(uint16_t lines, uint16_t rest, uint16_t ih_total,
		      struct sync_bob XDATA *b) BANKED
{
	uint16_t half = ih_total / SYNC_HALF_DIV;

	if (rest < half) { /* the second delay borrows a line */
		if (lines == 0u)
			return E_ARG;
		lines--;
		rest += ih_total;
	}
	b->lines = lines;
	b->rest[SYNC_FIELD_1] = rest;
	b->rest[SYNC_FIELD_2] = rest - half;
	return E_OK;
}

bool disp_scale_bob(struct scale_pass XDATA *up) BANKED
{
	uint16_t init;

	if (!up->on[SCALE_V])
		return false;
	init = (uint16_t)up->init[SCALE_V] + CHIP_SU_FIELD_PHASE;
	up->init[SCALE_V] = init > UINT8_MAX ? UINT8_MAX : (uint8_t)init;
	return true;
}

uint8_t disp_scale_plan(const struct scale_sizes XDATA *sz, struct scale_pass XDATA *down,
			struct scale_pass XDATA *up) BANKED
{
	uint8_t a;

	XDATA_COPY(dm.in.sz, *sz);
	for (a = SCALE_H; a < SCALE_AXES; a++) {
		if (!dm.in.sz.in[a] || !dm.in.sz.out[a] || dm.in.sz.in[a] > SCALE_SIZE_MAX ||
		    dm.in.sz.out[a] > SCALE_SIZE_MAX)
			return E_ARG;
		/* the line buffer holds the smaller of input and window (design:scaler) */
		dm.in.mid[a] = dm.in.sz.in[a] < dm.in.sz.out[a] ? dm.in.sz.in[a] : dm.in.sz.out[a];
#if SILMA_FRAMEMEM
		if (a == SCALE_H && up->size[SCALE_H] != 0u && up->size[SCALE_H] < dm.in.mid[a])
			dm.in.mid[a] = up->size[SCALE_H];
#endif
		dm.down.size[a] = dm.in.mid[a];
		dm.up.size[a] = dm.in.mid[a];
		dm.down.on[a] = dm.in.mid[a] < dm.in.sz.in[a];
		dm.up.on[a] = dm.in.mid[a] < dm.in.sz.out[a];
		if (dm.down.on[a])
			scale_down_axis(a);
		if (dm.up.on[a])
			scale_up_axis(a);
	}
	XDATA_COPY(*down, dm.down);
	XDATA_COPY(*up, dm.up);
	return E_OK;
}

bool disp_fsync_ok(const struct disp_plan XDATA *plan, const struct video_timing XDATA *t) BANKED
{
	XDATA_COPY(dm.in.t, *t);
	XDATA_COPY(dm.in.plan, *plan);
	if (!dm.in.t.pixel_khz)
		return false;
	plan_load_long(&dm.in.t.pixel_khz);
	plan_store(PV_PIXEL_KHZ);
	plan_load_long(&dm.in.plan.dclk_hz);
	/* kHz keeps IH x DCLK in 32 bits; the truncation is far below one line */
	plan_div(PK_HZ_PER_KHZ);
	plan_mul(PI(t.h_total));
	/* one input frame = (DCLK x IH / PCLK) x IV; PV_QUOT = one input line */
	plan_scale(PI(t.v_total), PV_PIXEL_KHZ);
	plan_store(PV_FRAME_IN);
	/* one display frame = DH x DV */
	plan_load(PI(plan.dh_total));
	plan_mul(PI(plan.dv_total));
	if (dm.op.val[PV_ACC] > dm.op.val[PV_FRAME_IN])
		return dm.op.val[PV_ACC] - dm.op.val[PV_FRAME_IN] <= dm.op.val[PV_QUOT];
	return dm.op.val[PV_FRAME_IN] - dm.op.val[PV_ACC] <= dm.op.val[PV_QUOT];
}

uint32_t disp_sync_delay(struct disp_plan XDATA *plan, const struct video_timing XDATA *t,
			 const struct disp_panel_geom XDATA *g) BANKED
{
	XDATA_COPY(dm.in.t, *t);
	XDATA_COPY(dm.in.g, *g);
	XDATA_COPY(dm.in.plan, *plan);
	dm.op.val[PV_CAP_V] = dm.in.plan.cap_v_start;
	/*
	 * input V sync to capture start: IH x cap V + cap H + IH x Dt / dt per line; the Dt
	 * term is the line-buffer latency that places the picture (1:1: the bypass value,
	 * disp_plan.sync_dt_bypass; 34 clocks too long =
	 * shift; scaled: the policy Dt)
	 */
	plan_lines(PI(plan.dt));
	plan_div(PK_DT_PER_LINE);
	plan_add(PI(plan.cap_h_start));
	plan_store(PV_IN_START);
	plan_lines(PV_CAP_V);
	plan_add(PV_IN_START);
	plan_store(PV_IN_START);
	/*
	 * display V sync to window start in input clocks: ((DH x window V + window H) x IVh / DVh)
	 * x IH / DH (seq/disp_sync_delay.tsv step 4); one display line lasts IVh / DVh
	 * input lines in frame sync. At 1:1 this is IH x window V + IH x window H / DH, the same
	 * integer as before. FINDING (reference build on emu2 at R43 800x600, bench run
	 * m1b-gamma bench1/DIAG-SF2.md) + (R43 / R44 DS_HOLD E_FIFO,
	 * disp_tunes 13 -> 126, key P00.02 fault flags): IH per display line put the display start
	 * 3.7 input lines too early at R43 (window V 6 = 2681 clocks, not 6889), so the display
	 * read the line buffer before the capture wrote it
	 */
	plan_load(PI(plan.dh_total));
	plan_mul(PI(plan.disp_v_start));
	plan_add(PI(plan.disp_h_start));
	plan_scale(PI(plan.height), PI(plan.win_h));
	plan_scale(PI(t.h_total), PI(plan.dh_total));
	plan_store(PV_DISP_START);
	/* the display start plus the minimum lead, against the capture start */
	plan_lines(PK_SYNC_MIN_LINES);
	plan_add(PV_DISP_START);
	if (dm.op.val[PV_ACC] > dm.op.val[PV_IN_START]) {
		/*
		 * the capture start moves down by k lines, one at least: that is the picture's
		 * first line (the plan's start is the line before it). More would cut lines off
		 * at the top, so further ones only until there is a lead at all: k = the whole
		 * lines short less one, a lead of up to one line. The display V sync
		 * may come right behind the input's (80 clocks)
		 */
		dm.op.val[PV_ACC] -= dm.op.val[PV_IN_START];
		plan_div(PI(t.h_total));
		dm.op.val[PV_SHIFT_LINES] = 1u;
		if (dm.op.val[PV_ACC] > CHIP_SYNC_MIN_LINES)
			dm.op.val[PV_SHIFT_LINES] = dm.op.val[PV_ACC] - 1u;
		plan_load(PV_SHIFT_LINES);
		plan_add(PV_CAP_V);
		plan_store(PV_CAP_V);
		plan_load(PV_SHIFT_LINES);
		plan_mul(PI(t.h_total));
		plan_add(PV_IN_START);
		plan_store(PV_IN_START);
	}
	plan->cap_v_start = (uint16_t)dm.op.val[PV_CAP_V];
	dm.op.val[PV_IN_START] -= dm.op.val[PV_DISP_START]; /* the delay from here on */
	/*
	 * Display V shift (seq/disp_sync_delay.tsv step 5): n = (delay + V sync x IH x
	 * IVh / DVh) / IH + 1 = input lines to the end of the display V sync; at or after the
	 * capture start the display layout moves down m = (n - capture V start + 1) x DVh / IVh + 1
	 * display lines and the delay loses their input clocks (the picture start stays where it
	 * was). Never at 1:1 (n < capture V start there). reference build shifts its display
	 * V layout by 11 lines at R43 (key P00.2B[0F] / [11] / [13] / [15] 0x06 -> 0x11), not at
	 * N30.
	 */
	dm.op.val[PV_DV_SHIFT] = 0u;
	plan_lines(PI(g.v_sync));
	plan_scale(PI(plan.height), PI(plan.win_h));
	plan_add(PV_IN_START);
	plan_div(PI(t.h_total));
	plan_add(PK_ONE);
	if (dm.op.val[PV_ACC] >= dm.op.val[PV_CAP_V]) {
		dm.op.val[PV_ACC] -= dm.op.val[PV_CAP_V];
		plan_add(PK_ONE);
		plan_scale(PI(plan.win_h), PI(plan.height));
		plan_add(PK_ONE);
		plan_store(PV_DV_SHIFT);
		/*
		 * m leaves up to a whole input line between the end of the sync and the capture
		 * start. A low picture behind a V blank of 3 to 5 lines has no room for that: only
		 * as many lines as the delay holds, and the sync still ends before the capture
		 * start (every plan of the policy with a panel V sync of 2 lines;
		 *)
		 */
		for (;;) {
			plan_mul(PI(t.h_total));
			plan_scale(PI(plan.height), PI(plan.win_h));
			if (dm.op.val[PV_ACC] <= dm.op.val[PV_IN_START])
				break;
			dm.op.val[PV_DV_SHIFT]--;
			plan_load(PV_DV_SHIFT);
		}
		dm.op.val[PV_IN_START] -= dm.op.val[PV_ACC];
	}
	plan->dv_shift = (uint16_t)dm.op.val[PV_DV_SHIFT];
	return dm.op.val[PV_IN_START];
}

void disp_stream(const struct disp_plan XDATA *plan, const struct dp_link XDATA *link,
		 struct dp_stream XDATA *s) BANKED
{
	XDATA_COPY(dm.in.plan, *plan);
	XDATA_COPY(dm.in.link, *link);
	s->h_total = dm.in.plan.dh_total;
	s->v_total = dm.in.plan.dv_total;
	plan_load_long(&dm.in.plan.dclk_hz);
	dm.op.val[PV_LINK_RATE] = dm.in.link.link_rate;
	dm.op.val[PV_LANES] = dm.in.link.lanes;
	dm.op.val[PV_TU_SIZE] = dm.in.link.tu_size_symbols;
	dm.op.val[PV_BPC] = dm.in.link.bpc;
	plan_div_round(PK_HZ_PER_KHZ);
	plan_store(PV_DCLK_KHZ);
	/* Mvid = round(DCLK x Nvid / link clock), both reduced by DP_MVID_REDUCE */
	plan_load(PV_LINK_RATE);
	plan_mul(PK_LS_PER_REDUCE);
	plan_store(PV_LINK_KHZ);
	plan_load(PV_DCLK_KHZ);
	plan_mul(PK_NVID_PER_REDUCE);
	plan_div_round(PV_LINK_KHZ);
	s->mvid = dm.op.val[PV_ACC];
	/* TU fill = round(DCLK x TU size x bits per pixel / (link clock x lanes)), eighths */
	plan_load(PV_LINK_RATE);
	plan_mul(PK_LS_UNIT_KHZ);
	plan_mul(PV_LANES);
	plan_store(PV_LINK_KHZ);
	plan_load(PV_DCLK_KHZ);
	plan_mul(PV_TU_SIZE);
	plan_mul(PK_COLOURS);
	plan_mul(PV_BPC);
	plan_div_round(PV_LINK_KHZ);
	s->tu_int = (uint8_t)(dm.op.val[PV_ACC] >> DP_TU_FRAC_BITS);
	s->tu_frac = (uint8_t)(dm.op.val[PV_ACC] - ((uint32_t)s->tu_int << DP_TU_FRAC_BITS));
}
