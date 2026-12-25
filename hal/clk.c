// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * MCU clock profiles and the Timer2 tick (spec/seq/clock_xtal.tsv,
 * spec/seq/timer2.tsv, spec/seq/clock_run.tsv).
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/clk.h"

/* a first image keeps the read mode of the reset, which is enough at the crystal (spec/first.md) */
#ifdef SILMA_FIRST
#define CODE_FETCH_FAST 0
#else
#define CODE_FETCH_FAST 1
#endif

/* Switch the MCU to the crystal profile, see spec/seq/clock_xtal.tsv */
void clk_xtal_init(void)
{
	/* flash divider 2 = 1, DDC RAM default places, watchdog enable 3 kept */
	reg_wr_byte(CLK_FLASH_CFG, CLK_FLASH_CFG_WDT_EN_3_ON | CLK_FLASH_CFG_FLASH_CLK_DIV2_BY1);
	/* crystal, first divider 1, pin read-back on */
	reg_wr_byte(CLK_MCU_SRC, CLK_MCU_SRC_PORT_PIN_REG_ON | CLK_MCU_SRC_FLASH_CLK_DIV_BY1 |
					 CLK_MCU_SRC_MCU_CLK_SEL_XTAL);
	/* MCU divider 1, timers run during flash waits */
	reg_wr(MCU_CLK_CTRL_REG, MCU_CLK_CTRL_PERI_NON_STOP_ON | MCU_CLK_CTRL_MCU_CLK_DIV_DIV1);
	reg_wr_byte(MCU_CACHE_CFG, MCU_CACHE_CFG_CACHE_RESET_ON); /* cache reset on */
	/* cache reset off, common page off, full size */
	reg_wr_byte(MCU_CACHE_CFG, REG_FIELDS_OFF);
	reg_wr_byte(MCU_CACHE_EN, MCU_CACHE_EN_CACHE_EN_ON);
	if (CODE_FETCH_FAST) {
		/* code fetch fast read */
		reg_wr_byte(MCU_FLASH_READ, MCU_FLASH_READ_READ_MODE_FAST);
		/* fast read, SO latched on the falling edge */
		reg_wr_byte(MCU_FLASH_READ,
			    MCU_FLASH_READ_READ_MODE_FAST | MCU_FLASH_READ_LATCH_SO_FALLING);
	}
	CKCON = 0x00u; /* timers /12, MOVX 2 cycles */
}

/* Start the 1 ms tick on the crystal clock, see spec/seq/timer2.tsv */
void timer2_start(void)
{
	T2CON = 0x00u;             /* stop, flags clear */
	TCON = 0x00u;              /* Timer0/1 stopped, INT0/INT1 level triggered */
	TMOD = 0x11u;              /* Timer0/1 16-bit mode, not started */
	IP = 0x20u;                /* Timer2 high priority */
	EIP = 0x01u;               /* INT2 (watchdog warning) high priority */
	TL2 = LO8(T2_RELOAD_XTAL); /* first period */
	TH2 = HI8(T2_RELOAD_XTAL);
	RCAP2L = LO8(T2_RELOAD_XTAL); /* reload */
	RCAP2H = HI8(T2_RELOAD_XTAL);
	T2CON = 0x04u;                         /* run, auto-reload */
	IE = SFR_IE_EA_MASK | SFR_IE_ET2_MASK; /* EA + Timer2 */
}

#ifndef SILMA_FIRST /* a first image stays on the crystal (spec/first.md) */
/* ---- internal oscillator trim, spec/seq/iosc_trim.tsv */

/*
 * TARGET_T28M: the 12-bit trim target 0x7A4 = 28.0 MHz in 1000 crystal cycles; the high
 * part sits above the full width of the low byte
 */
#define IOSC_TARGET                                                             \
	((CLK_IOSC_CNT_H_TARGET_H_T28M << CLK_IOSC_TRIM_CTRL1_TARGET_L_WIDTH) | \
	 CLK_IOSC_TRIM_CTRL1_TARGET_L_T28M)
/* the oscillator divider 1; the RL6432 has none (reserved bits, 0 at reset) */
#ifdef CLK_IOSC_TRIM_CTRL0_DIV_MASK
#define IOSC_DIV_MASK CLK_IOSC_TRIM_CTRL0_DIV_MASK
#define IOSC_DIV_1    CLK_IOSC_TRIM_CTRL0_DIV_DIV1
#else
#define IOSC_DIV_MASK 0u
#define IOSC_DIV_1    0u
#endif
/* largest step index: every fine and coarse bit set (from the field widths) */
#define IOSC_K_MAX                                                                        \
	((REG_FMAX(CLK_IOSC_EMB_CTRL_CODE_COARSE) << CLK_IOSC_EMB_CTRL_CODE_FINE_WIDTH) | \
	 REG_FMAX(CLK_IOSC_EMB_CTRL_CODE_FINE))
