// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The measuring block of the capture stage (spec/seq/vga_cap.tsv "auto block"): it looks at the
 * sampled picture behind the converter, whatever the window of the stage is, and tells where it is
 * lit, how sharp it is at each sampling phase and the brightest or darkest value of each colour.
 * One thing at a time; ip/vga/vga_auto.c asks and keeps the time.
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/vga/vga.h"

#define BYTE_BITS 8u /* (C type): bits of a byte (a shift made with moves) */

/*
 * belief: for the edges the block sees V sync 3 lines late, so its lines count from
 * there: 3 less
 */
#define V_LESS      3u
#define V_LESS_CODE 1u
#define V_ALL_CODE  0u

/* belief: brighter than this counts as picture, a quarter of white; bits 7:2 */
#define NOISE_LEVEL 0x10u

/* belief: a sweep by the chip: one colour set in one frame */
#define SWEEP_CTRL (VGA_AUTO_CTRL_ALL_ONCE_MASK)

struct vga_box XDATA vga_meter_area;
static uint8_t XDATA meter_less; /* lines the running search counts less */

/**
 * vga_meter_stop() - nothing is measured
 *
 * Context: main.
 */
void vga_meter_stop(void)
{
	reg_wr(VGA_AUTO_RUN_REG, REG_FIELDS_OFF);
}

/* the area of the next measure, @less lines less than it says */
static void area(uint8_t less)
{
	uint16_t n = vga_meter_area.right;
	uint8_t v;

	vga_meter_stop();
	v = less != 0u ? V_LESS_CODE : V_ALL_CODE;
	reg_fwr_rt(VGA_CAP_DELAY_H_AUTO_V, v);
	reg_wr(VGA_AUTO_H_LAST_L_REG, (uint8_t)n);
	v = reg_fval_rt(VGA_AUTO_H_HIGH_LAST, REG_VFROM(n, BYTE_BITS));
	n = vga_meter_area.left;
	reg_wr(VGA_AUTO_H_FIRST_L_REG, (uint8_t)n);
	reg_wr(VGA_AUTO_H_HIGH_REG,
	       v | reg_fval_rt(VGA_AUTO_H_HIGH_FIRST, REG_VFROM(n, BYTE_BITS)));
	n = vga_meter_area.bottom - less;
	reg_wr(VGA_AUTO_V_LAST_L_REG, (uint8_t)n);
	v = reg_fval_rt(VGA_AUTO_V_HIGH_LAST, REG_VFROM(n, BYTE_BITS));
	n = vga_meter_area.top - less;
	reg_wr(VGA_AUTO_V_FIRST_L_REG, (uint8_t)n);
	reg_wr(VGA_AUTO_V_HIGH_REG,
	       v | reg_fval_rt(VGA_AUTO_V_HIGH_FIRST, REG_VFROM(n, BYTE_BITS)));
	meter_less = less;
}

/**
 * vga_meter_edges() - the search for the edges of what is lit in vga_meter_area begins
 *
 * All three colours, a frame each. The area starts below line 3.
 * Context: main.
 */
void vga_meter_edges(void)
{
	area(V_LESS);
	reg_wr(VGA_AUTO_NOISE_RED_REG, reg_fval(VGA_AUTO_NOISE_RED_LEVEL, NOISE_LEVEL));
	reg_wr(VGA_AUTO_NOISE_GREEN_REG, reg_fval(VGA_AUTO_NOISE_GREEN_LEVEL, NOISE_LEVEL));
	reg_wr(VGA_AUTO_NOISE_BLUE_REG, reg_fval(VGA_AUTO_NOISE_BLUE_LEVEL, NOISE_LEVEL));
	reg_wr(VGA_AUTO_CTRL_REG, VGA_AUTO_CTRL_COLOUR_ALL);
	reg_wr(VGA_AUTO_RUN_REG, VGA_AUTO_RUN_RUN_MASK);
}

/**
 * vga_meter_busy() - the measure has not ended
 *
 * Context: main.
 * Return: not 0: it runs.
 */
uint8_t vga_meter_busy(void)
{
	return reg_ftest(VGA_AUTO_RUN_RUN);
}

/**
 * vga_meter_box() - the edges vga_meter_edges() found
 * @b: out
 *
 * Context: main.
 * Return: 1, 0: nothing is lit.
 */
