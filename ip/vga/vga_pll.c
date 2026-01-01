// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Sampling PLL of the analog input (seq/vga_pll.tsv, spec/vga/README.md "Sampling clock"): it
 * makes the clocks of a line from H sync. The numbers come from lib/vga_clk.c; two of them need the
 * delay unit the chip measures first. New clocks start from the PLL switched off, so no value has
 * to be handed over in step with the picture.
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/vga/vga.h"
#include "kernel/k.h"
#include "lib/vga_clk.h"

#define BIT_ON  1u
#define BIT_OFF 0u

/* belief: the M register counts from 3; N = 1 is a bypass, else N counts from 2 */
#define PLL_M_LESS 3u
#define PLL_N_LESS 2u
/* belief: the phase table and the way of phase 0 on, for every rate */
#define DIV_FIXED (VGA_PLL_DIV_H_TABLE_MASK | VGA_PLL_DIV_H_PHASE0_MASK)

/* the bytes of the loop's sum */
#define BYTE_BITS 8u /* (C type): bits of a byte (a shift made with moves) */
/* (C type): the same for the third and the fourth byte */
#define BYTE_2 (BYTE_BITS + BYTE_BITS)
#define BYTE_3 (BYTE_2 + BYTE_BITS)

/*
 * The lock bit keeps the answer of the clock before while the PLL is off and up to 0.6 ms behind
 * the new start. ms on the timer until the bit counts; a real lock takes
 * more
 */
#define LOCK_OLD_MS 3u

static struct {
	struct vga_clk c;
	bool on;       /* the delay unit is known and the PLL has its power */
	uint16_t t_on; /* when it got it */
	uint16_t want; /* clocks of a line of a move that waits for the loop's sum, else 0 */
} XDATA pll;

/**
 * vga_pll_start() - the numbers of a clock into the PLL, off so far
 * @hf: line rate in 100 Hz
 * @h_total: clocks of a line
 *
 * The measure of the delay unit starts too; vga_pll_step() goes on from there.
 * Context: main.
 */
void vga_pll_start(uint16_t hf, uint16_t h_total)
{
	uint8_t v;

	pll.on = false;
	pll.c.hf = hf;
	pll.c.h_total = h_total;
	vga_clk_div(&pll.c);
	vga_seq(VGA_SEQ_PLL_BASE);
	reg_fwr_rt(VGA_PLL_LOCK_LIMIT, pll.c.lock);
	h_total--; /* the divider counts from 0 */
	v = DIV_FIXED | reg_fval_rt(VGA_PLL_DIV_H_DIV, REG_VFROM(h_total, VGA_PLL_DIV_L_DIV_WIDTH));
	if (pll.c.slow)
		v |= VGA_PLL_DIV_H_HALF_MASK;
	reg_wr(VGA_PLL_DIV_H_REG, v);
	reg_wr(VGA_PLL_DIV_L_REG, (uint8_t)h_total);
	reg_wr(VGA_PLL_LOOP_REG,
	       reg_fval_rt(VGA_PLL_LOOP_RES, pll.c.res) | reg_fval_rt(VGA_PLL_LOOP_CUR, pll.c.icp));
	v = reg_fval_rt(VGA_PLL_NK_K, pll.c.k);
	if (pll.c.n < PLL_N_LESS)
		v |= VGA_PLL_NK_N_BYPASS_MASK;
	else
		v |= reg_fval_rt(VGA_PLL_NK_N, pll.c.n - PLL_N_LESS);
	reg_wr(VGA_PLL_NK_REG, v);
	reg_wr(VGA_PLL_M_REG, pll.c.m - PLL_M_LESS);
	reg_fwr(VGA_PLL_CAL_H_RUN, BIT_OFF);
	reg_fwr(VGA_PLL_CAL_H_RUN, BIT_ON);
}

/* a write of its own value takes the phase over */
static void phase_go(void)
{
	reg_wr(VGA_PLL_PHASE_GO_REG, reg_rd(VGA_PLL_PHASE_GO_REG));
}

/**
 * vga_pll_step() - one look after vga_pll_start()
 *
 * With the delay unit known the loop codes and the power go in, then the lock is awaited.
 * Context: main.
 * Return: VGA_STEP_OK: locked, VGA_STEP_BUSY: not yet, VGA_STEP_BAD: a delay unit no code fits.
 */