/* the manual code: both parts in one write (reg_upd: reg_fwr writes one field) */
#define TRIM_CODE_BITS (CLK_IOSC_EMB_CTRL_CODE_FINE_MASK | CLK_IOSC_EMB_CTRL_CODE_COARSE_MASK)
/*
 * a count outside target +-12.5 % is not a measurement (spec/seq/iosc_trim.tsv step
 * 20)
 */
#define IOSC_WINDOW 245u
/* best_err at the start: one above the window, so err < best_err alone keeps bad counts out */
#define BEST_ERR_NONE (IOSC_WINDOW + 1u)

uint16_t XDATA clk_iosc_count;

/*
 * refinement state (spec/seq/iosc_trim.tsv steps 15-20): step index tried now, last one, best
 * so far
 */
static uint8_t XDATA k_try;
static uint8_t XDATA k_last;
static uint8_t XDATA k_best;
static uint16_t XDATA best_err;

/*
 * Trim step index k = fine + coarse x (fine range), the order of spec/seq/iosc_trim.tsv step
 * 16; the manual code and the auto result both hold a fine and a coarse part (generated field
 * names). The one place that turns a step index into the register code.
 */
static uint8_t iosc_code(uint8_t k)
{
	return (uint8_t)(REG_VPUT(CLK_IOSC_EMB_CTRL_CODE_FINE, k) |
			 REG_VPLACE(CLK_IOSC_EMB_CTRL_CODE_COARSE,
				    k >> CLK_IOSC_EMB_CTRL_CODE_FINE_WIDTH));
}

/* set the manual code of k_try, restart the trim, one measurement */
static void iosc_measure(void)
{
	reg_upd(CLK_IOSC_EMB_CTRL_REG, TRIM_CODE_BITS, iosc_code(k_try)); /* apply code k */
	/* restart: trim off */
	reg_fwr_name(CLK_IOSC_TRIM_CTRL0_TRIM_EN, CLK_IOSC_TRIM_CTRL0_TRIM_EN_OFF);
	/* restart: trim on */
	reg_fwr_name(CLK_IOSC_TRIM_CTRL0_TRIM_EN, CLK_IOSC_TRIM_CTRL0_TRIM_EN_START);
}

/**
 * clk_iosc_on() - switch the internal oscillator on, trim off
 * (spec/seq/iosc_trim.tsv steps 1-3)
 *
 * Context: phase 07, main context; the caller waits >= 2 ms for the oscillator start, then
 * calls clk_iosc_auto_start().
 */
void clk_iosc_on(void)
{
	/* trim off */
	reg_fwr_name(CLK_IOSC_TRIM_CTRL0_TRIM_EN, CLK_IOSC_TRIM_CTRL0_TRIM_EN_OFF);
	/* 28 MHz output */
	reg_fwr_name(CLK_IOSC_BGRES_EN_28M, CLK_IOSC_BGRES_EN_28M_ON);
	/* oscillator on */
	reg_fwr_name(CLK_IOSC_EMB_CTRL_EMB_EN, CLK_IOSC_EMB_CTRL_EMB_EN_ON);
}

/**
 * clk_iosc_auto_start() - start the hardware auto trim towards 28 MHz (spec/seq/iosc_trim.tsv
 * steps 5-10)
 *
 * Context: main context; the caller polls clk_iosc_trim_done() (the trim-done poll).
 */
void clk_iosc_auto_start(void)
{
	/* window 1000, settle 15x1024, step wait 4x1024, div 1 (4 fields: reg_upd) */
	reg_upd(CLK_IOSC_TRIM_CTRL0_REG,
		CLK_IOSC_TRIM_CTRL0_TRIM_RES_MASK | CLK_IOSC_TRIM_CTRL0_WCNT_1MS_MASK |
			CLK_IOSC_TRIM_CTRL0_WCNT_MASK | IOSC_DIV_MASK,
		CLK_IOSC_TRIM_CTRL0_TRIM_RES_WIN_1000 | CLK_IOSC_TRIM_CTRL0_WCNT_1MS_WAIT_15K |
			CLK_IOSC_TRIM_CTRL0_WCNT_WAIT_4K | IOSC_DIV_1);
	reg_wr(CLK_IOSC_TRIM_CTRL1_REG, CLK_IOSC_TRIM_CTRL1_TARGET_L_T28M);
	/* target bits 11:8: 1956 counts */
	reg_fwr_name(CLK_IOSC_CNT_H_TARGET_H, CLK_IOSC_CNT_H_TARGET_H_T28M);
	/* auto trim mode */
	reg_fwr_name(CLK_IOSC_TRIM_CTRL2_MANUAL, CLK_IOSC_TRIM_CTRL2_MANUAL_AUTO);
	/* temperature factor 3 */
	reg_fwr_name(CLK_IOSC_BGRES_BGRES, CLK_IOSC_BGRES_BGRES_FACTOR3);
	/* start */
	reg_fwr_name(CLK_IOSC_TRIM_CTRL0_TRIM_EN, CLK_IOSC_TRIM_CTRL0_TRIM_EN_START);
}

