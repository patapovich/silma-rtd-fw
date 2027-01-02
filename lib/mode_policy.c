// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Line-buffer mode policy core (design:mode-policy). Port of the line-buffer part of the reference
 * policy model with its 2026-12-05 review overlay: rule E (Dt needs input V blank; full-height
 * scale-up needs room for Dt), rule G (even window heights), rule K (V scale-down and inputs with
 * fewer than POLICY_MIN_TIER_BLANK blank lines need the nominal tier). Rule F (window moved up when
 * the source's V start is too short) needs the input V start, which the measure does not report
 * yet: not applied (the reference model does not apply it without a V start either).
 *
 * The search: for every tier up to the nominal one and every line crop, the band of window heights
 * the line buffer can show (closed-form estimate, then the exact limit check at its edges), the
 * candidate heights of the band (requested height, its neighbours, the band top, integer factors),
 * one candidate per kept / squeezed / zoomed width; every candidate is graded and the best by
 * (grade, tier, grade error, larger height, larger width) is kept; the first of equal ones wins.
 *
 * The aspect setting (design:aspect) only shapes the request: Full = the panel; Auto = the largest
 * window with the display aspect (Keep aspect); 1:1 = the captured size; Integer = a whole V
 * factor with the display-aspect width or a whole H factor (built only with POLICY_ASPECT_INTEGER,
 * else planned as Auto); Zoom = the Auto request, but a kept aspect that does not fit is replaced
 * by the panel width with the sides cropped instead of the squeezed picture (the reference
 * model's zoom fallback).
 *
 * Integer math only: line rates in 1/LR_SCALE Hz, frame rates in mHz, clocks in kHz, grade errors
 * in 1/GERR_ONE. Even sizes round half to even as the reference does (round_even()); other
 * roundings are half up where the reference rounds half to even, and no grid row sits on such an
 * edge (host test).
 */
#include "lib/mode_policy.h"
#include "lib/long_div.h"
#include "lib/work_arena.h"
#include "lib/xcopy.h"
/*
 * the panel side of the limits (tiers, display totals, typical clock): the panel's block of data
 * in the image (design:panel-limits, design:panel-block)
 */
#include "lib/panel.h"

/*
 * Fixed-point units of this file (units, not hardware values): each one is a of the
 * design:mode-policy fixed-point form, or a unit conversion.
 */
#define LR_SCALE                                                                                  \
	16UL                 /* (design:mode-policy fixed point): internal line rates are 1/16 Hz \
			      */
#define HZ_PER_KHZ 1000UL    /* (unit conversion): hertz in one kilohertz */
#define MHZ_PER_HZ 1000UL    /* (unit conversion): millihertz in one hertz */
#define MILLI      1000UL    /* (design:mode-policy fixed point): milli-lines in one line */
#define PER_MILLE  1000UL    /* (unit conversion): the spec grade thresholds are per mille */
#define US_PER_S   1000000UL /* (unit conversion): microseconds in one second */
#define U32_BITS   32u       /* (C type): bits of the uint32_t fixed-point words */
#define BYTE_BITS  8u        /* (C type): bits of a byte (a shift made with moves) */
#define GERR_BITS                                                               \
	16u /* (design:mode-policy fixed point): fraction bits of a grade error \
	     */
#define GERR_ONE (1UL << GERR_BITS) /* one in the grade error fixed point */
/*
 * (design:mode-policy fixed point): fx_div keeps the divisor below this, so a remainder
 * (below the divisor) times GERR_ONE stays under bit 31 of a uint32_t
 */
#define FX_DEN_MAX (1UL << (U32_BITS - 1u - GERR_BITS))
STATIC_ASSERT((FX_DEN_MAX - 1UL) * GERR_ONE <= UINT32_MAX >> 1,
	      "fx_div: remainder x GERR_ONE fits");
/*
 * (design:mode-policy fixed point): grade error units within which a zoom of the same
 * window ties with the earlier candidate: the cut 1/16 px widths move each error by a few units,
 * and the reference keeps the earlier of two equal ones (4 adds no Keep aspect difference from the
 * reference on the 23616-vector sweep of design:aspect, 1 to 16 trade a few either way)
 */
#define GERR_ZOOM_TIE 4UL
/* (design:mode-policy fixed point): a grade error's integer part saturates here (last grade)
 */
#define GERR_CLAMP 8UL
/* (rule G of design:mode-policy): window sizes and positions are even */
#define STEP_EVEN 2u
/* (unit conversion): centring puts half of the room on each side; rounding adds half */
#define HALVES       2u
#define LR_KHZ_SCALE (HZ_PER_KHZ * LR_SCALE)

/*
 * steps of one decision (design:mode-policy cost): a step does at most one unit of the
 * search (the input gate and request, one band estimate, one line-buffer check of a band edge, the
 * candidates of one height, the plan), so one main-loop pass stays inside the kernel budget
 */
#define MP_ST_GATE  0u /* input gate, requested geometry, the Dt crop */
#define MP_ST_CROP  1u /* the next crop (or tier): its band estimate */
#define MP_ST_LO_UP 2u /* band edge walks, one line-buffer check per step (band_step()) */
#define MP_ST_LO_DN 3u
#define MP_ST_HI_DN 4u
#define MP_ST_HI_UP 5u
#define MP_ST_FULL  6u /* the panel height, then the candidate heights of the band */
#define MP_ST_CAND  7u /* the candidates of one height */
#define MP_ST_END   8u /* the best candidate into the plan, or the refusal */
#define MP_ST_DONE  9u /* the decision ended */
/*
 * crops of one tier: the request, its DV-floor crop, its integer crop, then those of the Dt
 * crop
 */
#define MP_CROPS_REQ 3u
#define MP_CROPS     (MP_CROPS_REQ + MP_CROPS_REQ)

/*
 * candidate heights of one band: requested, two neighbours, band top, the integer factors
 */
#define HS_REQUESTED  1u /* the requested height */
#define HS_NEIGHBOURS 2u /* one even step below and above it */
#define HS_BAND_TOP   1u /* the band top */
#define HS_FIXED      (HS_REQUESTED + HS_NEIGHBOURS + HS_BAND_TOP)
#define HS_MAX        (POLICY_INT_FACTOR_MAX + HS_FIXED)

/* grades of the reference model: exact, near (silent), resized (aspect kept), reshaped, last */
#define GRADE_EXACT    0u
#define GRADE_NEAR     (GRADE_EXACT + 1u)
#define GRADE_RESIZED  (GRADE_NEAR + 1u)
#define GRADE_RESHAPED (GRADE_RESIZED + 1u)
#define GRADE_LAST     (POLICY_GRADE_COUNT - 1u)

/* how a candidate fills its window (the reference model's styles) */
#define STYLE_FILL    0u                   /* Full: the whole panel */
#define STYLE_KEEP    1u                   /* aspect kept */
#define STYLE_SQUEEZE (STYLE_KEEP + 1u)    /* panel width, aspect changed */
#define STYLE_ZOOM    (STYLE_SQUEEZE + 1u) /* panel width, sides cropped */

struct policy_cand {
	uint16_t w;
	uint16_t h;
	uint16_t cw;
	uint16_t ch;
	uint8_t style;
	uint8_t loop_tier; /* tier of the profile that found it (its DH comes from that profile) */
	uint8_t tier;
	uint8_t grade;
	uint32_t gerr;
};

/* policy working values of one decision (start to its last step), in the arena (struct mp_work) */
struct mp_pol {
	uint16_t pw; /* panel */
	uint16_t ph;
	uint16_t pvs;
	uint32_t pw16;          /* panel width in 1/LR_SCALE px */
	uint32_t keep_max16;    /* widest aspect-kept width offered as such, 1/LR_SCALE px */
	uint32_t squeeze_max16; /* an aspect-kept width under this also gets a squeezed twin */
	struct policy_in in;    /* copy of the measured input */
	uint16_t hc;            /* normalised input */
	uint16_t vc;
	uint16_t ivt;
	uint32_t ihf16;
	uint32_t f_mhz;
	uint16_t req_w; /* requested geometry */
	uint16_t req_h;
	uint16_t req_cw;
	uint16_t req_ch;
	bool full;
	bool integer;     /* Integer or Integer square with a whole factor (design:aspect) */
	uint8_t aspect;   /* setting in use: Integer without a whole factor is planned as Auto */
	uint8_t fb_style; /* the style that may replace a kept aspect: squeeze, or zoom for Zoom */
	uint16_t req_nv;  /* integer: the whole V factor asked for */
	uint16_t req_nhw; /* Integer square: the width of the whole H factor, 0 = none */
	uint16_t int_ch;  /* integer: lines of the next V factor (a line crop), 0 = none */
	uint32_t ref_w16; /* aspect-kept width at the requested height, 1/LR_SCALE px */
	bool ref_cut;     /* ref_w16 is cut, not exact (Keep aspect: always, see cand_widths()) */
	uint8_t tier;     /* profile in use */
	const struct panel_tier CODE *p; /* limits of the tier in hand */
	uint32_t lr_max16;
	uint32_t lr_min16;
	uint32_t dt_disp_lines; /* display lines Dt must fit in at full height (rule E) */
	uint16_t band_ch;       /* input lines of the band in hand */
	uint32_t band_dt_lines; /* input total lines Dt needs at band_ch input lines (rule E) */
	uint16_t lb_h;          /* window height under the line-buffer check */
	uint16_t win_lo;        /* band of the crop in hand; win_lo > win_hi = no window */
	uint16_t win_hi;
	bool band_full;
	uint16_t hs[HS_MAX];
	uint8_t hs_n;
	uint32_t wk16; /* aspect-kept width of the height in hand, 1/LR_SCALE px */
	struct policy_cand cur;
	struct policy_cand best;
	bool have_best;
	struct mode_decision dec;
	uint8_t st;       /* MP_ST_* of the next step */
	uint8_t asked;    /* aspect setting given to mode_policy_start() */
	uint8_t crop;     /* next crop of the tier in hand, 0 .. MP_CROPS */
	uint8_t hs_i;     /* next candidate height of the band */
	uint16_t crop_dt; /* rule E line crop, 0 = none */
	uint16_t crop_c2; /* DV-floor crop of the request in hand, 0 = none */
};

/*
 * Arithmetic scratch (main context only, never an interrupt). File scope on purpose: SDCC keeps a
 * local or a parameter in registers and spills it to internal RAM (DSEG, never freed) when it lives
 * across a call or a 32-bit library call (multiply, divide, modulo); a member is reloaded after
 * every call and costs no spill byte (box LAB link "Could not get 184 consecutive bytes in
 * internal RAM for area DSEG", 2026-12-11; the same recipe as lib/disp_plan.c). So a statement
 * here makes at most one call and keeps what it needs later in a member. One meaning per member.
 */
struct mp_calc {
	uint32_t md_mul;     /* muldiv(): multiplier */
	uint32_t md_quo;     /* their quotient term */
	bool md_cut;         /* a muldiv() since it was cleared dropped a remainder */
	uint32_t dh_step;    /* pick_dh(): one DH step in display clock (1/LR_SCALE Hz x DH_MULT) */
	uint32_t dh_lo;      /* lowest DH of the clock window */
	uint32_t dh_hi;      /* highest DH of the clock window (then capped at the nominal top) */
	uint32_t dh_tgt;     /* DH of the typical display clock */
	uint32_t lr16;       /* display line rate of the window in hand, 1/LR_SCALE Hz */
	uint32_t used_milli; /* input lines the window uses, milli-lines */
	uint32_t blank_milli; /* input V blank left over, milli-lines */
	uint32_t allow_milli; /* V blank the tier allows, milli-lines */
	uint32_t dt_need;     /* dt_room_short(): input total lines x window height needed */
	uint32_t dt_need_win; /* its window-height term */
	uint32_t dv_need;  /* lb_violates(): input total lines x window height needed (DV floor) */
	uint32_t dv_have;  /* input total lines x window height */
	uint32_t band_ihf; /* band_estimate(): input line rate, Hz */
	uint32_t band_lo;  /* lowest window height of the estimate */
	uint32_t band_hi;  /* highest window height of the estimate */
	uint32_t band_x;   /* one bound under test */
	uint32_t band_blank; /* V blank the tier allows, milli-lines */
	uint32_t g_area;     /* grades: requested capture area */
	uint32_t g_kept;     /* capture area of the candidate */
	uint32_t g_crop;     /* lost capture area (1/GERR_ONE) */
	uint32_t g_vcrop;    /* lost capture lines (1/GERR_ONE) */
	uint32_t g_serr;     /* size error (1/GERR_ONE) */
	uint32_t g_werr;     /* Full: width error, then width + size error (1/GERR_ONE) */
	uint32_t g_aerr;     /* Auto: aspect error (1/GERR_ONE) */
	uint32_t g_wdiff;    /* Auto: |width - aspect-kept width|, 1/LR_SCALE px */
	uint32_t g_shown;    /* Auto: window area */
	uint32_t g_panel;    /* Auto: panel area */
	uint32_t g_fill;     /* Auto: unfilled panel (1/GERR_ONE) */
	uint32_t keep_w16;   /* cand_widths(): aspect-kept width cut to the panel, 1/LR_SCALE px */
	uint32_t cw16;     /* capture width of the candidate in 1/LR_SCALE px (a zoom one is cut) */
	uint16_t dvc_ch;   /* crop_dv(): input lines of the request */
	uint32_t dvc_full; /* panel height x input total lines */
	uint32_t dvc_win;  /* (panel height - one step) x input total lines */
	uint32_t dvc_need; /* input lines x the DV floor */
	uint32_t dvc_crop_full; /* crop at full height */
	uint32_t dvc_crop_win;  /* crop below full height */
	uint32_t dtc_lines;     /* crop_dt(): input lines that leave Dt in the input V blank */
	uint32_t dtc_disp;      /* input lines that leave Dt in the display */
	uint32_t dtc_pm;        /* chosen crop in per mille of a line */
	uint32_t dtc_min;       /* smallest crop allowed, per mille of a line */
	uint32_t vt16;          /* gate(): input total lines x LR_SCALE */
	uint32_t dar_w;         /* request(): display aspect width */
	uint32_t dar_h;         /* display aspect height */
	uint32_t dar_w_ph;      /* aspect width x panel height */
	uint32_t dar_h_pw;      /* aspect height x panel width */
	uint32_t f_top;         /* no_plan_reason(): highest frame rate of the tier, mHz */
	uint8_t ps_a;           /* pol_sum(): byte sum (a local would take XDATA of its own) */
	uint8_t ps_b;           /* its sum of the byte sums */
	uint32_t dv_lines;      /* finish(): input total lines x window height + half a crop line */
};

/*
 * Both live in the shared work arena (lib/work_arena.h): within one decision (mode_policy_start()
 * to the step that ends it) every member is written before it is read, and nothing is kept from
 * one decision to the next (host proof: make host-test-arena, the host tests with the arena
 * poisoned before every call of mode_policy_decide() and of mode_policy_start()).
 */
struct mp_work {
	struct long_div dv;
	struct mp_pol p;
	struct mp_calc c;
};

WORK_ARENA_FITS(struct mp_work);
LONG_DIV_FIRST(struct mp_work, dv);
#define pol  (WORK_ARENA(struct mp_work)->p)
#define calc (WORK_ARENA(struct mp_work)->c)

/* x <= pm per mille, x in 1/GERR_ONE (the same split as muldiv(), folded at build time) */
#define FX_PM(pm) ((pm) / PER_MILLE * GERR_ONE + (pm) % PER_MILLE * GERR_ONE / PER_MILLE)

/* LDIV.n x md_mul / LDIV.d without overflow while LDIV.d x md_mul and the result fit 32 bits */
static uint32_t md_run(void)
{
	long_div();
	calc.md_quo = LDIV.q * calc.md_mul;
	LDIV.n *= calc.md_mul;
	long_div();
	if (LDIV.n)
		calc.md_cut = true;
	return calc.md_quo + LDIV.q;
}

/* a x b / c without overflow while c x b and the result fit 32 bits */
static uint32_t muldiv(uint32_t a, uint32_t b, uint32_t c)
{
	LDIV.n = a;
	calc.md_mul = b;
	LDIV.d = c;
	return md_run();
}

/* muldiv() of a rate and two line counts: 16-bit operands need no widened copy at the call */
static uint32_t muldiv_lines(uint32_t a, uint16_t b, uint16_t c)
{
	LDIV.n = a;
	calc.md_mul = b;
	LDIV.d = c;
	return md_run();
}

/*
 * a x b and a / b as real calls: SDCC reuses a member value held in registers across the inline
 * 32-bit library routine (a spill byte in DSEG, see calc); a call makes it read the member again.
 */
static uint32_t mul32(uint32_t a, uint32_t b)
{
	return a * b;
}

/* a / b (b > 0) */
static uint32_t div32(uint32_t a, uint32_t b)
{
	LDIV.n = a;
	LDIV.d = b;
	long_div();
	return LDIV.q;
}

/* a / b rounded up (b > 0) */
static uint32_t ceil_div(uint32_t a, uint32_t b)
{
	return div32(a + b - 1u, b);
}

/* x rounded down to an even size (rule G) */
static uint16_t floor_even(uint32_t x)
{
	return (uint16_t)(x - x % STEP_EVEN);
}

/* x rounded up to an even size (rule G) */
static uint16_t ceil_even(uint32_t x)
{
	return (uint16_t)(x + x % STEP_EVEN);
}

/*
 * a / b rounded to the nearest even number; a tie (a / b an odd whole number) goes to the even
 * number whose half is even, as the reference model rounds (half to even of a / b / 2): 1865 ->
 * 1864, 1867 -> 1868 (1280 x 1024 kept at 1492 lines)
 */
static uint16_t round_even(uint32_t a, uint32_t b)
{
	LDIV.n = a + b;
	LDIV.d = b + b;
	long_div();
	if ((LDIV.q & 1u) && !LDIV.n)
		LDIV.q--;
	return (uint16_t)(LDIV.q * STEP_EVEN);
}

/*
 * an aspect-kept width in 1/LR_SCALE px to an even width, half up: the width is cut, not exact,
 * so a tie there stands for a value above it (half to even lost a pixel pair: a width a little
 * above 1497, cut to 1497.0, gave 1496 where the reference gives 1498)
 */
static uint16_t round_even_up(uint32_t w16)
{
	return (uint16_t)(div32(w16 + LR_SCALE, LR_SCALE * STEP_EVEN) * STEP_EVEN);
}

/* |a - b| */
static uint16_t absdiff(uint16_t a, uint16_t b)
{
	return a > b ? a - b : b - a;
}

/* num / den in 1/GERR_ONE (den > 0); the divisor is cut to FX_DEN_MAX first (relative 2^-14) */
static uint32_t fx_div(uint32_t num, uint32_t den)
{
	LDIV.n = num;
	LDIV.d = den;
	while (LDIV.d >= FX_DEN_MAX) {
		LDIV.n >>= 1;
		LDIV.d >>= 1;
	}
	long_div();
	if (LDIV.q >= GERR_CLAMP)
		return GERR_CLAMP * GERR_ONE;
	calc.md_quo = LDIV.q * GERR_ONE;
	LDIV.n *= GERR_ONE;
	long_div();
	return calc.md_quo + LDIV.q;
}

/* limits of one tier into pol: profile row and its line-rate window in 1/LR_SCALE Hz */
static void prof_load(uint8_t tier)
{
	uint32_t cap16;

	pol.tier = tier;
	pol.p = &panel.tier[tier];
	pol.lr_max16 = div32(pol.p->dclk_max_khz * LR_KHZ_SCALE, panel.dh_min);
	cap16 = pol.p->lr_cap_hz * LR_SCALE;
	if (cap16 && cap16 < pol.lr_max16)
		pol.lr_max16 = cap16;
	pol.lr_min16 = ceil_div(pol.p->dclk_min_khz * LR_KHZ_SCALE, pol.p->dh_max);
}

/* display H total nearest the typical display clock inside the tier's DH and clock range, 0 = none
 */
static uint16_t pick_dh(uint32_t lr16)
{
	calc.dh_step = lr16 * panel.dh_mult;
	calc.dh_lo = ceil_div(pol.p->dclk_min_khz * LR_KHZ_SCALE, calc.dh_step) * panel.dh_mult;
	if (calc.dh_lo < panel.dh_min)
		calc.dh_lo = panel.dh_min;
	calc.dh_hi = div32(pol.p->dclk_max_khz * LR_KHZ_SCALE, calc.dh_step) * panel.dh_mult;
	if (calc.dh_hi > pol.p->dh_max)
		calc.dh_hi = pol.p->dh_max;
	if (calc.dh_lo > calc.dh_hi)
		return 0u;
	calc.dh_tgt =
		div32(panel.dclk_typ_khz * LR_KHZ_SCALE + calc.dh_step / HALVES, calc.dh_step);
	calc.dh_tgt *= panel.dh_mult;
	if (calc.dh_hi > panel.tier[POLICY_TIER_NOMINAL].dh_max)
		calc.dh_hi = panel.tier[POLICY_TIER_NOMINAL].dh_max;
	if (calc.dh_lo > calc.dh_hi || calc.dh_tgt < calc.dh_lo)
		return (uint16_t)calc.dh_lo;
	return (uint16_t)(calc.dh_tgt > calc.dh_hi ? calc.dh_hi : calc.dh_tgt);
}

/* input V blank (in time) longer than the tier allows at window height lb_h of band_ch lines */
static bool blank_too_long(void)
{
	calc.used_milli = muldiv((uint32_t)pol.ph * pol.band_ch, MILLI, pol.lb_h);
	calc.blank_milli = mul32(pol.ivt, MILLI);
	if (calc.used_milli >= calc.blank_milli)
		return false;
	calc.blank_milli -= calc.used_milli;
	calc.allow_milli = muldiv(pol.ihf16, pol.p->vblank_us, US_PER_S / MILLI * LR_SCALE);
	return calc.blank_milli > calc.allow_milli;
}

/* rule E: V scale-up needs Dt room in the input V blank and, at full height, in the display */
static bool dt_room_short(void)
{
	if (pol.ivt < pol.band_dt_lines)
		return true;
	if (pol.lb_h < pol.ph)
		return false;
	calc.dt_need = mul32(pol.dt_disp_lines, pol.band_ch);
	calc.dt_need_win = mul32(POLICY_DT_MIN + POLICY_DT_DV_MARGIN, pol.lb_h);
	calc.dt_need += calc.dt_need_win;
	calc.dv_have = mul32(pol.ivt, pol.lb_h);
	return calc.dv_have < calc.dt_need;
}

/* any line-buffer limit of the tier in hand broken by window height h of band_ch input lines */
static bool lb_violates(uint16_t h)
{
	pol.lb_h = h;
	if (pol.f_mhz < pol.p->f_min_mhz || pol.lb_h > pol.ph)
		return true;
	calc.dv_need = mul32(pol.lb_h, POLICY_VSD_MAX);
	if (calc.dv_need < pol.band_ch)
		return true;
	calc.dv_need =
		mul32(pol.lb_h >= pol.ph ? panel.dv_min_full : panel.dv_min_win, pol.band_ch);
	calc.dv_have = mul32(pol.ivt, pol.lb_h);
	if (calc.dv_have < calc.dv_need)
		return true;
	calc.lr16 = muldiv_lines(pol.ihf16, pol.lb_h, pol.band_ch);
	if (calc.lr16 > pol.lr_max16 || calc.lr16 < pol.lr_min16)
		return true;
	if (!pick_dh(calc.lr16))
		return true;
	if (blank_too_long())
		return true;
	return pol.lb_h > pol.band_ch && dt_room_short();
}

/* closed-form estimate of the window band (below the panel height) of band_ch input lines */
static void band_estimate(void)
{
	calc.band_ihf = pol.ihf16 / LR_SCALE;
	calc.band_lo = ceil_div(pol.band_ch, POLICY_VSD_MAX);
	calc.band_x = ceil_div((uint32_t)panel.dv_min_win * pol.band_ch, pol.ivt);
	if (calc.band_x > calc.band_lo)
		calc.band_lo = calc.band_x;
	calc.band_x = ceil_div(pol.lr_min16 / LR_SCALE * pol.band_ch, calc.band_ihf);
	if (calc.band_x > calc.band_lo)
		calc.band_lo = calc.band_x;
	calc.band_hi = pol.ph - STEP_EVEN;
	/* muldiv() through its members: three widened arguments would spill */
	LDIV.n = pol.lr_max16 / LR_SCALE;
	calc.md_mul = pol.band_ch;
	LDIV.d = calc.band_ihf;
	calc.band_x = md_run();
	if (calc.band_x < calc.band_hi)
		calc.band_hi = calc.band_x;
	calc.band_blank = muldiv(pol.ihf16, pol.p->vblank_us, US_PER_S / MILLI * LR_SCALE);
	calc.band_x = mul32(pol.ivt, MILLI);
	if (calc.band_x > calc.band_blank) {
		calc.band_x = ceil_div(calc.band_x - calc.band_blank, MILLI);
		calc.band_x = div32(mul32(pol.ph, pol.band_ch), calc.band_x);
		if (calc.band_x < calc.band_hi)
			calc.band_hi = calc.band_x;
	}
	if (pol.ivt < pol.band_dt_lines && pol.band_ch < calc.band_hi)
		calc.band_hi = pol.band_ch;
	pol.win_lo = calc.band_lo < STEP_EVEN ? STEP_EVEN : ceil_even(calc.band_lo);
	pol.win_hi = floor_even(calc.band_hi);
}

/*
 * band of pol.band_ch input lines: the estimate here, then the steps MP_ST_LO_UP .. MP_ST_FULL move
 * both edges onto the limits with the exact check (band_step())
 */
static void band_begin(void)
{
	pol.band_dt_lines = (uint32_t)pol.band_ch + POLICY_DT_MIN + POLICY_DT_BLANK_MARGIN;
	band_estimate();
	pol.st = MP_ST_LO_UP;
}

/*
 * one edge-walk step of the band: true after one line-buffer check, false when the state moved on
 * without one. In order: the low edge up past the heights that break a limit, down while the
 * height below keeps them; the high edge down, then up; then the panel height.
 */
static bool band_step(void)
{
	switch (pol.st) {
	case MP_ST_LO_UP:
		if (pol.win_lo > pol.win_hi)
			break;
		if (lb_violates(pol.win_lo))
			pol.win_lo += STEP_EVEN;
		else
			pol.st = MP_ST_LO_DN;
		return true;
	case MP_ST_LO_DN:
		if (pol.win_lo > pol.win_hi || pol.win_lo <= STEP_EVEN)
			break;
		if (!lb_violates(pol.win_lo - STEP_EVEN))
			pol.win_lo -= STEP_EVEN;
		else
			pol.st = MP_ST_HI_DN;
		return true;
	case MP_ST_HI_DN:
		if (pol.win_hi < pol.win_lo)
			break;
		if (lb_violates(pol.win_hi))
			pol.win_hi -= STEP_EVEN;
		else
			pol.st = MP_ST_HI_UP;
		return true;
	case MP_ST_HI_UP:
		if (pol.win_lo > pol.win_hi || pol.win_hi + STEP_EVEN >= pol.ph)
			break;
		if (!lb_violates(pol.win_hi + STEP_EVEN))
			pol.win_hi += STEP_EVEN;
		else
			pol.st = MP_ST_FULL;
		return true;
	default: /* MP_ST_FULL */
		pol.band_full = !lb_violates(pol.ph);
		pol.st = MP_ST_CAND;
		return true;
	}
	pol.st++;
	return false;
}

/* is window height h inside the band of the current tier and crop (the panel height only if whole)
 */
static bool band_has(uint16_t h)
{
	if (h >= pol.ph)
		return pol.band_full && h == pol.ph;
	return pol.win_lo <= pol.win_hi && pol.win_lo <= h && h <= pol.win_hi;
}

/* nearest band height at or below the requested height, 0 = none */
static uint16_t band_below_req(void)
{
	uint16_t even = floor_even(pol.req_h);
	uint16_t x = 0u;

	if (pol.win_lo <= pol.win_hi && pol.req_h >= pol.win_lo)
		x = even < pol.win_hi ? even : pol.win_hi;
	if (pol.band_full && pol.req_h >= pol.ph)
		x = pol.ph;
	return x;
}

/* nearest band height at or above the requested height, 0 = none */
static uint16_t band_above_req(void)
{
	uint16_t even = ceil_even(pol.req_h);
	uint16_t x = 0u;

	if (pol.band_full && pol.req_h <= pol.ph)
		x = pol.ph;
	if (pol.win_lo <= pol.win_hi && pol.req_h <= pol.win_hi)
		x = even > pol.win_lo ? even : pol.win_lo;
	return x;
}

/* sorted, unique insert into the candidate heights */
static void hs_add(uint16_t h)
{
	uint8_t i, j;

	if (!h)
		return;
	for (i = 0u; i < pol.hs_n && pol.hs[i] < h; i++)
		;
	if (i < pol.hs_n && pol.hs[i] == h)
		return;
	for (j = pol.hs_n; j > i; j--)
		pol.hs[j] = pol.hs[j - 1u];
	pol.hs[i] = h;
	pol.hs_n++;
}

/*
 * the error terms of one height that every width of it shares: lost capture lines, height error
 * (once per height, not per width: design:mode-policy cost)
 */
static void grade_height(void)
{
	calc.g_vcrop = fx_div(pol.req_ch - pol.cur.ch, pol.req_ch);
	calc.g_serr = fx_div(absdiff(pol.cur.h, pol.req_h), pol.req_h);
}

/* the error term both grades take per width: lost capture area */
static void grade_common(void)
{
	/* in 1/LR_SCALE px: a zoom width graded whole would lose up to a pixel column of crop */
	calc.g_area = mul32(mul32(pol.req_cw, pol.req_ch), LR_SCALE);
	calc.g_kept = mul32(calc.cw16, pol.cur.ch);
	calc.g_crop = fx_div(calc.g_area - calc.g_kept, calc.g_area);
}

/* Full request: grade and errors of the candidate against the whole panel */
static void grade_full(void)
{
	grade_common();
	calc.g_werr = fx_div(absdiff(pol.cur.w, pol.req_w), pol.req_w);
	calc.g_werr += calc.g_serr;
	pol.cur.gerr = calc.g_werr + calc.g_crop;
	if (absdiff(pol.cur.h, pol.req_h) <= POLICY_EXACT_H_TOL &&
	    absdiff(pol.cur.w, pol.req_w) <= POLICY_EXACT_W_TOL && !calc.g_crop) {
		pol.cur.grade = GRADE_EXACT;
		pol.cur.gerr = 0u;
	} else if (calc.g_werr <= FX_PM(POLICY_GRADE_NEAR_SCALE_PM) &&
		   calc.g_vcrop <= FX_PM(POLICY_GRADE_NEAR_CROP_PM)) {
		pol.cur.grade = GRADE_NEAR;
	} else if (calc.g_vcrop <= FX_PM(POLICY_GRADE_AUTO_CROP_PM)) {
		pol.cur.grade = GRADE_RESIZED;
	} else {
		pol.cur.grade = GRADE_LAST;
	}
}

/*
 * aspect-kept request (Auto, 1:1, Integer); aerr = relative width error against the aspect-kept
 * width pol.wk16. Integer is exact only at the asked V factor and near at another whole factor
 */
static void grade_aspect(void)
{
	uint16_t int_n = 0u;
	uint8_t at_size;

	grade_common();
	calc.g_shown = mul32(pol.cur.w, pol.cur.h);
	calc.g_panel = mul32(pol.pw, pol.ph);
	calc.g_fill = GERR_ONE - fx_div(calc.g_shown, calc.g_panel);
	calc.g_aerr = 0u;
	if (pol.cur.style != STYLE_ZOOM) {
		calc.g_wdiff = mul32(pol.cur.w, LR_SCALE); /* the width, then its difference */
		if (calc.g_wdiff > pol.wk16)
			calc.g_wdiff -= pol.wk16;
		else
			calc.g_wdiff = pol.wk16 - calc.g_wdiff;
		calc.g_aerr = fx_div(calc.g_wdiff, pol.wk16);
	}
	at_size = absdiff(pol.cur.h, pol.req_h) <= POLICY_EXACT_H_TOL;
	if (POLICY_ASPECT_INTEGER && pol.integer) {
		if (!(pol.cur.h % pol.cur.ch))
			int_n = pol.cur.h / pol.cur.ch;
		at_size = int_n == pol.req_nv &&
			  (pol.aspect == POLICY_ASPECT_INT || pol.cur.style != STYLE_KEEP ||
			   absdiff(pol.cur.w, pol.req_w) <= POLICY_EXACT_W_TOL);
	}
	pol.cur.grade = GRADE_EXACT;
	pol.cur.gerr = 0u;
	if (at_size && calc.g_aerr <= FX_PM(POLICY_GRADE_EXACT_ASPECT_PM) && !calc.g_crop)
		return;
	pol.cur.gerr = calc.g_serr + calc.g_aerr + calc.g_crop;
	if (POLICY_ASPECT_INTEGER && pol.integer) {
		if (calc.g_aerr <= FX_PM(POLICY_GRADE_NEAR_ASPECT_PM) &&
		    calc.g_crop <= FX_PM(POLICY_GRADE_AUTO_CROP_PM)) {
			pol.cur.grade = GRADE_RESIZED;
			if (int_n) {
				pol.cur.grade = GRADE_NEAR;
				pol.cur.gerr -= calc.g_aerr;
			}
			return;
		}
	} else if (calc.g_serr <= FX_PM(POLICY_GRADE_NEAR_SCALE_PM) &&
		   calc.g_aerr <= FX_PM(POLICY_GRADE_NEAR_ASPECT_PM) &&
		   calc.g_vcrop <= FX_PM(POLICY_GRADE_NEAR_CROP_PM) &&
		   calc.g_crop <= FX_PM(POLICY_GRADE_NEAR_CROP_PM)) {
		pol.cur.grade = GRADE_NEAR;
		return;
	} else if (calc.g_aerr <= FX_PM(POLICY_GRADE_NEAR_ASPECT_PM) &&
		   calc.g_vcrop <= FX_PM(POLICY_GRADE_AUTO_CROP_PM) &&
		   calc.g_crop <= FX_PM(POLICY_GRADE_AUTO_CROP_PM)) {
		pol.cur.grade = GRADE_RESIZED;
		return;
	}
	pol.cur.grade = GRADE_LAST;
	pol.cur.gerr = calc.g_fill + calc.g_aerr + calc.g_crop;
	if (pol.cur.style == pol.fb_style && calc.g_vcrop <= FX_PM(POLICY_GRADE_AUTO_CROP_PM)) {
		pol.cur.grade = GRADE_RESHAPED;
		pol.cur.gerr = calc.g_fill;
	}
}

/* the candidate in hand beats the best one: (grade, tier, error, larger h, larger w) */
static bool cand_better(void)
{
	if (!pol.have_best)
		return true;
	if (pol.cur.grade != pol.best.grade)
		return pol.cur.grade < pol.best.grade;
	if (pol.cur.tier != pol.best.tier)
		return pol.cur.tier < pol.best.tier;
	if (pol.cur.style == STYLE_ZOOM && pol.cur.w == pol.best.w && pol.cur.h == pol.best.h &&
	    pol.cur.gerr + GERR_ZOOM_TIE >= pol.best.gerr)
		return false;
	if (pol.cur.gerr != pol.best.gerr)
		return pol.cur.gerr < pol.best.gerr;
	if (pol.cur.h != pol.best.h)
		return pol.cur.h > pol.best.h;
	return pol.cur.w > pol.best.w;
}

/* one candidate (width, capture width, style) of the current height: tier, grade, keep if better */
static void cand_offer(uint16_t w, uint16_t cw, uint8_t style)
{
	pol.cur.w = w;
	pol.cur.cw = cw;
	pol.cur.style = style;
	if (style != STYLE_ZOOM)
		calc.cw16 = mul32(cw, LR_SCALE);
	pol.cur.loop_tier = pol.tier;
	pol.cur.tier = pol.tier;
	/* rule K: V scale-down and short input blanks were never measured on the line buffer */
	if (pol.cur.h < pol.cur.ch || pol.ivt < (uint32_t)pol.cur.ch + POLICY_MIN_TIER_BLANK)
		pol.cur.tier = POLICY_TIER_NOMINAL;
	if (pol.full)
		grade_full();
	else
		grade_aspect();
	if (cand_better()) {
		xdata_copy((uint8_t XDATA *)&pol.best, (const uint8_t XDATA *)&pol.cur,
			   sizeof(pol.best));
		pol.have_best = true;
	}
}

/*
 * the widths of one height: Full = the panel; the others = aspect kept, squeezed or zoomed, and
 * Integer square first its whole-H-factor width
 */
static void cand_widths(uint16_t h, uint16_t ch)
{
	pol.cur.h = h;
	pol.cur.ch = ch;
	grade_height();
	if (pol.full) {
		cand_offer(pol.pw, pol.req_cw, STYLE_FILL);
		return;
	}
	calc.md_cut = pol.ref_cut;
	pol.wk16 = muldiv_lines(pol.ref_w16, pol.cur.h, pol.req_h);
	pol.wk16 = muldiv_lines(pol.wk16, pol.req_ch, pol.cur.ch);
	if (POLICY_ASPECT_INTEGER && pol.req_nhw)
		cand_offer(pol.req_nhw, pol.req_cw, STYLE_KEEP);
	if (pol.wk16 <= pol.keep_max16) {
		calc.keep_w16 = pol.wk16;
		if (calc.keep_w16 > pol.pw16)
			calc.keep_w16 = pol.pw16;
		/* a cut width rounds half up (its tie stands for a value above), an exact one half
		 * to even as the reference
		 */
		if (calc.md_cut)
			cand_offer(round_even_up(calc.keep_w16), pol.req_cw, STYLE_KEEP);
		else
			cand_offer(round_even(calc.keep_w16, LR_SCALE), pol.req_cw, STYLE_KEEP);
		if (pol.wk16 < pol.squeeze_max16)
			cand_offer(pol.pw, pol.req_cw, STYLE_SQUEEZE);
		return;
	}
	cand_offer(pol.pw, pol.req_cw, STYLE_SQUEEZE);
	calc.cw16 = muldiv(mul32(pol.req_cw, pol.pw), LR_SCALE * LR_SCALE, pol.wk16);
	cand_offer(pol.pw, (uint16_t)div32(calc.cw16, LR_SCALE), STYLE_ZOOM);
}

/* the candidate heights of the band in hand (none without a band) */
static void cand_heights(void)
{
	uint8_t k;

	pol.hs_n = 0u;
	pol.hs_i = 0u;
	if (pol.win_lo > pol.win_hi && !pol.band_full)
		return;
	if (band_has(pol.req_h))
		hs_add(pol.req_h);
	hs_add(band_below_req());
	hs_add(band_above_req());
	hs_add(pol.band_full ? pol.ph : pol.win_hi);
	for (k = 1u; k <= POLICY_INT_FACTOR_MAX; k++)
		if (band_has((uint16_t)(k * pol.band_ch)))
			hs_add((uint16_t)(k * pol.band_ch));
}

/* the candidates of the next even candidate height; false = no height left */
static bool cand_next(void)
{
	while (pol.hs_i < pol.hs_n && (pol.hs[pol.hs_i] % STEP_EVEN))
		pol.hs_i++;
	if (pol.hs_i >= pol.hs_n)
		return false;
	cand_widths(pol.hs[pol.hs_i], pol.band_ch);
	pol.hs_i++;
	return true;
}

/* crop that brings a source with (almost) no V blank inside the DV floor, 0 = none needed */
static uint16_t crop_dv(uint16_t ch)
{
	calc.dvc_ch = ch;
	calc.dvc_full = mul32(pol.ph, pol.ivt);
	calc.dvc_need = mul32(calc.dvc_ch, panel.dv_min_full);
	if (calc.dvc_need <= calc.dvc_full)
		return 0u;
	calc.dvc_win = mul32((uint32_t)pol.ph - STEP_EVEN, pol.ivt);
	calc.dvc_need = mul32(calc.dvc_ch, panel.dv_min_win);
	if (calc.dvc_need <= calc.dvc_win)
		return 0u;
	calc.dvc_crop_full = div32(calc.dvc_full, panel.dv_min_full);
	calc.dvc_crop_win = div32(calc.dvc_win, panel.dv_min_win);
	return (uint16_t)(calc.dvc_crop_full > calc.dvc_crop_win ? calc.dvc_crop_full :
								   calc.dvc_crop_win);
}

/*
 * input lines of crop pol.crop of the tier in hand into pol.band_ch, 0 = none. Per request line
 * count (the requested one, then the Dt crop): the count itself, then its DV-floor crop, then
 * (integer) the line crop of the next V factor when it keeps at least POLICY_INT_CROP_MIN_PM of the
 * lines
 */
static void crop_lines(void)
{
	uint8_t k = pol.crop;

	pol.band_ch = pol.req_ch;
	if (k >= MP_CROPS_REQ) {
		pol.band_ch = pol.crop_dt;
		k -= MP_CROPS_REQ;
		if (!pol.band_ch)
			return;
	}
	if (!k) {
		pol.crop_c2 = crop_dv(pol.band_ch);
		return;
	}
	if (k == 1u) {
		pol.band_ch = pol.crop_c2;
		return;
	}
	if (POLICY_ASPECT_INTEGER && pol.int_ch &&
	    mul32(pol.int_ch, PER_MILLE) >= mul32(pol.band_ch, POLICY_INT_CROP_MIN_PM))
		pol.band_ch = pol.int_ch;
	else
		pol.band_ch = 0u;
}

/* rule E: line crop that leaves room for Dt, 0 = none tried */
static uint16_t crop_dt(void)
{
	if (pol.ivt <= POLICY_DT_MIN + POLICY_DT_BLANK_MARGIN)
		return 0u;
	calc.dtc_lines = pol.ivt - (POLICY_DT_MIN + POLICY_DT_BLANK_MARGIN);
	calc.dtc_disp = mul32(pol.ph, pol.ivt - (POLICY_DT_MIN + POLICY_DT_DV_MARGIN));
	calc.dtc_disp = div32(calc.dtc_disp, pol.dt_disp_lines);
	if (calc.dtc_disp < calc.dtc_lines)
		calc.dtc_lines = calc.dtc_disp;
	if (calc.dtc_lines >= pol.req_ch)
		return 0u;
	calc.dtc_pm = mul32(calc.dtc_lines, PER_MILLE);
	calc.dtc_min = mul32(pol.req_ch, POLICY_DT_CROP_MIN_PM);
	if (calc.dtc_pm >= calc.dtc_min)
		return (uint16_t)calc.dtc_lines;
	return 0u;
}

/*
 * MP_ST_CROP: every tier up to the nominal one, in each the crops of crop_lines(): the band
 * estimate of the next crop that has lines, or MP_ST_END after the last one
 */
static void crop_step(void)
{
	for (;;) {
		if (pol.crop >= MP_CROPS) {
			if (pol.tier >= POLICY_TIER_NOMINAL) {
				pol.st = MP_ST_END;
				return;
			}
			prof_load(pol.tier + 1u);
			pol.crop = 0u;
		}
		crop_lines();
		pol.crop++;
		if (pol.band_ch) {
			band_begin();
			return;
		}
	}
}

/* input gate: things no line-buffer plan can work around (also sets the normalised input) */
static uint8_t gate(void)
{
	if (pol.in.interlaced && !pol.in.bob)
		return POLICY_REASON_INTERLACE;
	/* a zero size would divide by 0 below (h_active under one repeated pixel: zero width) */
	if (!pol.in.h_total || !pol.in.v_total || !pol.in.pixel_rep || !pol.in.v_active ||
	    pol.in.h_active < pol.in.pixel_rep)
		return POLICY_REASON_NO_BLANK;
	pol.ihf16 = muldiv(pol.in.pixel_khz * HZ_PER_KHZ, LR_SCALE, pol.in.h_total);
	calc.vt16 = (uint32_t)pol.in.v_total * LR_SCALE;
	pol.f_mhz = muldiv(pol.ihf16, MHZ_PER_HZ, calc.vt16);
	pol.hc = pol.in.h_active / pol.in.pixel_rep;
	pol.vc = pol.in.v_active;
	pol.ivt = pol.in.v_total;
	if (pol.ihf16 < POLICY_IN_LINE_RATE_MIN_HZ * LR_SCALE)
		return POLICY_REASON_HS_COUNTER;
	if (pol.in.v_total > POLICY_IN_VTOTAL_MAX)
		return POLICY_REASON_VS_COUNTER;
	if (pol.in.h_total > (pol.in.pixel_khz > POLICY_IN_WIDE_PATH_KHZ ?
				      POLICY_IN_HTOTAL_MAX_WIDE :
				      POLICY_IN_HTOTAL_MAX))
		return POLICY_REASON_HT_COUNTER;
	if (pol.in.h_active > POLICY_IN_CAP_W_MAX || pol.in.v_active > POLICY_IN_CAP_H_MAX)
		return POLICY_REASON_CAPTURE;
	if (pol.in.h_active >= pol.in.h_total || pol.in.v_active >= pol.in.v_total)
		return POLICY_REASON_NO_BLANK;
	if (pol.f_mhz < POLICY_IN_FRAME_RATE_MIN_MHZ)
		return POLICY_REASON_MEAS_TIMEOUT;
	return POLICY_REASON_NONE;
}

/* is the input one of the standard-definition formats (spec SD_LINES_* x SD_WIDTH_*) */
static bool sd_format(void)
{
	return (pol.vc == POLICY_SD_LINES_A || pol.vc == POLICY_SD_LINES_B ||
		pol.vc == POLICY_SD_LINES_C) &&
	       (pol.hc == POLICY_SD_WIDTH_A || pol.hc == POLICY_SD_WIDTH_B);
}

/*
 * display aspect of the source (design:aspect): the AVI picture aspect, then SD and low-resolution
 * 4:3, else square pixels
 */
static void source_dar(void)
{
	calc.dar_w = pol.hc;
	calc.dar_h = pol.vc;
	if (POLICY_BOB && pol.in.interlaced)
		calc.dar_h *= HALVES; /* a field has every other line of the picture */
	if (pol.in.pic_aspect == POLICY_PIC_16_9) {
		calc.dar_w = POLICY_PIC_16_9_W;
		calc.dar_h = POLICY_PIC_16_9_H;
	} else if (pol.in.pic_aspect == POLICY_PIC_4_3 || sd_format() ||
		   pol.vc <= POLICY_LOWRES_LINES) {
		calc.dar_w = POLICY_SD_DAR_W;
		calc.dar_h = POLICY_SD_DAR_H;
	}
}

#if POLICY_ASPECT_INTEGER
/*
 * Integer request: V factor N = panel lines / lines, height N x lines (an odd height crops one
 * line: rule G); width from the display aspect, or (Integer square) the whole H factor nearest N x
 * the pixel aspect, lowered until it fits the panel. The next factor's line crop is kept for the
 * search.
 */
static void request_int(void)
{
	uint32_t x;  /* display-aspect width terms */
	uint16_t nh; /* whole H factor of Integer square */

	pol.req_nv = pol.ph / pol.vc;
	pol.req_h = pol.req_nv * pol.vc;
	pol.int_ch = pol.ph / (pol.req_nv + 1u);
	x = mul32(pol.req_h, calc.dar_w);
	pol.req_w = round_even(x, calc.dar_h);
	if (pol.req_w > pol.pw)
		pol.req_w = pol.pw;
	if (pol.aspect == POLICY_ASPECT_INT_SQUARE) {
		/* N x pixel aspect = display-aspect width / width, rounded, at most the panel's */
		x = muldiv(x, HALVES, calc.dar_h);
		nh = (uint16_t)((div32(x, pol.hc) + 1u) / HALVES);
		pol.req_nhw = pol.pw / pol.hc;
		if (nh > pol.req_nhw)
			nh = pol.req_nhw;
		if (!nh)
			nh = 1u;
		pol.req_nhw = nh * pol.hc;
		if (pol.req_nhw > pol.pw)
			pol.req_nhw = pol.pw;
		pol.req_nhw = round_even(pol.req_nhw, 1u);
		pol.req_w = pol.req_nhw;
	}
	if (pol.req_h % STEP_EVEN) {
		pol.req_ch = pol.vc - 1u;
		pol.req_h = pol.req_nv * pol.req_ch;
	}
}
#else
/* built without the Integer settings (POLICY_ASPECT_INTEGER 0): never called */
static void request_int(void)
{
}
#endif

/*
 * 1:1 request: the captured size, cut to the panel (centre crop) and rounded to the nearest even
 * size, half to even as the reference model (an odd size scales by one pixel or line); the
 * aspect-kept width rule is the content aspect of that size
 */
static void request_native(void)
{
	pol.req_cw = pol.hc < pol.pw ? pol.hc : pol.pw;
	pol.req_ch = pol.vc < pol.ph ? pol.vc : pol.ph;
	pol.req_w = round_even(pol.req_cw, 1u);
	pol.req_h = round_even(pol.req_ch, 1u);
	calc.md_cut = false; /* every step of ref_w16 counts, the crop to the panel too */
	LDIV.n = muldiv_lines(mul32(calc.dar_w, LR_SCALE), pol.req_cw, pol.hc);
	calc.md_mul = pol.vc;
	LDIV.d = calc.dar_h;
	pol.ref_w16 = muldiv_lines(md_run(), pol.req_h, pol.req_ch);
	pol.ref_cut = calc.md_cut;
}

/* requested geometry of the aspect setting (design:aspect), the panel for Full */
static void request(uint8_t aspect)
{
	pol.aspect = aspect;
	pol.req_cw = pol.hc;
	pol.req_ch = pol.vc;
	pol.req_w = pol.pw;
	pol.req_h = pol.ph;
	pol.req_nv = 0u;
	pol.req_nhw = 0u;
	pol.int_ch = 0u;
	pol.integer = false;
	pol.full = false;
	pol.fb_style = STYLE_SQUEEZE;
	if (aspect == POLICY_ASPECT_ZOOM)
		pol.fb_style = STYLE_ZOOM;
	if (aspect == POLICY_ASPECT_FULL || aspect >= POLICY_ASPECT_COUNT) {
		pol.full = true;
		return;
	}
	source_dar();
	if (aspect == POLICY_ASPECT_NATIVE) {
		request_native();
		return;
	}
	if (POLICY_ASPECT_INTEGER && aspect >= POLICY_ASPECT_INT && aspect != POLICY_ASPECT_ZOOM &&
	    pol.vc <= pol.ph) {
		pol.integer = true;
		request_int();
		pol.ref_w16 = mul32(pol.req_w, LR_SCALE);
		pol.ref_cut = false;
		return;
	}
	/* Keep aspect, Zoom (Keep aspect with the zoom fallback), and Integer of a source taller
	 * than the panel or built without Integer
	 */
	pol.aspect = POLICY_ASPECT_AUTO;
	calc.dar_w_ph = mul32(calc.dar_w, pol.ph);
	calc.dar_h_pw = mul32(calc.dar_h, pol.pw);
	if (calc.dar_w_ph >= calc.dar_h_pw) {
		pol.req_h = round_even((uint32_t)pol.pw * calc.dar_h, calc.dar_w);
		if (pol.req_h > pol.ph)
			pol.req_h = pol.ph;
	} else {
		pol.req_w = round_even((uint32_t)pol.ph * calc.dar_w, calc.dar_h);
		if (pol.req_w > pol.pw)
			pol.req_w = pol.pw;
	}
	pol.ref_w16 = mul32(pol.req_w, LR_SCALE);
	pol.ref_cut = false;
}

/* scaler path of the best candidate: scale down, scale up, window or 1:1 */
static uint8_t path_of(void)
{
	if (pol.best.w < pol.best.cw || pol.best.h < pol.best.ch)
		return POLICY_PATH_SCALE_DOWN;
	if (pol.best.w > pol.best.cw || pol.best.h > pol.best.ch)
		return POLICY_PATH_SCALE_UP;
	if (pol.best.w < pol.pw || pol.best.h < pol.ph)
		return POLICY_PATH_WINDOW;
	return POLICY_PATH_1TO1;
}

#if POLICY_BOB
/*
 * the display lines and their rate for a field: the display frame lasts as long as the fields do on
 * average, half an input line more than the V total (spec/video/interlace.md B6), so both are
 * reckoned in half lines
 */
static void finish_field(void)
{
	pol.dec.in_half = 0u;
	if (!pol.in.interlaced)
		return;
	pol.dec.in_half = 1u;
	calc.dv_lines = mul32(HALVES * (uint32_t)pol.ivt + 1u, pol.best.h) + pol.best.ch;
	pol.dec.dv = (uint16_t)div32(calc.dv_lines, HALVES * (uint32_t)pol.best.ch);
	calc.lr16 = muldiv_lines(pol.ihf16, HALVES * pol.dec.dv, HALVES * pol.ivt + 1u);
}
#else
#define finish_field() ((void)0)
#endif

/* the plan of the best candidate into pol.dec */
static void finish(void)
{
	calc.lr16 = muldiv_lines(pol.ihf16, pol.best.h, pol.best.ch);
	prof_load(pol.best.loop_tier);
	pol.dec.reason = POLICY_REASON_NONE;
	pol.dec.path = path_of();
	pol.dec.tier = pol.best.tier;
	pol.dec.win_w = pol.best.w;
	pol.dec.win_h = pol.best.h;
	pol.dec.win_x = floor_even((pol.pw - pol.best.w) / HALVES);
	pol.dec.win_y = floor_even((pol.ph - pol.best.h) / HALVES);
	pol.dec.cap_w = pol.best.cw;
	pol.dec.cap_h = pol.best.ch;
	pol.dec.cap_x = (pol.hc - pol.best.cw) / HALVES;
	pol.dec.cap_y = (pol.vc - pol.best.ch) / HALVES;
	pol.dec.dh = pick_dh(calc.lr16);
	calc.dv_lines = mul32(pol.ivt, pol.best.h) + pol.best.ch / HALVES;
	pol.dec.dv = (uint16_t)div32(calc.dv_lines, pol.best.ch);
	/*
	 * Frame lock: DV is whole lines, so the display line rate is the one that fits DV lines
	 * into one input frame (ihf x DV / ivt), not ihf x h / ch. (gamma J4 R43 / R44,
	 * 800x600 up to 1536 lines: DV 1607.68 -> 1608, plan_ck 20832 vs frame-locked 20836, disp
	 * E_FIFO).
	 */
	calc.lr16 = muldiv_lines(pol.ihf16, pol.dec.dv, pol.ivt);
	finish_field();
	pol.dec.dclk_khz = muldiv(calc.lr16, pol.dec.dh, LR_KHZ_SCALE);
	pol.dec.lr_hz = (calc.lr16 + LR_SCALE / HALVES) / LR_SCALE;
	if (pol.best.h > pol.best.ch)
		pol.dec.dt_x256 = POLICY_DT_MIN * POLICY_DT_UNIT;
	else if (pol.best.h < pol.best.ch)
		pol.dec.dt_x256 =
			(uint16_t)(POLICY_DT_SD_BASE_X256 +
				   muldiv(POLICY_DT_SD_SLOPE_X256, pol.best.ch, pol.best.h));
	else
		pol.dec.dt_x256 = POLICY_DT_BYPASS_X256;
}

/* reason of an input no tier can show: frame rate under the floor, over the top, else the band */
static uint8_t no_plan_reason(void)
{
	if (pol.f_mhz < pol.p->f_min_mhz)
		return POLICY_REASON_F_MIN;
	calc.f_top = muldiv(pol.lr_max16, MHZ_PER_HZ, panel.dv_min_full * LR_SCALE);
	if (pol.f_mhz > calc.f_top)
		return POLICY_REASON_F_MAX;
	return POLICY_REASON_BAND;
}

/* refused input: no blank on the axis with the active size at or above its total */
static void facts_no_blank(void)
{
	if (!pol.in.h_total || !pol.in.v_total || !pol.in.pixel_rep || !pol.in.v_active ||
	    pol.in.h_active < pol.in.pixel_rep)
		return; /* a zero size: no value to show */
	if (pol.in.h_active >= pol.in.h_total) {
		pol.dec.unit = POLICY_UNIT_PX;
		pol.dec.meas = pol.in.h_active;
		pol.dec.lim_hi = pol.in.h_total - 1u;
		return;
	}
	pol.dec.unit = POLICY_UNIT_LINES;
	pol.dec.meas = pol.in.v_active;
	pol.dec.lim_hi = pol.in.v_total - 1u;
}

/* refused input: frame rate against the panel window (nominal floor .. full-height top) */
static void facts_frame_rate(void)
{
	prof_load(POLICY_TIER_NOMINAL);
	pol.dec.unit = POLICY_UNIT_MHZ;
	pol.dec.meas = pol.f_mhz;
	pol.dec.lim_lo = pol.p->f_min_mhz;
	pol.dec.lim_hi = muldiv(pol.lr_max16, MHZ_PER_HZ, panel.dv_min_full * LR_SCALE);
}

/*
 * design:refusal-facts: the measured value of a refusal and the range the image takes, in
 * pol.dec (unit none and 0 where the reason has no value). gate() set the normalised input
 * before every reason that reads it.
 */
static void refusal_facts(uint8_t reason)
{
	pol.dec.reason = reason;
	pol.dec.unit = POLICY_UNIT_NONE;
	pol.dec.meas = 0u;
	pol.dec.lim_lo = 0u;
	pol.dec.lim_hi = 0u;
	switch (reason) {
	case POLICY_REASON_HS_COUNTER:
		pol.dec.unit = POLICY_UNIT_HZ;
		/* whole Hz cut down, as the gate compares: never a shown value equal to the floor
		 */
		pol.dec.meas = div32(pol.ihf16, LR_SCALE);
		pol.dec.lim_lo = POLICY_IN_LINE_RATE_MIN_HZ;
		break;
	case POLICY_REASON_VS_COUNTER:
		pol.dec.unit = POLICY_UNIT_LINES;
		pol.dec.meas = pol.in.v_total;
		pol.dec.lim_hi = POLICY_IN_VTOTAL_MAX;
		break;
	case POLICY_REASON_HT_COUNTER:
		pol.dec.unit = POLICY_UNIT_PX;
		pol.dec.meas = pol.in.h_total;
		pol.dec.lim_hi = POLICY_IN_HTOTAL_MAX;
		if (pol.in.pixel_khz > POLICY_IN_WIDE_PATH_KHZ)
			pol.dec.lim_hi = POLICY_IN_HTOTAL_MAX_WIDE;
		break;
	case POLICY_REASON_CAPTURE:
		pol.dec.unit = POLICY_UNIT_PX;
		pol.dec.meas = pol.in.h_active;
		pol.dec.lim_hi = POLICY_IN_CAP_W_MAX;
		if (pol.in.h_active <= POLICY_IN_CAP_W_MAX) {
			pol.dec.unit = POLICY_UNIT_LINES;
			pol.dec.meas = pol.in.v_active;
			pol.dec.lim_hi = POLICY_IN_CAP_H_MAX;
		}
		break;
	case POLICY_REASON_NO_BLANK:
		facts_no_blank();
		break;
	case POLICY_REASON_MEAS_TIMEOUT:
		pol.dec.unit = POLICY_UNIT_MHZ;
		pol.dec.meas = pol.f_mhz;
		pol.dec.lim_lo = POLICY_IN_FRAME_RATE_MIN_MHZ;
		break;
	case POLICY_REASON_F_MIN:
	case POLICY_REASON_F_MAX:
	case POLICY_REASON_BAND:
		facts_frame_rate();
		break;
	default: /* POLICY_REASON_INTERLACE: the receiver publishes the field facts */
		break;
	}
}

/* the refusal of pol.dec into the caller's decision; the plan fields there stay as they were */
static uint8_t refuse(struct mode_decision XDATA *out)
{
	out->reason = pol.dec.reason;
	out->unit = pol.dec.unit;
	out->meas = pol.dec.meas;
	out->lim_lo = pol.dec.lim_lo;
	out->lim_hi = pol.dec.lim_hi;
	return E_POLICY;
}

/*
 * MP_ST_GATE: the input gate (a refusal ends the decision), the requested geometry, the Dt crop
 * and the first tier; false = refused (the facts in pol.dec)
 */
static bool gate_step(void)
{
	refusal_facts(gate());
	if (pol.dec.reason != POLICY_REASON_NONE)
		return false;
	request(pol.asked);
	pol.crop_dt = crop_dt();
	pol.have_best = false;
	prof_load(POLICY_TIER_VERIFIED);
	pol.crop = 0u;
	pol.st = MP_ST_CROP;
	return true;
}

#if SILMA_FRAMEMEM
/*
 * An input faster than the panel, shown out of the frame memory at a rate of the panel's own
 * (spec/board/rtd2556t_97.md "Frame memory"). Only what the line buffer cannot show comes here, so
 * no other plan changes
 */
#define OWN_RATE_HZ 60u    /* frames a second the panel makes */
#define OWN_F_MAX   76000u /* mHz, the 75 Hz modes and their tolerance */
/* the 70 Hz modes of VGA, 350 and 400 lines, were made for the whole 4:3 screen */
#define OWN_VGA_LINES 400u
/*
 * display lines from the V sync to the panel's first line with a window lower
 * than the panel (6 and ip/scaler/scaler.h SCALER_STORE_LOWER), less 20 for the start of an input
 * frame
 */
#define OWN_ROOM_LINES 110u

/*
 * can the window that is asked for be read without meeting the writing? Reading that takes
 * longer than the input always can, the write guard sees to that. A lower window is read faster:
 * the input has to be ahead by the difference when the reading starts, and the guard knows of a
 * display frame only from its V sync on, so there have to be that many display lines above the
 * window. 0: no, OWN_TIME_SLOW: it takes longer than the input, OWN_TIME_FAST: faster, with room
 * enough
 */
#define OWN_TIME_SLOW 1u
#define OWN_TIME_FAST 2u
static uint8_t own_rate_time(void)
{
	/* the scaler takes lines away before the memory: nobody has looked at that */
	if (pol.req_ch > pol.req_h)
		return 0u;
	/* picture lines the display reads in a second, x LR_SCALE as those of the input */
	calc.band_x = muldiv_lines(calc.lr16, pol.req_ch, pol.req_h);
	if (calc.band_x <= pol.ihf16)
		return OWN_TIME_SLOW;
	calc.band_x = muldiv(calc.band_x - pol.ihf16, pol.req_h, pol.ihf16);
	return calc.band_x <= (uint32_t)(pol.ph - pol.req_h) / HALVES + OWN_ROOM_LINES ?
		       OWN_TIME_FAST :
		       0u;
}

/* the panel's highest line rate and the V total that makes OWN_RATE_HZ of it: 0 = not this panel */
static uint8_t own_rate_lines(void)
{
	prof_load(POLICY_TIER_VERIFIED);
	pol.dec.dv = (uint16_t)div32(pol.lr_max16, OWN_RATE_HZ * LR_SCALE);
	if (pol.dec.dv < panel.dv_min_full)
		return 0u;
	calc.lr16 = mul32(pol.dec.dv, OWN_RATE_HZ * LR_SCALE);
	calc.band_x = muldiv(pol.dec.dv - pol.ph, US_PER_S * LR_SCALE, calc.lr16);
	return calc.band_x <= pol.p->vblank_us ? 1u : 0u;
}

/* nonzero: such a plan, its window and capture in pol.best (own_rate_finish() does the rest) */
static uint8_t own_rate(void)
{
	if (pol.in.store == POLICY_STORE_NONE || pol.in.interlaced)
		return 0u;
	if (no_plan_reason() != POLICY_REASON_F_MAX || pol.f_mhz > OWN_F_MAX)
		return 0u;
	if (own_rate_lines() == 0u)
		return 0u;
	if (pol.vc <= OWN_VGA_LINES && pol.in.pic_aspect != POLICY_PIC_16_9 &&
	    own_rate_time() != OWN_TIME_SLOW) {
		pol.in.pic_aspect = POLICY_PIC_4_3;
		request(POLICY_ASPECT_AUTO);
	}
	/* a low window is read too fast (1:1, Integer): the largest one then, as Auto has it */
	if (own_rate_time() == 0u)
		request(POLICY_ASPECT_AUTO);
	if (own_rate_time() == 0u)
		return 0u;
	pol.best.w = pol.req_w;
	pol.best.h = pol.req_h;
	pol.best.cw = pol.req_cw;
	pol.best.ch = pol.req_ch;
	pol.best.tier = POLICY_TIER_VERIFIED;
	pol.best.loop_tier = POLICY_TIER_VERIFIED;
	return 1u;
}

/*
 * An input whose V blank is longer than the panel takes (a source with variable refresh that stays
 * at a low rate, design:vrr): the line buffer makes the panel's lines as long as the input's, so
 * only a smaller picture would fill the frame. Out of the memory the panel's lines last longer than
 * those of the input: the asked window whole, one display frame for each input frame.
 */
/* 8 MiB of 3 bytes a pixel */
#define STORE_PIXELS_MAX 2796202ul

/* the display lines of a frame at the input's rate whose blank lasts calc.band_x us (spent) */
static uint16_t own_lines_blank(void)
{
	/* mHz x us stays below 2^32; what is left of a second is the picture's */
	calc.band_x = mul32(pol.f_mhz, calc.band_x);
	calc.band_x = US_PER_S - div32(calc.band_x, MHZ_PER_HZ);
	return (uint16_t)div32(mul32(pol.ph, US_PER_S), calc.band_x);
}

/* calc.lr16 = their rate: a field is half a line longer than its V total (finish_field()) */
static void own_lines_rate(void)
{
	if (POLICY_BOB && pol.in.interlaced)
		calc.lr16 = muldiv_lines(pol.ihf16, HALVES * pol.dec.dv, HALVES * pol.ivt + 1u);
	else
		calc.lr16 = muldiv_lines(pol.ihf16, pol.dec.dv, pol.ivt);
}

/*
 * the display lines of such a plan and their rate. Their blank is half the longest one the panel
 * takes, so the source may go up and down by as much. Bars have the fewest lines: the slower the
 * panel's lines, the more columns the memory is fast enough for, and the sooner the picture can
 * start. A source with variable refresh that is slow just now gets as many as leave the fewest at
 * OWN_RATE_HZ, when the panel takes that blank; 0 = not this panel
 */
static uint8_t own_lines_totals(void)
{
	prof_load(POLICY_TIER_VERIFIED);
	calc.band_x = panel.follow_vblank_us / HALVES;
	pol.dec.dv = own_lines_blank();
	if (pol.dec.own_rate == POLICY_OWN_BARS) {
		calc.band_x = panel.follow_vblank_us;
		calc.lr16 = own_lines_blank();
		calc.band_x = panel.dv_min_win;
		if ((pol.in.store & POLICY_STORE_VARY) == 0u)
			calc.lr16 = calc.band_x + 1u;
		else if (pol.f_mhz < OWN_RATE_HZ * MHZ_PER_HZ)
			calc.band_x = muldiv(calc.band_x, OWN_RATE_HZ * MHZ_PER_HZ, pol.f_mhz);
		if (calc.band_x < calc.lr16)
			pol.dec.dv = (uint16_t)calc.band_x;
	}
	own_lines_rate();
	if (calc.lr16 > pol.lr_max16) {
		pol.dec.dv = (uint16_t)muldiv(pol.lr_max16, pol.ivt, pol.ihf16);
		own_lines_rate();
	}
	return pol.dec.dv >= panel.dv_min_full && pick_dh(calc.lr16) != 0u ? 1u : 0u;
}

/*
 * nonzero: the best plan of the line buffer changes the shape of the picture, and the window asked
 * for has it: a 16:9 picture with a short V blank has no time for the panel's bars above and
 * below. Out of the memory the picture is read faster than it comes in, so it has
 */
static uint8_t shape_lost(void)
{
	if (!pol.have_best || pol.full || pol.fb_style != STYLE_SQUEEZE ||
	    pol.best.grade < GRADE_RESHAPED)
		return 0u;
	/* a whole factor or 1:1 that is wider than the panel was cut: not the shape either */
	calc.dar_w_ph = mul32(calc.dar_w, pol.req_h);
	calc.dar_h_pw = mul32(calc.dar_h, pol.req_w + STEP_EVEN);
	return calc.dar_w_ph <= calc.dar_h_pw ? 1u : 0u;
}

/*
 * The memory shows two fields put together as well, and both ways have to scale up: a window with
 * no more lines than both fields (1:1, Integer) becomes the largest one, as Auto has it. True: that
 * one is too low too
 */
static bool fields_too_low(void)
{
	if (!POLICY_BOB || !pol.in.interlaced)
		return false;
	if (pol.req_h <= HALVES * pol.req_ch)
		request(POLICY_ASPECT_AUTO);
	return pol.req_h <= HALVES * pol.req_ch;
}

/*
 * POLICY_OWN_LINES or POLICY_OWN_BARS = such a plan, its window and capture in pol.best;
 * zero = none
 */
static uint8_t own_lines(void)
{
	if (pol.in.store == POLICY_STORE_NONE) {
		pol.dec.meas = shape_lost();
		return 0u;
	}
	if (pol.in.store == POLICY_STORE_FLAT && pol.req_h < pol.ph)
		return 0u;
	prof_load(POLICY_TIER_NOMINAL);
	pol.band_ch = pol.req_ch;
	pol.lb_h = pol.req_h;
	if (pol.f_mhz < pol.p->f_min_mhz)
		return 0u;
	pol.dec.own_rate = POLICY_OWN_LINES;
	if (!blank_too_long()) {
		if (shape_lost() == 0u)
			return 0u;
		pol.dec.own_rate = POLICY_OWN_BARS;
		if (fields_too_low())
			return 0u;
	} else if (pol.in.interlaced || pol.req_ch > pol.req_h ||
		   ((pol.in.store & POLICY_STORE_TURN) != 0u && pol.req_h < pol.ph)) {
		/*
		 * lines are taken away, and fields come here, for bars only; a turned picture with
		 * a long V blank has its own in the line buffer's plan
		 */
		return 0u;
	}
	if (own_lines_totals() == 0u)
		return 0u;
	/*
	 * every pixel or none: the picture of the line buffer is smaller, but not narrowed. What
	 * the window has no room for is taken away before the memory
	 */
	calc.band_x = mul32(pol.req_cw < pol.req_w ? pol.req_cw : pol.req_w,
			    pol.req_ch < pol.req_h ? pol.req_ch : pol.req_h);
	if (calc.band_x > STORE_PIXELS_MAX)
		return 0u;
	calc.band_x = muldiv_lines(calc.lr16, pol.req_ch, pol.req_h) + pol.ihf16;
	if (pol.dec.own_rate == POLICY_OWN_LINES &&
	    mul32(calc.band_x / LR_SCALE, pol.req_cw) > POLICY_OWN_PIXELS_S)
		return 0u;
	pol.best.w = pol.req_w;
	pol.best.h = pol.req_h;
	pol.best.cw = pol.req_cw;
	pol.best.ch = pol.req_ch;
	pol.best.tier = POLICY_TIER_VERIFIED;
	pol.best.loop_tier = POLICY_TIER_VERIFIED;
	pol.have_best = true;
	return pol.dec.own_rate;
}

/* behind finish(): the display totals, the clock and the stored columns of the panel's own rate */
static void own_rate_finish(void)
{
	if (pol.dec.own_rate != 0u) {
		(void)own_lines_totals();
		pol.dec.dh = pick_dh(calc.lr16);
		pol.dec.dclk_khz = muldiv(calc.lr16, pol.dec.dh, LR_KHZ_SCALE);
		pol.dec.lr_hz = (calc.lr16 + LR_SCALE / HALVES) / LR_SCALE;
		return;
	}
	if (pol.have_best)
		return;
	(void)own_rate_lines();
	/* lines a second, written and read */
	calc.band_x = muldiv_lines(calc.lr16, pol.best.ch, pol.best.h) + pol.ihf16;
	calc.band_x = div32(POLICY_OWN_PIXELS_S / POLICY_OWN_COLUMNS * LR_SCALE, calc.band_x);
	pol.dec.own_rate = POLICY_OWN_ALL;
	if (mul32(calc.band_x, POLICY_OWN_COLUMNS) < pol.best.cw && calc.band_x < POLICY_OWN_ALL)
		pol.dec.own_rate = (uint8_t)calc.band_x;
	pol.dec.dh = pick_dh(calc.lr16);
	pol.dec.dclk_khz = muldiv(calc.lr16, pol.dec.dh, LR_KHZ_SCALE);
	pol.dec.lr_hz = calc.lr16 / LR_SCALE;
	pol.dec.dt_x256 = POLICY_DT_BYPASS_X256; /* no input frame to keep a distance to */
}

/* the refusal's facts are those of the last tier of the search */
#define own_rate_none()   (own_rate() == 0u && (prof_load(POLICY_TIER_NOMINAL), true))
#define own_lines_start() (pol.dec.own_rate = own_lines())
#else
#define own_lines_start() ((void)0)
#define own_rate_none()   true
#define own_rate_finish() ((void)0)
#endif

/* MP_ST_END: the plan of the best candidate into @out, or the refusal */
static uint8_t end_step(struct mode_decision XDATA *out)
{
	own_lines_start();
	if (!pol.have_best && own_rate_none()) {
		refusal_facts(no_plan_reason());
		return refuse(out);
	}
	/*
	 * bob needs the V scale-up: its compensation moves the second field by half a line of the
	 * scale-up (spec/video/interlace.md B2); a field shown 1:1 or scaled down would step a line
	 * between fields
	 */
	if (pol.in.interlaced && pol.best.h <= pol.best.ch) {
		refusal_facts(POLICY_REASON_INTERLACE);
		return refuse(out);
	}
	finish();
	own_rate_finish();
	xdata_copy((uint8_t XDATA *)out, (const uint8_t XDATA *)&pol.dec, sizeof(pol.dec));
	return E_OK;
}

/* one step of the decision in the arena: POLICY_MORE, or its end (E_OK, E_POLICY) */
static uint8_t mp_step(struct mode_decision XDATA *out)
{
	for (;;) {
		switch (pol.st) {
		case MP_ST_DONE:
			return E_ORDER;
		case MP_ST_GATE:
			if (gate_step())
				return POLICY_MORE;
			pol.st = MP_ST_DONE;
			return refuse(out);
		case MP_ST_CROP:
			crop_step();
			if (pol.st != MP_ST_END)
				return POLICY_MORE;
			break;
		case MP_ST_CAND:
			if (cand_next())
				return POLICY_MORE;
			pol.st = MP_ST_CROP;
			break;
		case MP_ST_END:
			pol.st = MP_ST_DONE;
			return end_step(out);
		default: /* the band edges, then its candidate heights */
			if (!band_step())
				break;
			if (pol.st == MP_ST_CAND)
				cand_heights();
			return POLICY_MORE;
		}
	}
}

/*
 * sum of the decision's values (pol) after its last step: another arena user, or another decision,
 * changes them between two steps (lib/work_arena.h)
 */
static uint16_t XDATA mp_sum;

/* byte sum and sum of byte sums of pol (any one changed byte changes it) */
static uint16_t pol_sum(void)
{
	const uint8_t XDATA *p = (const uint8_t XDATA *)&pol;
	uint16_t n = sizeof(pol);

	calc.ps_a = 0u;
	calc.ps_b = 0u;
	do {
		calc.ps_a += *p++;
		calc.ps_b += calc.ps_a;
	} while (--n);
	return (uint16_t)((uint16_t)calc.ps_a << BYTE_BITS | calc.ps_b);
}

/**
 * mode_policy_start() - begin the line-buffer plan of a measured input, decided in steps
 * @in: measured input timing (copied)
 * @aspect: POLICY_ASPECT_* (design:aspect); an unknown id is planned as Full
 * @pan: panel geometry of the panel profile (copied)
 *
 * The decision lives in the work arena from here to the mode_policy_step() that ends it
 * (lib/work_arena.h); a later start, mode_policy_decide() or another arena user in between makes
 * the next step refuse (E_ORDER).
 *
 * Context: main.
 */
void mode_policy_start(const struct policy_in XDATA *in, uint8_t aspect,
		       const struct policy_panel XDATA *pan) BANKED
{
	xdata_copy((uint8_t XDATA *)&pol.in, (const uint8_t XDATA *)in, sizeof(pol.in));
	pol.pw = pan->width;
	pol.ph = pan->height;
	pol.pvs = pan->dv_start;
	pol.pw16 = (uint32_t)pol.pw * LR_SCALE;
	pol.keep_max16 = pol.pw16 + POLICY_KEEP_W_SLACK * LR_SCALE;
	pol.squeeze_max16 = pol.pw16 - POLICY_SQUEEZE_GAP * LR_SCALE;
	pol.dt_disp_lines = (uint32_t)pol.ph + pol.pvs + panel.fp_min - POLICY_DT_DV_SLACK;
	pol.asked = aspect;
	pol.st = MP_ST_GATE;
	mp_sum = pol_sum();
}

/**
 * mode_policy_step() - the next step of the decision of mode_policy_start()
 * @out: the decision at its end; on a refusal only @out->reason and the refusal facts
 *       (@out->unit, meas, lim_lo, lim_hi: design:refusal-facts) are written
 *
 * One step is at most one unit of the search (design:mode-policy cost): call it once per pass
 * until it ends.
 *
 * Context: main.
 * Return: POLICY_MORE (call again), E_OK with the plan in @out, E_POLICY with @out->reason =
 * POLICY_REASON_*, or E_ORDER when the decision ended or its values changed since the last step
 * (start again).
 */
uint8_t mode_policy_step(struct mode_decision XDATA *out) BANKED
{
	uint8_t err;

	if (pol_sum() != mp_sum)
		return E_ORDER;
	err = mp_step(out);
	if (err == POLICY_MORE)
		mp_sum = pol_sum();
	return err;
}

/**
 * mode_policy_decide() - choose the line-buffer plan of a measured input in one call
 * @in: measured input timing
 * @aspect: POLICY_ASPECT_* (design:aspect); an unknown id is planned as Full
 * @pan: panel geometry of the panel profile
 * @out: the decision; on a refusal only @out->reason and the refusal facts (@out->unit, meas,
 *       lim_lo, lim_hi: design:refusal-facts) are written
 *
 * Every step of mode_policy_start() / mode_policy_step() in one call (the same decision).
 *
 * Context: main, once per new input timing (bounded loops, no wait).
 * Return: E_OK with the plan in @out, or E_POLICY with @out->reason = POLICY_REASON_*.
 */
uint8_t mode_policy_decide(const struct policy_in XDATA *in, uint8_t aspect,
			   const struct policy_panel XDATA *pan,
			   struct mode_decision XDATA *out) BANKED
{
	uint8_t err;

	mode_policy_start(in, aspect, pan);
	do
		err = mp_step(out);
	while (err == POLICY_MORE);
	return err;
}
