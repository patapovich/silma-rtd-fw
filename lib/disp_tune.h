/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Display clock fine tune from the two active-region counts (seq/dpll_plan.tsv steps 14-15,
 * design:display-path). Pure; code bank 1 (Makefile BANK1_SRCS once a caller links it): every
 * function is BANKED, main context only.
 */
#ifndef SILMA_LIB_DISP_TUNE_H
#define SILMA_LIB_DISP_TUNE_H

#include "port/compiler.h"
#include "lib/policy_limits.h" /* POLICY_BOB */
#include "lib/records.h"       /* bool, E_* */

/*
 * (seq/dpll_plan.tsv step 15): the display frame is aimed this many display clocks
 * short of one input frame, so the last display line of frame sync is DH total - this long: never
 * a whole line, never a few clocks (the target of the factory firmware's tune,
 *)
 */
#define DISP_TUNE_LAST_SHORT 150u
/*
 * the largest correction the tune applies, parts per million of the N.F value: 27.000 MHz
 * is read as 26.997 or, one detector count up, as 27.024 from one lock to the next (890 ppm,
 *), and int16_t steps end at some 1040 on the RL6492. A larger one means counts of
 * other units or regions than the plan assumes: no trim (the planned code stays)
 */
#define DISP_TUNE_MAX_PPM 1000u

/**
 * struct disp_tune_in - what one fine-tune pass reads
 * @count_in: input active-region count, measure clocks (24 bits)
 * @count_disp: display active-region count of the same frames, measure clocks (24 bits)
 * @in_h_total: input H total, pixels
 * @in_v_total: input V total, lines
 * @in_h_active: input active width, pixels
 * @in_v_active: input active height, lines
 * @dh_total: display H total, display clocks
 * @dv_total: display V total in frame sync, lines
 * @win_w: display active width, display clocks
 * @win_h: display active height, lines
 * @code: N.F register code now in the DPLL (N.F - CHIP_DPLL_NF_BASE)
 * @in_half: images with bob: 1 = the input frame is half a line longer than @in_v_total (a field)
 */
struct disp_tune_in {
	uint32_t count_in;
	uint32_t count_disp;
	uint16_t in_h_total;
	uint16_t in_v_total;
	uint16_t in_h_active;
	uint16_t in_v_active;
	uint16_t dh_total;
	uint16_t dv_total;
	uint16_t win_w;
	uint16_t win_h;
	uint32_t code;
#if POLICY_BOB
	uint8_t in_half;
#endif
};

/**
 * disp_tune_steps() - N.F code steps that make one display frame last one input frame less
 *                     DISP_TUNE_LAST_SHORT display clocks
 * @in: the counts of one pass and the geometry of the plan they were taken under
 * @steps: out, signed code steps for dpll_trim() (written only on E_OK)
 *
 * Each count spans its active region (lines - 1 whole lines + the active width) at its own clock,
 * so count_disp / count_in = (display region / DCLK) / (input region / pixel clock). The display
 * frame of the target lasts dv_total x dh_total - DISP_TUNE_LAST_SHORT display clocks per input
 * frame, so the clock is right when
 *   count_disp / count_in = (display region / display frame) / (input region / input frame)
 * and N.F_new = N.F x ratio of the two sides. At 1:1 the active fractions are equal but for the
 * last partial line and the short frame, so this is the factory form N.F x D / I with the last-line
 * retarget folded in (seq/dpll_plan.tsv steps 14-15); scaled plans need no other rule.
 *
 * Return: E_OK; E_MEAS when a count is 0 or above 24 bits, a size is 0, an active size is above
 * its total, a V total is above 4095, DH total is not above DISP_TUNE_LAST_SHORT, the code is
 * above 2^29 - CHIP_DPLL_NF_BASE - 1, an active fraction is not below one, the count ratio or the
 * fraction ratio is more than 1953 ppm from one, or the correction is above DISP_TUNE_MAX_PPM or
 * does not fit @steps.
 */
uint8_t disp_tune_steps(const struct disp_tune_in XDATA *in, int16_t XDATA *steps) BANKED;

#endif /* SILMA_LIB_DISP_TUNE_H */