/**
 * clk_iosc_trim_done() - has the running auto trim or measurement finished
 * (spec/seq/iosc_trim.tsv steps 11, 19)
 *
 * Return: true when the trim engine reports done.
 */
bool clk_iosc_trim_done(void)
{
	return reg_ftest(CLK_IOSC_TRIM_CTRL0_TRIM_DONE) != 0u;
}

/**
 * clk_iosc_refine_begin() - take the auto trim result, start the refinement
 * (spec/seq/iosc_trim.tsv steps 12-18)
 *
 * Switches to the manual code, sets the refinement range C-1..C+1 around the auto result C
 * (clamped) and starts the first measurement. Until a plausible measurement wins, the best
 * step index is C itself.
 *
 * Context: main context, after clk_iosc_trim_done(); the caller polls clk_iosc_trim_done() again.
 */
void clk_iosc_refine_begin(void)
{
	uint8_t r = reg_rd(CLK_IOSC_TRIM_CTRL2_REG); /* fine bits 5:3, coarse bits 2:0 */

	k_best = (uint8_t)(REG_VGET(CLK_IOSC_TRIM_CTRL2_VC_RESULT, r) +
			   (uint8_t)(REG_VGET(CLK_IOSC_TRIM_CTRL2_MOS_RESULT, r)
				     << CLK_IOSC_EMB_CTRL_CODE_FINE_WIDTH));
	/* use the manual code */
	reg_fwr_name(CLK_IOSC_EMB_CTRL_OSC_AUTO, CLK_IOSC_EMB_CTRL_OSC_AUTO_MANUAL);
	/* manual trim mode */
	reg_fwr_name(CLK_IOSC_TRIM_CTRL2_MANUAL, CLK_IOSC_TRIM_CTRL2_MANUAL_ON);
	/* C-1..C+1, clamped */
	k_try = (k_best == 0u) ? 0u : (uint8_t)(k_best - 1u);
	k_last = (k_best >= IOSC_K_MAX) ? IOSC_K_MAX : (uint8_t)(k_best + 1u);
	best_err = BEST_ERR_NONE;
	clk_iosc_count = 0u;
	iosc_measure();
}

/**
 * clk_iosc_refine_next() - judge one measurement, start the next one (spec/seq/iosc_trim.tsv
 * steps 16-20)
 * @valid: the measurement finished (clk_iosc_trim_done() before the caller's timeout)
 *
 * A finished measurement's count (high part read first) wins when it lies inside the target window
 * and closer than the best so far; implausible counts (0, 0xFFF, a stuck counter) never win.
 *
 * Return: true when a next measurement started (poll again), false when the range is done.
 */
bool clk_iosc_refine_next(bool valid)
{
	uint16_t count;
	uint16_t err;
	uint8_t hi;

	if (valid) {
		hi = reg_rd(CLK_IOSC_CNT_H_REG); /* high part read first */
		count = U16(REG_VGET(CLK_IOSC_CNT_H_CNT_H, hi), reg_rd(CLK_IOSC_CNT_L_REG));
		err = (count >= IOSC_TARGET) ? (uint16_t)(count - IOSC_TARGET) :
					       (uint16_t)(IOSC_TARGET - count);
		if (err < best_err) { /* best_err <= BEST_ERR_NONE: inside the window */
			best_err = err;
			clk_iosc_count = count;
			k_best = k_try;
		}
	}
	if (k_try >= k_last)
		return false;
	k_try++;
	iosc_measure();
	return true;
}

/**
 * clk_iosc_finish() - set the best manual code (spec/seq/iosc_trim.tsv step 21)
 *
 * Return: the register code written.
 */
uint8_t clk_iosc_finish(void)
{
	uint8_t code = iosc_code(k_best);

	reg_upd(CLK_IOSC_EMB_CTRL_REG, TRIM_CODE_BITS, code); /* apply the best code */
	return code;
}
#endif
