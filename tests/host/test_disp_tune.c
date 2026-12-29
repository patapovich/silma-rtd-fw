// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/disp_tune: counts made the way the emulator's region counters make them
 * (measure clocks over (lines - 1) x H total + width at the pixel clock / display clock), the step
 * count checked against the same formula in doubles. Modes: N30 bench timing (2048 x 1536 at 30
 * Hz, H total 2128, V total 1545, 98.6328 MHz, DH 2348, the emulator's N30 code after the pixel
 * clock fix, spec/open_facts.md OF-M1B-FINETUNE), a 1:1 1080p60 timing and a scaled 720p plan.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "lib/disp_tune.h"
#include "chip/chip.h"
#include "tests/host/expect.h"

#define MCLK_KHZ      14318.0 /* crystal measure clock (any clock: the counts are a ratio) */
#define PPM           1e6
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

struct mode {
	const char *name;
	double pix_khz;
	unsigned int ih, iv, iw, ivh; /* input H / V total, active width / height */
	unsigned int dh, dv, ww, wh;  /* display H / V total, window width / height */
	unsigned long code;
};

/*
 * the code of a mode: an N.F of the RL6492, or on a chip with CHIP_DPLL_STEPS (built a second time
 * as test_disp_tune_mn) 2^15 less the offset near its middle, as dpll_code() gives it
 */
#if CHIP_DPLL_STEPS
#define PLL_CODE(nf) (0x7860UL + 0u * (nf))
#else
#define PLL_CODE(nf) (nf)
#endif

static const struct mode modes[] = {
	{ "N30", 98632.8, 2128, 1545, 2048, 1536, 2348, 1545, 2048, 1536, PLL_CODE(0x1C67D84UL) },
	{ "1080p60", 148500.0, 2200, 1125, 1920, 1080, 2200, 1125, 1920, 1080,
	  PLL_CODE(0x1A00000UL) },
	{ "720p scaled", 74250.0, 1650, 750, 1280, 720, 2348, 1600, 2048, 1536,
	  PLL_CODE(0x1C00000UL) },
};

static double nf_of(const struct mode *m)
{
	return (double)m->code + (double)CHIP_DPLL_NF_BASE;
}

/* the display clock that makes one display frame one input frame less the short last line */
static double dclk_target(const struct mode *m)
{
	return ((double)m->dh * m->dv - DISP_TUNE_LAST_SHORT) * m->pix_khz /
	       ((double)m->ih * m->iv);
}

static void fill(struct disp_tune_in *in, const struct mode *m, double dclk_khz)
{
	double pi = (double)(m->ivh - 1u) * m->ih + m->iw;
	double pd = (double)(m->wh - 1u) * m->dh + m->ww;

	memset(in, 0, sizeof(*in));
	in->count_in = (uint32_t)lround(pi * MCLK_KHZ / m->pix_khz);
	in->count_disp = (uint32_t)lround(pd * MCLK_KHZ / dclk_khz);
	in->in_h_total = (uint16_t)m->ih;
	in->in_v_total = (uint16_t)m->iv;
	in->in_h_active = (uint16_t)m->iw;
	in->in_v_active = (uint16_t)m->ivh;
	in->dh_total = (uint16_t)m->dh;
	in->dv_total = (uint16_t)m->dv;
	in->win_w = (uint16_t)m->ww;
	in->win_h = (uint16_t)m->wh;
	in->code = m->code;
}

/* the formula of disp_tune_steps() in doubles, from the same integer counts */
static double ref_steps(const struct disp_tune_in *in, const struct mode *m)
{
	double fi = ((double)(m->ivh - 1u) + (double)m->iw / m->ih) / m->iv;
	double fd = ((double)(m->wh - 1u) + (double)m->ww / m->dh) /
		    ((double)m->dv - (double)DISP_TUNE_LAST_SHORT / m->dh);
	double ratio = (double)in->count_disp / in->count_in * fi / fd;

	return nf_of(m) * (ratio - 1.0);
}

/* clock errors in ppm of the display clock against the target */
static const double errs[] = { -980.0, -700.0, -300.0, -125.0, -1.0,  0.0,
			       1.0,    64.0,   110.0,  300.0,  700.0, 980.0 };

static void test_modes(void)
{
	unsigned int k, e;
	struct disp_tune_in in;
	int16_t steps;

	for (k = 0; k < ARRAY_SIZE(modes); k++) {
		const struct mode *m = &modes[k];

		for (e = 0; e < ARRAY_SIZE(errs); e++) {
			double dclk = dclk_target(m) * (1.0 + errs[e] / PPM);
			double want = nf_of(m) * (dclk_target(m) / dclk - 1.0);
			double ref;

			fill(&in, m, dclk);
			ref = ref_steps(&in, m);
			steps = 0x5A5A;
			EXPECT(disp_tune_steps(&in, &steps) == E_OK, "%s %+.0f ppm: E_OK", m->name,
			       errs[e]);
			/*
			 * integer math against the double formula: five floors of 1/2^24 of the
			 * ratio (four divisions, the product), the cut of N.F (1/4096 of the move)
			 * and the floor of the step count
			 */
			EXPECT(fabs(steps - ref) <=
				       1.0 + 5.0 * nf_of(m) / 16777216.0 + fabs(ref) / 4096.0,
			       "%s %+.0f ppm: steps %d, formula %.1f", m->name, errs[e], steps,
			       ref);
			/* against the true clock: half a count of each count, + 2 steps */
			EXPECT(fabs(steps - want) <=
				       2.0 + nf_of(m) * (0.5 / in.count_in + 0.5 / in.count_disp),
			       "%s %+.0f ppm: steps %d, true %.1f", m->name, errs[e], steps, want);
			/* a slow display clock (negative error) raises the code */
			if (errs[e] <= -100.0)
				EXPECT(steps > 0, "%s %+.0f ppm: steps %d > 0", m->name, errs[e],
				       steps);
			if (errs[e] >= 100.0)
				EXPECT(steps < 0, "%s %+.0f ppm: steps %d < 0", m->name, errs[e],
				       steps);
		}
	}
}

