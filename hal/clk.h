/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef SILMA_HAL_CLK_H
#define SILMA_HAL_CLK_H

#include "port/compiler.h"
#include "chip/chip.h"

/*
 * Timer2 reload per clock profile, formula t2_reload (spec/seq/timer2.tsv,
 * spec/seq/clock_run.tsv): one 1 ms tick = round(f_kHz / 12) machine cycles, reload = 0xFFFF
 * - cycles. XTAL: 14318 kHz -> 1193 -> 0xFB56; RUN: M2PLL / 4 = 87697 kHz -> 7308 -> 0xE373 (period
 * 7309 counts = 1.00012 ms).
 */
#define T2_CLKS_PER_CYCLE 12UL /* 8051 timer counts machine cycles of 12 clocks (XTAL reload) */
#define T2_RELOAD_FOR_KHZ(khz) \
	((uint16_t)(0xFFFFUL - ((khz) + T2_CLKS_PER_CYCLE / 2UL) / T2_CLKS_PER_CYCLE))
#define T2_RELOAD_XTAL    T2_RELOAD_FOR_KHZ(CHIP_XTAL_KHZ)
#define T2_RELOAD_RUN     T2_RELOAD_FOR_KHZ(CHIP_MCU_RUN_KHZ)
#define T2_PERIOD(reload) ((uint16_t)(0u - (uint16_t)(reload)))

#define CLK_PROFILE_XTAL 0u
#define CLK_PROFILE_RUN  1u

/**
 * clk_xtal_init() - set the MCU clock and flash read mode for the crystal (phase 01)
 *
 * Context: called by crt0 before the RAM clears: no RAM, no stack beyond the call.
 */
void clk_xtal_init(void);

/**
 * timer2_start() - start the 1 ms kernel tick on Timer2 and enable interrupts (phase 03)
 *
 * Context: boot, main context, before the first kernel event.
 */
void timer2_start(void);

/* internal oscillator trim (phase 07), hal/clk.c: the service orders the steps and waits */
void clk_iosc_on(void);
void clk_iosc_auto_start(void);
bool clk_iosc_trim_done(void);
void clk_iosc_refine_begin(void);
bool clk_iosc_refine_next(bool valid);
uint8_t clk_iosc_finish(void);
/* count of the winning refinement measurement, 0 = none was plausible (hal/clk.c) */
extern uint16_t XDATA clk_iosc_count;

/*
 * M2PLL start (phase 08), hal/clk_pll.c, linked only with SILMA_CLK_RUN=1 (default). The
 * crystal-only build (SILMA_CLK_RUN=0) gets no-op hooks: clk_pll_start() false = no PLL, the
 * service finishes on the crystal. The RUN build always starts the PLL: clk_pll_start() runs
 * clk_pll_on() and is true.
 */
#ifndef SILMA_CLK_RUN
#define SILMA_CLK_RUN 1
#endif
#if SILMA_CLK_RUN
void clk_pll_on(void);
void clk_pll_wd_pulse(void);
bool clk_pll_run(void);
void clk_pll_stop(void);   /* power saving, builds without the DP input */
bool clk_pll_resume(void); /* its way back */
/**
 * clk_pll_start() - start the M2PLL (spec/seq/clock_run.tsv steps 2-7)
 *
 * Context: phase 08, main context; the caller waits >= 150 us, then clk_pll_wd_pulse().
 * Return: true: the PLL was started (always in the RUN build).
 */
inline bool clk_pll_start(void)
{
	clk_pll_on();
	return true;
}
#else
/* crystal-only build: no PLL; the service finishes on the crystal */
inline bool clk_pll_start(void)
{
	return false;
}

/**
 * clk_pll_wd_pulse() - crystal-only build: no M2PLL watchdog pulse (no-op)
 *
 * Context: phase 08, main context.
 */
inline void clk_pll_wd_pulse(void)
{
}

/**
 * clk_pll_run() - crystal-only build: the MCU stays on the crystal
 *
 * Return: false (no PLL).
 * Context: main context.
 */
inline bool clk_pll_run(void)
{
	return false;
}
#endif

#endif /* SILMA_HAL_CLK_H */
