/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Numbers of the PLL in the stream clock generator that its two users share: the stream clock of a
 * DP input (lib/dp_clk.h) and the pixel clock of an HDMI deep colour input (lib/deep_clk.h). Pure.
 */
#ifndef SILMA_LIB_SCLK_PLL_H
#define SILMA_LIB_SCLK_PLL_H

#include "port/compiler.h"

/* the codes of M and N are the numbers less 2 */
#define SCLK_CODE_LESS 2u

/**
 * struct sclk_pll - codes both users load
 * @offs_hi: fine offset of the clock, bits 18:16: clock x (1 + offset / 2^21)
 * @offs_mid: bits 15:8 of it
 * @offs_lo: bits 7:0 of it
 * @m: the PLL's M code
 * @div_s: second divider, clock / (2 x S), 0 = none
 */
struct sclk_pll {
	uint8_t offs_hi;
	uint8_t offs_mid;
	uint8_t offs_lo;
	uint8_t m;
	uint8_t div_s;
};

/* whose PLL (places in the gain table); the VCO code of the calibration (0-3) is added */
#define SCLK_PUMP_LINK 0u /* from the link clock */
#define SCLK_PUMP_TMDS 4u /* from the TMDS clock */

/**
 * sclk_pump() - the charge pump code
 * @m: the PLL's M code
 * @at: SCLK_PUMP_* + the VCO code the PLL's calibration found
 *
 * Context: main (pure); BANKED.
 *
 * Return: the code (0-7).
 */
uint8_t sclk_pump(uint8_t m, uint8_t at) BANKED;

#endif /* SILMA_LIB_SCLK_PLL_H */
