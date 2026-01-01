// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The display sharpness block for the DEBUG proof command (ip/colour/shp.h, OF-COLOUR-SHP): DEBUG
 * images, not LAB, not DP. Code bank 6.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/shp.h"

/* the three peaking parts of the first control byte */
#define SHP_PEAKING                                                                      \
	(COLOR_SHP_CTRL0_REG_EDGE_PEAKING_EN_ON | COLOR_SHP_CTRL0_REG_TEXPEAKING_EN_ON | \
	 COLOR_SHP_CTRL0_REG_VERTICAL_PEAKING_EN_ON)
/* the edge clamp parts of the second control byte */
#define SHP_EMF (COLOR_SHP_CTRL1_REG_HOR_EMF_EN_ON | COLOR_SHP_CTRL1_REG_VER_EMF_EN_ON)
/* the second control byte at reset (both texture directions and both clamps) */
#define SHP_CTRL1_RESET \
	(COLOR_SHP_CTRL1_REG_VER_TEX_EN_ON | COLOR_SHP_CTRL1_REG_HOR_TEX_EN_ON | SHP_EMF)

/* the debug byte of a COLOUR_SHP_DBG_* setting */
static uint8_t debug_view(uint8_t s)
{
	if (s == COLOUR_SHP_DBG_EDGE)
		return COLOR_SHP_DEBUG0_REG_SHARP_HOR_DEBUG_EDGE;
	if (s == COLOUR_SHP_DBG_TEX)
		return COLOR_SHP_DEBUG0_REG_SHARP_HOR_DEBUG_TEX;
	if (s == COLOUR_SHP_DBG_PKOUT)
		return COLOR_SHP_DEBUG0_REG_SHARP_HOR_DEBUG_PKOUT;
	if (s == COLOUR_SHP_DBG_LEVEL)
		return COLOR_SHP_DEBUG0_REG_DEBUG_SHARP_ON;
	return REG_FIELDS_OFF;
}

void colour_shp_set(uint8_t s) BANKED
{
	uint8_t c0 = COLOR_SHP_CTRL0_REG_SHARP_EN_ON;
	uint8_t c1 = REG_FIELDS_OFF;

	if (s == COLOUR_SHP_CLK_ON || s == COLOUR_SHP_CLK_OFF) {
		/* the factory firmware opens the gate; it resets closed */
		reg_upd(P01_C7_SHPNR_CLKEN_REG, P01_C7_SHPNR_CLKEN_MASK,
			s == COLOUR_SHP_CLK_ON ? P01_C7_SHPNR_CLKEN_MASK : REG_FIELDS_OFF);
		return;
	}
	if (s >= COLOUR_SHP_DBG_EDGE) {
		/* OF-COLOUR-SHP-PEAK: the control bytes and the clock gate kept */
		if (s < COLOUR_SHP_SETTINGS)
			reg_wr(COLOR_SHP_DEBUG0_REG, debug_view(s));
		return;
	}
	if (s == COLOUR_SHP_RESET) {
		/* the first control byte at reset */
		c0 = SHP_PEAKING;
		c1 = SHP_CTRL1_RESET;
	} else if (s == COLOUR_SHP_PEAK) {
		c0 |= SHP_PEAKING;
		c1 = SHP_CTRL1_RESET;
	} else if (s == COLOUR_SHP_EDGE) {
		c0 |= COLOR_SHP_CTRL0_REG_EDGE_PEAKING_EN_ON;
	} else if (s == COLOUR_SHP_OFF) {
		c0 = REG_FIELDS_OFF;
	} else if (s == COLOUR_SHP_EMF) {
		c1 = SHP_EMF;
	}
	/* COLOUR_SHP_VENDOR, the only setting left: the pair as initialised */
	reg_wr(COLOR_SHP_CTRL1_REG, c1);
	reg_wr(COLOR_SHP_CTRL0_REG, c0);
}

void colour_shp_gain(uint8_t g) BANKED
{
	reg_fwr_rt(COLOR_SHP_EDGE_GAIN_POS_REG_EDGE_GAIN_POS, g);
	reg_fwr_rt(COLOR_SHP_EDGE_GAIN_NEG_REG_EDGE_GAIN_NEG, g);
	reg_fwr_rt(COLOR_SHP_TEX_GAIN_POS_REG_TEX_GAIN_POS, g);
	reg_fwr_rt(COLOR_SHP_TEX_GAIN_NEG_REG_TEX_GAIN_NEG, g);
	reg_fwr_rt(COLOR_SHP_VER_GAIN_POS_REG_VER_GAIN_POS, g);
	reg_fwr_rt(COLOR_SHP_VER_GAIN_NEG_REG_VER_GAIN_NEG, g);
}
