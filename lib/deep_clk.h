/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Numbers of an HDMI deep colour input (seq/rx_deep.tsv): the pixel
 * clock from the TMDS clock, and the codes of the PLL that makes it. A source with 10 or 12 bits
 * per component sends 10 / 8 or 12 / 8 TMDS characters for a pixel. Pure: the driver
 * ip/hdmi_rx/mac_deep.c writes the codes.
 */
#ifndef SILMA_LIB_DEEP_CLK_H
#define SILMA_LIB_DEEP_CLK_H

#include "port/compiler.h"
#include "lib/records.h"    /* bool */
#include "lib/deep_image.h" /* HDMIRX_DEEP_IMAGE */
#include "lib/sclk_pll.h"   /* struct sclk_pll */

/* bits per component of the two depths; any other value means the TMDS clock is the pixel clock */
#define DEEP_BPC_10 10u
#define DEEP_BPC_12 12u

/**
 * struct deep_clk - pixel clock = TMDS clock x M / N / (2 x S)
 * @pll: M less 2 and the second output divider S; the offset stays 0 from the start on, the first
 *       divider is off
 * @n: N less 2
 */
struct deep_clk {
	struct sclk_pll pll;
	uint8_t n;
};

/* the result of deep_clk_plan(), its only writer */
extern struct deep_clk XDATA deep_clk;

/**
 * deep_clk_plan() - the PLL's numbers for a TMDS clock, in deep_clk
 * @rate_100khz: TMDS clock in 100 kHz, up to the receiver's 340 MHz
 * @bpc: DEEP_BPC_10 or DEEP_BPC_12
 *
 * Context: main; BANKED.
 *
 * Return: 1, or 0 below the lowest clock of the depth (18.8 and 22.5 MHz), nothing written. No
 * bool: it takes a bit of the internal RAM, and DP images have none left.
 */
uint8_t deep_clk_plan(uint16_t rate_100khz, uint8_t bpc) BANKED;

/**
 * deep_pixel() - a TMDS clock or detector count as that of the pixel clock
 * @tmds: the number, in any unit
 * @bits: bits of a component sent for one pixel: the depth, times the factor of a source that
 *        repeats its pixels; 8 or 0 = @tmds comes back
 *
 * Context: main (writes the long division's operands, lib/long_div.h); BANKED.
 */
uint16_t deep_pixel(uint16_t tmds, uint8_t bits) BANKED;

#endif /* SILMA_LIB_DEEP_CLK_H */
