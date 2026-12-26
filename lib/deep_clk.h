/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Numbers of an HDMI deep colour input (spec/seq/rx_deep.tsv): the pixel
 * clock from the TMDS clock, and the codes of the PLL that makes it. A source with 10 or 12 bits
 * per component sends 10 / 8 or 12 / 8 TMDS characters for a pixel. Pure: the driver
 * ip/hdmi_rx/mac_deep.c writes the codes.
 */
#ifndef SILMA_LIB_DEEP_CLK_H
#define SILMA_LIB_DEEP_CLK_H

#include "port/compiler.h"
#include "lib/records.h"    /* bool */
#include "lib/deep_image.h" /* HDMIRX_DEEP_IMAGE */

/* bits per component of the two depths; any other value means the TMDS clock is the pixel clock */
#define DEEP_BPC_10 10u
#define DEEP_BPC_12 12u

/**
 * struct deep_clk - pixel clock = TMDS clock x M / N / (2 x S)
 * @m: M
 * @n: N
 * @s: second output divider S; the first one is off
 */
struct deep_clk {
	uint8_t m;
	uint8_t n;
	uint8_t s;
};

/**
 * deep_clk_plan() - the PLL's numbers for a TMDS clock
 * @rate_100khz: TMDS clock in 100 kHz, up to the receiver's 340 MHz
 * @bpc: DEEP_BPC_10 or DEEP_BPC_12
 * @c: the result, filled only with true
 *
 * Context: main; BANKED.
 *
 * Return: false below the lowest clock of the depth (18.7 and 21 MHz).
 */
bool deep_clk_plan(uint16_t rate_100khz, uint8_t bpc, struct deep_clk XDATA *c) BANKED;

/**
 * deep_clk_pump() - the PLL's charge pump code
 * @m: M of deep_clk_plan()
 * @cal: the VCO code the PLL's calibration found (0-3)
 *
 * Context: main; BANKED.
 *
 * Return: the code (0-7).
 */
uint8_t deep_clk_pump(uint8_t m, uint8_t cal) BANKED;

/**
 * deep_pixel() - a TMDS clock or detector count as that of the pixel clock
 * @tmds: the number, in any unit
 * @bpc: bits per component; neither 10 nor 12 = @tmds comes back
 *
 * Context: main; BANKED.
 */
uint16_t deep_pixel(uint16_t tmds, uint8_t bpc) BANKED;

/**
 * deep_pixel_khz() - deep_pixel() of a clock in kHz
 * @khz: the TMDS clock
 * @bpc: as deep_pixel()
 *
 * Uses the shared division operands (lib/long_div.h). Context: main; BANKED.
 */
uint32_t deep_pixel_khz(uint32_t khz, uint8_t bpc) BANKED;

#endif /* SILMA_LIB_DEEP_CLK_H */
