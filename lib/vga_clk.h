/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The numbers of the sampling PLL of an analog input (spec/vga/README.md "Sampling clock"): from
 * the line rate and the clocks wanted in a line to its dividers, its charge pump, its lock
 * threshold and the codes of its digital loop, and which clock edge may latch H sync at a sampling
 * phase. Pure; host test tests/host/test_vga_clk.c.
 */
#ifndef SILMA_LIB_VGA_CLK_H
#define SILMA_LIB_VGA_CLK_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* highest sampling clock, in the unit of line rate (100 Hz) x clocks of a line */
#define VGA_CLK_MAX 2100000ul
/* most clocks of a line that were ever tried; the counter has 12 bits */
#define VGA_CLK_LINE_MAX 3200u

/**
 * struct vga_clk - the PLL's numbers
 * @hf: line rate in 100 Hz (in)
 * @h_total: clocks of a line (in)
 * @m: loop divider M
 * @k: K, sixteenths of M: two's complement in 4 bits
 * @n: input divider N, 1 or 2
 * @slow: the sampling clock is VCO / 4 (else VCO / 2)
 * @res: code of the loop filter's resistor
 * @icp: code of the charge pump current
 * @lock: code of the lock detector's threshold
 * @i: integral code of the digital loop
 * @p: proportional code, its mantissa
 * @p_scale: and its multiplier code
 * @sum: the digital loop's phase sum, 27 bits with a sign (vga_clk_move())
 */
struct vga_clk {
	uint16_t hf;
	uint16_t h_total;
	uint8_t m;
	uint8_t k;
	uint8_t n;
	bool slow;
	uint8_t res;
	uint8_t icp;
	uint8_t lock;
	uint16_t i;
	uint8_t p;
	uint8_t p_scale;
	uint32_t sum;
};

bool vga_clk_fits(uint16_t hf, uint16_t h_total) BANKED;
uint16_t vga_clk_trial(uint16_t hf) BANKED;
void vga_clk_div(struct vga_clk XDATA *c) BANKED;
bool vga_clk_loop(struct vga_clk XDATA *c, uint16_t unit) BANKED;
void vga_clk_move(struct vga_clk XDATA *c, uint16_t h_total) BANKED;
uint8_t vga_clk_edge(const struct vga_clk XDATA *c, uint8_t phase) BANKED;

#endif /* SILMA_LIB_VGA_CLK_H */