uint8_t vga_pll_step(void)
{
	uint16_t unit;

	if (pll.on) {
		if ((uint16_t)(k_now16() - pll.t_on) < LOCK_OLD_MS)
			return VGA_STEP_BUSY;
		return reg_ftest(VGA_PLL_LOCK_LOCKED) != 0u ? VGA_STEP_OK : VGA_STEP_BUSY;
	}
	if (reg_ftest(VGA_PLL_CAL_H_RUN) != 0u)
		return VGA_STEP_BUSY;
	unit = (uint16_t)reg_frd(VGA_PLL_CAL_H_UNITS) << VGA_PLL_CAL_L_UNITS_WIDTH;
	unit |= reg_rd(VGA_PLL_CAL_L_REG);
	if (!vga_clk_loop(&pll.c, unit))
		return VGA_STEP_BAD;
	reg_fwr_rt(VGA_PLL_I_H_I, REG_VFROM(pll.c.i, VGA_PLL_I_L_I_WIDTH));
	reg_wr(VGA_PLL_I_L_REG, (uint8_t)pll.c.i);
	reg_wr(VGA_PLL_P_SCALE_REG, reg_fval_rt(VGA_PLL_P_SCALE_SCALE, pll.c.p_scale));
	reg_wr(VGA_PLL_P_REG, pll.c.p);
	vga_seq(VGA_SEQ_PLL_GO);
	phase_go();
	pll.t_on = k_now16();
	pll.on = true;
	return VGA_STEP_BUSY;
}

/**
 * vga_pll_phase() - the sampling phase
 * @phase: 0 ... 63
 *
 * Context: main.
 * Return: the code for vga_cap_h_edge() that goes with it.
 */
uint8_t vga_pll_phase(uint8_t phase)
{
	uint8_t code = vga_clk_edge(&pll.c, phase);

	/* the output is divided by two once more: twice the steps */
	if (pll.c.slow)
		phase <<= 1;
	reg_wr(VGA_PLL_PHASE_REG, phase);
	phase_go();
	return code;
}

/**
 * vga_pll_move() - the running PLL makes other clocks of a line, without a new lock
 * @h_total: the new clocks of a line, close to the ones it makes now
 *
 * It starts with a look at the loop's sum; vga_pll_moved() goes on from there.
 * Context: main.
 */
void vga_pll_move(uint16_t h_total)
{
	pll.want = h_total;
	reg_wr(VGA_PLL_APPLY_REG, REG_FIELDS_OFF);
	reg_fwr(VGA_PLL_APPLY_SUM_READ, BIT_ON);
}

/*
 * The numbers of the new clock, to act together and at once: without `force` they wait for the end
 * of the picture, and the lock is gone for some frames
 */
static void move_go(void)
{
	uint8_t v;

	/* 27 bits, the highest first */
	pll.c.sum = reg_frd(VGA_PLL_SUM3_SUM);
	pll.c.sum = pll.c.sum << BYTE_BITS | reg_rd(VGA_PLL_SUM2_REG);
	pll.c.sum = pll.c.sum << BYTE_BITS | reg_rd(VGA_PLL_SUM1_REG);
	pll.c.sum = pll.c.sum << BYTE_BITS | reg_rd(VGA_PLL_SUM0_REG);
	vga_clk_move(&pll.c, pll.want);
	pll.want--; /* the divider counts from 0 */
	reg_fwr_rt(VGA_PLL_DIV_H_DIV, REG_VFROM(pll.want, VGA_PLL_DIV_L_DIV_WIDTH));
	reg_wr(VGA_PLL_DIV_L_REG, (uint8_t)pll.want);
	reg_wr(VGA_PLL_M_REG, pll.c.m - PLL_M_LESS);
	reg_fwr_rt(VGA_PLL_NK_K, pll.c.k);
	v = (uint8_t)(pll.c.sum >> BYTE_3);
	reg_fwr_rt(VGA_PLL_SUM_SET3_SUM, v);
	reg_wr(VGA_PLL_SUM_SET2_REG, (uint8_t)(pll.c.sum >> BYTE_2));
	reg_wr(VGA_PLL_SUM_SET1_REG, (uint8_t)(pll.c.sum >> BYTE_BITS));
	reg_wr(VGA_PLL_SUM_SET0_REG, (uint8_t)pll.c.sum);
	reg_wr(VGA_PLL_APPLY_REG,
	       VGA_PLL_APPLY_APPLY_MASK | VGA_PLL_APPLY_FAST_MASK | VGA_PLL_APPLY_FORCE_MASK);
	pll.want = 0u;
}

/**
 * vga_pll_moved() - one look after vga_pll_move()
 *
 * Context: main.
 * Return: VGA_STEP_OK: the new clock runs and the PLL is locked, VGA_STEP_BUSY: not yet.
 */
uint8_t vga_pll_moved(void)
{
	if (pll.want != 0u) {
		if (reg_ftest(VGA_PLL_APPLY_SUM_READ) == 0u)
			move_go();
		return VGA_STEP_BUSY;
	}
	if (reg_ftest(VGA_PLL_APPLY_APPLY) != 0u || reg_ftest(VGA_PLL_LOCK_LOCKED) == 0u)
		return VGA_STEP_BUSY;
	return VGA_STEP_OK;
}

/**
 * vga_pll_slow() - the phase counts in half steps (vga_pll_phase() knows)
 *
 * Context: main.
 * Return: 1, 0.
 */
uint8_t vga_pll_slow(void)
{
	return pll.c.slow ? 1u : 0u;
}

/**
 * vga_pll_off() - the sampling PLL off
 *
 * Context: main.
 */
void vga_pll_off(void)
{
	pll.on = false;
	vga_seq(VGA_SEQ_PLL_OFF);
}
