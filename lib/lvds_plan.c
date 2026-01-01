// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* The numbers of an LVDS output, see lib/lvds_plan.h and spec/lvds/README.md. */
#include "lib/lvds_plan.h"

/*
 * A pair sends seven bits in a pixel clock of its port. The band limits are those of the source
 *, which compares the bit rate with 16/15 of its value; here the
 * limit is turned into the pixel clock of a port instead: rate / 7 * 15 / 16.
 */
#define PORT_KHZ(rate_mhz) ((uint32_t)(rate_mhz) * 1000ul * 15ul / 112ul)

#define PORT_KHZ_HALF(rate_mhz) (PORT_KHZ(rate_mhz) >> 1)

/*
 * MHz of the bit rate where a band of the phase interpolators or a divider ends
 */
#define PI_MHZ_1  250u
#define PI_MHZ_2  400u
#define PI_MHZ_3  600u
#define DIV_8_MHZ 375u

/*
 * divider codes behind a VCO of 1.5 to 3 GHz; faster than DIV_4 is above
 * LVDS_PORT_KHZ_MAX
 */
#define DIV_4  2u
#define DIV_8  3u
#define DIV_16 4u

/* ways of the clock before the mirror: the clock pads, pair 1, pair 2 */
#define CH_CK 0u
#define CH_P1 1u
#define CH_P2 2u

static uint8_t clk_channel(uint8_t pads, bool mirror)
{
	/* the mirror turns the order 0, 1, 2, clock, 3 round: pair 2 stays, clock and 1 change */
	if (pads == LVDS_CLK_ON_P2)
		return CH_P2;
	return (pads == LVDS_CLK_ON_CK) != mirror ? CH_CK : CH_P1;
}

/**
 * lvds_plan() - the numbers for one description and pixel clock
 * @cfg: the description
 * @khz: pixel clock of the picture in kHz
 * @p: the numbers, valid with LVDS_OK only
 *
 * Context: main.
 * Return: enum lvds_err.
 */
uint8_t lvds_plan(const struct lvds_cfg XDATA *cfg, uint32_t khz, struct lvds_plan XDATA *p) BANKED
{
	uint8_t f = cfg->flags;

	p->two = (f & LVDS_F_TWO) != 0u;
	if (p->two) {
		if (cfg->clk != LVDS_CLK_ON_CK)
			return LVDS_E_PADS;
		khz >>= 1;
	}
	if (cfg->clk >= LVDS_CLK_PADS_N)
		return LVDS_E_PADS;
	if (khz < LVDS_PORT_KHZ_MIN)
		return LVDS_E_SLOW;
	if (khz > LVDS_PORT_KHZ_MAX)
		return LVDS_E_FAST;
	/* three pairs carry the high six bits only in table 2 */
	p->six = (f & LVDS_F_6BIT) != 0u;
	p->jeida = p->six || (f & LVDS_F_JEIDA) != 0u;
	p->data_a = 0u;
	p->data_b = p->two ? 1u : 0u;
	if (p->two && (f & LVDS_F_SWAP) != 0u) {
		p->data_a = 1u;
		p->data_b = 0u;
	}
	p->clk_ch = clk_channel(cfg->clk, (f & LVDS_F_MIRROR) != 0u);
	p->pi_band = 0u;
	if (khz >= PORT_KHZ(PI_MHZ_1))
		p->pi_band++;
	if (khz >= PORT_KHZ(PI_MHZ_2))
		p->pi_band++;
	if (khz >= PORT_KHZ(PI_MHZ_3))
		p->pi_band++;
	p->div = DIV_16;
	if (khz > PORT_KHZ_HALF(DIV_8_MHZ))
		p->div = DIV_8;
	if (khz > PORT_KHZ(DIV_8_MHZ))
		p->div = DIV_4;
	return LVDS_OK;
}