/*
 * N30: the plan clock of the emulator run (the 1:1 plan, last line not aimed) is moved by about
 * the short last line, 150 of 2348 x 1545 clocks = 41.3 ppm down
 */
static void test_n30_plan(void)
{
	const struct mode *m = &modes[0];
	double dclk = (double)m->dh * m->pix_khz / m->ih;
	struct disp_tune_in in;
	int16_t steps = 0;
	double ppm;

	fill(&in, m, dclk);
	EXPECT(disp_tune_steps(&in, &steps) == E_OK, "N30 plan clock: E_OK");
	ppm = steps / nf_of(m) * 1e6;
	if (CHIP_DPLL_STEPS) /* the nearest step to -41.3 ppm: one of 32.4 ppm */
		EXPECT(steps == -1, "N30 plan clock: %d steps, want -1", steps);
	else
		EXPECT(ppm < -38.0 && ppm > -45.0, "N30 plan clock: %.1f ppm, want about -41.3",
		       ppm);
}

/*
 * images with bob: 1080i60, whose field lasts 562.5 lines (spec/video/interlace.md B6): at the
 * clock that makes the display frame that long less the short last line nothing is to be done;
 * reckoned with 562 lines it would be some 890 ppm off
 */
static void test_field(void)
{
#if POLICY_BOB
	static const struct mode m = { "1080i60",
				       74250.0,
				       2200,
				       562,
				       1920,
				       540,
				       2160,
				       1600,
				       2048,
				       1536,
				       PLL_CODE(0x1C00000UL) };
	struct disp_tune_in in;
	int16_t steps = 0x5A5A;

	fill(&in, &m, dclk_target(&m) * 562.0 / 562.5);
	EXPECT(disp_tune_steps(&in, &steps) == E_OK && fabs(steps / nf_of(&m) * PPM) > 800.0,
	       "a field as a whole frame: far off");
	in.in_half = 1u;
	EXPECT(disp_tune_steps(&in, &steps) == E_OK, "a field: E_OK");
	EXPECT(fabs(steps / nf_of(&m) * PPM) < (CHIP_DPLL_STEPS ? 17.0 : 2.0),
	       "a field at its clock: %d steps", steps);
#endif
}

static void test_refusals(void)
{
	const struct mode *m = &modes[0];
	struct disp_tune_in in;
	int16_t steps;

	/* beyond DISP_TUNE_MAX_PPM: no trim, steps untouched */
	fill(&in, m, dclk_target(m) * (1.0 - 1300.0 / PPM));
	steps = 0x5A5A;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS && steps == 0x5A5A, "-1300 ppm refused");
	fill(&in, m, dclk_target(m) * (1.0 + 1300.0 / PPM));
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS && steps == 0x5A5A, "+1300 ppm refused");
	/* a display count of other units (half the input count, the pairs) */
	fill(&in, m, dclk_target(m));
	in.count_disp /= 2u;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "half display count refused");
	fill(&in, m, dclk_target(m));
	in.count_disp = in.count_in * 2u;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "double display count refused");
	fill(&in, m, dclk_target(m));
	in.count_in = 0u;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "no input count refused");
	fill(&in, m, dclk_target(m));
	in.count_disp = 0u;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "no display count refused");
	fill(&in, m, dclk_target(m));
	in.count_in = 0x1000000UL;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "count above 24 bits refused");
	fill(&in, m, dclk_target(m));
	in.in_v_total = 4096u;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "V total 4096 refused");
	fill(&in, m, dclk_target(m));
	in.dh_total = DISP_TUNE_LAST_SHORT;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "DH total at the short line refused");
	fill(&in, m, dclk_target(m));
	in.in_v_active = in.in_v_total + 1u;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "active above total refused");
	fill(&in, m, dclk_target(m));
	in.win_h = 0u;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "window height 0 refused");
	fill(&in, m, dclk_target(m));
	in.in_v_total = 0u;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "input V total 0 refused");
	fill(&in, m, dclk_target(m));
	in.dv_total = 0u;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "display V total 0 refused");
	/* far above its total: the fraction would wrap the long division, not just reach one */
	fill(&in, m, dclk_target(m));
	in.in_v_total = 10u;
	in.in_v_active = 4000u;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "input active 400 x total refused");
	fill(&in, m, dclk_target(m));
	in.dv_total = 10u;
	in.win_h = 4000u;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "window 400 x DV total refused");
	fill(&in, m, dclk_target(m));
	in.win_w = in.dh_total + 1u;
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "window wider than DH total refused");
	fill(&in, m, dclk_target(m));
	in.code = (1UL << 29) - CHIP_DPLL_NF_BASE; /* N.F = 2^29, one above the bound */
	EXPECT(disp_tune_steps(&in, &steps) == E_MEAS, "code above the N.F bound refused");
	EXPECT(steps == 0x5A5A, "steps untouched by every refusal");
	/* the largest count is taken (equal counts: only the frame shares move the code) */
	fill(&in, m, dclk_target(m));
	in.count_in = 0xFFFFFFUL;
	in.count_disp = 0xFFFFFFUL;
	EXPECT(disp_tune_steps(&in, &steps) == E_OK, "count 0xFFFFFF taken");
}

int main(void)
{
	test_modes();
	test_n30_plan();
	test_refusals();
	test_field();
	return expect_summary("test_disp_tune");
}
