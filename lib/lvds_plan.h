/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The numbers of an LVDS output (spec/lvds/README.md): from the description of a board and its
 * panel and the pixel clock to the bit table, the way of the clock pair and the bands of the PLL.
 * It refuses what the chip's pads cannot do. Pure; host test tests/host/test_lvds.c.
 */
#ifndef SILMA_LIB_LVDS_PLAN_H
#define SILMA_LIB_LVDS_PLAN_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* highest pixel clock of one port */
#define LVDS_PORT_KHZ_MAX 93000ul
/* the lowest rate of the phase interpolators, 175 MHz, is seven bits at this clock */
#define LVDS_PORT_KHZ_MIN 25000ul

/* struct lvds_cfg.flags */
#define LVDS_F_TWO    0x01u /* two ports, every other pixel each */
#define LVDS_F_JEIDA  0x02u /* the high six bits of a colour on pairs 0 to 2 (else VESA) */
#define LVDS_F_6BIT   0x04u /* the panel takes 6 bits of a colour, on three data pairs */
#define LVDS_F_SWAP   0x08u /* two ports: the ports change places */
#define LVDS_F_MIRROR 0x10u /* the pairs in the opposite order, plus and minus turned too */
#define LVDS_F_PN     0x20u /* plus and minus of every pair turned */
#define LVDS_F_HS_INV 0x40u /* H sync bit active low */
#define LVDS_F_VS_INV 0x80u /* V sync bit active low */

/* struct lvds_cfg.clk: the pads of a port that carry the clock */
enum lvds_clk_pads {
	LVDS_CLK_ON_CK, /* the pads named for it */
	LVDS_CLK_ON_P1, /* the pads of data pair 1 */
	LVDS_CLK_ON_P2, /* the pads of data pair 2 */
	LVDS_CLK_PADS_N
};

/**
 * struct lvds_cfg - what the board's wiring and the panel ask for
 * @flags: LVDS_F_*
 * @clk: enum lvds_clk_pads
 * @vcm: common-mode voltage, code of EDPTX_VCM
 * @drive: drive current, code of EDPTX_DRIVE
 */
struct lvds_cfg {
	uint8_t flags;
	uint8_t clk;
	uint8_t vcm;
	uint8_t drive;
};

/**
 * struct lvds_plan - the numbers for the registers
 * @two: two ports
 * @jeida: bit table 2 (else table 1)
 * @six: 6 bits of a colour are sent
 * @data_a: data port the pads of port A send
 * @data_b: data port the pads of port B send
 * @clk_ch: code of the pair that carries the clock before the mirror
 * @pi_band: band code of the phase interpolators
 * @div: code of the divider behind the VCO
 */
struct lvds_plan {
	bool two;
	bool jeida;
	bool six;
	uint8_t data_a;
	uint8_t data_b;
	uint8_t clk_ch;
	uint8_t pi_band;
	uint8_t div;
};

enum lvds_err {
	LVDS_OK,
	LVDS_E_SLOW, /* pixel clock of a port below LVDS_PORT_KHZ_MIN */
	LVDS_E_FAST, /* pixel clock of a port above LVDS_PORT_KHZ_MAX */
	LVDS_E_PADS  /* port B has no clock pads: two ports need the clock on those of port A */
};

uint8_t lvds_plan(const struct lvds_cfg XDATA *cfg, uint32_t khz, struct lvds_plan XDATA *p) BANKED;

#endif /* SILMA_LIB_LVDS_PLAN_H */
