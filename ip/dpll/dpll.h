/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Display PLL (the display clock DCLK). One variant per chip family: dpll_nf.c = N.F feedback code
 * (RL6492), dpll_mn.c = M / N divider and a downward offset (RL6432: a "code" is 32768 - offset, a
 * trim step one part in 32768, and dpll_sleep() leaves the clock on). Owner: svc_disp; the only
 * writer of the DTG_DPLL_* registers. Main context only.
 */
#ifndef SILMA_IP_DPLL_H
#define SILMA_IP_DPLL_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */
#include "chip_cfg.h"

/**
 * dpll_power() - power the DPLL down or up (boot only: never while the stream is on)
 * @on: false = crystal reference, regulator off, power down;
 *      true = analog settings of the panel profile, power on, regulator on, settle
 *
 * See seq/display_freerun.tsv steps 34-36 (down) and 37-42 (up).
 *
 * Context: main context; the caller holds the display clock gate (k_dclk_up = 0).
 */
void dpll_power(bool on) BANKED;

/**
 * dpll_set_khz_step() - set the DPLL to a display clock, applied in place, spread off
 * @khz: display clock in kHz
 *
 * INTERFACES L6 step. See seq/display_freerun.tsv steps 43-47 and
 * seq/dpll_plan.tsv steps 3-12: post divider and N.F code of the clock
 * (disp_dpll_nf), the analog fields that differ (post divider, charge pump, PI current from
 * disp_dpll_analog; in place, the DPLL stays powered), code bytes, apply, spread off. Before
 * a smaller post divider the code is applied alone, with a settle wait, so the clock is never above
 * the faster of the old and the new one on the way.
 * A chip with CHIP_DPLL_STEPS returns the waits between the steps: call again after that many ms,
 * with the same clock, until STEP_DONE. It starts its PLL anew, without a clock for some 40 ms,
 * unless dpll_in_place() is true.
 * Context: main context, after dpll_power(true).
 * Return: STEP_DONE, or STEP_FAIL (DPLL off or clock out of range; nothing written, the code of
 * dpll_code() and dpll_trim() unchanged).
 */
uint8_t dpll_set_khz_step(uint32_t khz) BANKED;

/**
 * dpll_in_place() - tell whether dpll_set_khz_step() can go to a clock without stopping it
 * @khz: display clock in kHz
 *
 * Only on a chip with CHIP_DPLL_STEPS. Context: main context, before the first step of the clock.
 * Return: true = the PLL runs and reaches the clock with its multiplier and divider of now.
 */
bool dpll_in_place(uint32_t khz) BANKED;

/**
 * dpll_trim() - move the N.F code by a number of steps, one apply
 *       (seq/dpll_plan.tsv steps 16-19)
 * @steps: code steps, signed (the fine tune moves up to 200 ppm of the code: beyond int8_t)
 *
 * Does nothing before a dpll_set_khz_step() STEP_DONE (also after dpll_power(false)) and when the
 * moved code would leave the register range (below 0 or above the top field).
 * Context: main context, after dpll_set_khz_step() returned STEP_DONE.
 */
void dpll_trim(int16_t steps) BANKED;

#if CHIP_SLEEP_DISPLAY
/**
 * dpll_again() - the clock of before once more, after the PLL lost its supply
 *
 * The same multiplier, divider and code, with what dpll_trim() made of it. The rest as after the
 * first dpll_set_khz_step(): call that one until STEP_DONE, its clock is not looked at.
 * Context: main context; the caller holds the display clock gate.
 * Return: ms until the next step; 0: no clock was set before
 */
uint8_t dpll_again(void) BANKED;
#endif

/**
 * dpll_sleep() - stop the display clock, keep its setting (seq/dpll_plan.tsv steps 20-22)
 *
 * dpll_is_on() is false until dpll_wake(); dpll_code() keeps the code.
 * Context: main context, after dpll_set_khz_step() returned STEP_DONE; the caller holds the
 * display clock gate (k_dclk_up = 0).
 */
void dpll_sleep(void) BANKED;

/**
 * dpll_wake() - the display clock of before dpll_sleep() again (seq/dpll_plan.tsv steps
 *               23-27): power on, settle, the same N.F code applied
 *
 * Context: main context; the caller holds the display clock gate.
 * Return: true = the clock runs; false = no clock was set since the power-on, nothing written.
 */
bool dpll_wake(void) BANKED;

/**
 * dpll_code() - N.F register code written last (the tune math, HR bytes)
 *
 * Context: main context.
 * Return: the code (N.F - CHIP_DPLL_NF_BASE); 0 before a dpll_set_khz_step() STEP_DONE and after
 * dpll_power(false).
 */
uint32_t dpll_code(void) BANKED;

/**
 * dpll_is_on() - tell whether the DPLL is powered (the check of
 * seq/backlight_on.tsv step 2)
 *
 * Context: main context.
 * Return: true when the DPLL power-down bit is clear.
 */
bool dpll_is_on(void) BANKED;

#endif /* SILMA_IP_DPLL_H */