uint8_t vga_meter_box(struct vga_box XDATA *b)
{
	b->left = (uint16_t)reg_frd(VGA_AUTO_LEFT_H_LEFT) << BYTE_BITS |
		  reg_rd(VGA_AUTO_LEFT_L_REG);
	b->right = (uint16_t)reg_frd(VGA_AUTO_LEFT_H_RIGHT) << BYTE_BITS |
		   reg_rd(VGA_AUTO_RIGHT_L_REG);
	b->top = (uint16_t)reg_frd(VGA_AUTO_TOP_H_TOP) << BYTE_BITS | reg_rd(VGA_AUTO_TOP_L_REG);
	b->bottom = (uint16_t)reg_frd(VGA_AUTO_TOP_H_BOTTOM) << BYTE_BITS |
		    reg_rd(VGA_AUTO_BOTTOM_L_REG);
	if (b->right == 0u || b->bottom == 0u)
		return 0u;
	b->top += meter_less;
	b->bottom += meter_less;
	return 1u;
}

/**
 * vga_meter_sweep() - the sharpness of vga_meter_area at one phase after the other is made ready
 * @phases: how many, 2 ... 32
 * @step: power of two between them
 * @diff: a step between two pixels counts from this on
 *
 * The chip steps the phase by itself, a frame each, from 0 on. vga_meter_sweep_go() starts it. It
 * has to be stopped, and the phase set again. Context: main.
 */
void vga_meter_sweep(uint8_t phases, uint8_t step, uint8_t diff)
{
	area(0u);
	reg_wr(VGA_AUTO_DIFF_REG, diff);
	reg_wr(VGA_AUTO_NOISE_RED_REG, REG_FIELDS_OFF);
	reg_wr(VGA_AUTO_CTRL_REG, SWEEP_CTRL | VGA_AUTO_CTRL_COLOUR_ALL);
	reg_wr(VGA_AUTO_SWEEP_FROM_REG, REG_FIELDS_OFF);
	phases--; /* the code of one */
	reg_wr(VGA_AUTO_SWEEP_REG,
	       reg_fval_rt(VGA_AUTO_SWEEP_STEPS, phases) | reg_fval_rt(VGA_AUTO_SWEEP_STEP, step));
}

/**
 * vga_meter_sweep_go() - the sweep begins
 *
 * Asked right behind V sync, the first sum stands behind the second V sync from here (belief
 *), each next one a frame later (vga_meter_sum).
 * Context: main.
 */
void vga_meter_sweep_go(void)
{
	reg_wr(VGA_AUTO_RUN_REG, VGA_AUTO_RUN_SWEEP_MASK | VGA_AUTO_RUN_FLIP_MASK |
					 VGA_AUTO_RUN_SUM_MASK | VGA_AUTO_RUN_PULSE_MASK |
					 VGA_AUTO_RUN_DIFF_MASK | VGA_AUTO_RUN_RUN_MASK);
}

/**
 * vga_meter_sum() - the sharpness at the last phase
 *
 * Context: main.
 * Return: the sum over the area.
 */
uint32_t vga_meter_sum(void)
{
	uint32_t n = reg_rd(VGA_AUTO_SUM3_REG);

	n = n << BYTE_BITS | reg_rd(VGA_AUTO_SUM2_REG);
	n = n << BYTE_BITS | reg_rd(VGA_AUTO_SUM1_REG);
	return n << BYTE_BITS | reg_rd(VGA_AUTO_SUM0_REG);
}

/**
 * vga_meter_peak() - the extreme value of each colour in vga_meter_area begins
 * @bright: 1: the brightest, 0: the darkest one
 *
 * Three pixels are averaged, so that noise counts less.
 * Context: main.
 */
void vga_meter_peak(uint8_t bright)
{
	uint8_t run = VGA_AUTO_RUN_RUN_MASK;

	if (bright != 0u)
		run |= VGA_AUTO_RUN_FLIP_MASK;
	area(0u);
	reg_wr(VGA_AUTO_NOISE_RED_REG, VGA_AUTO_NOISE_RED_PER_COLOUR_MASK);
	reg_wr(VGA_AUTO_CTRL_REG,
	       VGA_AUTO_CTRL_SMOOTH_MASK | VGA_AUTO_CTRL_ALL_ONCE_MASK | VGA_AUTO_CTRL_COLOUR_ALL);
	reg_wr(VGA_AUTO_RUN_REG, run);
}

/**
 * vga_meter_colours() - the values vga_meter_peak() found
 * @c: out: red, green, blue
 *
 * Context: main.
 */
void vga_meter_colours(uint8_t XDATA *c)
{
	c[0] = reg_rd(VGA_AUTO_SUM3_REG);
	c[1] = reg_rd(VGA_AUTO_SUM2_REG);
	c[2] = reg_rd(VGA_AUTO_SUM1_REG);
}
