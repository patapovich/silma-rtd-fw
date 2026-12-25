// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The display sharpness block for the DEBUG proof command (ip/colour/shp.h, OF-COLOUR-SHP): DEBUG
 * images, not LAB, not DP. Code bank 6.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour_range.h"
#include "ip/colour/csc.h"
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

/*
 * (the 23 port rows of the RGB to YCbCr table): 9
 * coefficients of a high and a middle byte, row Y, Cb, Cr by column R, G, B, then 5 bytes of low
 * bits
 */
#define YCC_COEFS     9u
#define YCC_LOW_BYTES 5u
/*
 * the identity table puts Y = G, Cb = B and Cr = R (coefficients 1, 5 and 6, row-major),
 * the lanes the YCbCr to RGB block's identity form reads back as G, B and R, so the round trip
 * passes every channel unchanged
 */
#define YCC_ID_ONES ((1u << 1) | (1u << 5) | (1u << 6))
/* the diagonal table (coefficients 0, 4 and 8): the round trip rotates the channels */
#define YCC_ROT_ONES ((1u << 0) | (1u << 4) | (1u << 8))
/* the high gain byte of a gain code: gain bit 0 in its bit 7, gain bits 10:9 in its bits 1:0 */
#define CSC_GAIN_HI(F_LOW, F_TOP, g) \
	((uint8_t)(REG_VPUT(F_LOW, (g)) | REG_VPUT(F_TOP, REG_VFROM((g), RANGE_GAIN_HI_SHIFT))))

/* ycc_in() - the RGB to YCbCr conversion: off, the table of coefficients 1.0 in @ones loaded, on */
static void ycc_in(uint16_t ones)
{
	uint8_t i;

	uint8_t hi;

	reg_wr(COLOR_YCC_CTRL_REG, COLOR_YCC_CTRL_RGB2YCC_COEF_ACCESS_ON);
	for (i = 0u; i < YCC_COEFS; i++) {
		hi = COLOR_YCC_COEF_DATA_DATA_ZERO;
		if (((ones >> i) & 1u) != 0u)
			hi = COLOR_YCC_COEF_DATA_DATA_ONE_HIGH;
		reg_wr(COLOR_YCC_COEF_DATA_REG, hi);
		reg_wr(COLOR_YCC_COEF_DATA_REG, COLOR_YCC_COEF_DATA_DATA_ZERO);
	}
	for (i = 0u; i < YCC_LOW_BYTES; i++)
		reg_wr(COLOR_YCC_COEF_DATA_REG, COLOR_YCC_COEF_DATA_DATA_ZERO);
	reg_wr(COLOR_YCC_CTRL_REG, REG_FIELDS_OFF);
	reg_wr(COLOR_YCC_CTRL_REG, COLOR_YCC_CTRL_RGB2YCC_EN_ON);
}

/* csc_codes() - one offset and one gain on the three outputs of the YCbCr to RGB block */
static void csc_codes(uint16_t ofs, uint16_t gain)
{
	reg_wr(COLOR_CSC_R_OFS_HI_REG, HI8(ofs));
	reg_wr(COLOR_CSC_R_OFS_LO_REG, LO8(ofs));
	reg_wr(COLOR_CSC_G_OFS_HI_REG, HI8(ofs));
	reg_wr(COLOR_CSC_G_OFS_LO_REG, LO8(ofs));
	reg_wr(COLOR_CSC_B_OFS_HI_REG, HI8(ofs));
	reg_wr(COLOR_CSC_B_OFS_LO_REG, LO8(ofs));
	reg_wr(COLOR_CSC_R_GAIN_HI_REG, CSC_GAIN_HI(COLOR_CSC_R_GAIN_HI_YCC2RGB_R_GAIN_B7_7,
						    COLOR_CSC_R_GAIN_HI_YCC2RGB_R_GAIN_B1_0, gain));
	reg_wr(COLOR_CSC_R_GAIN_LO_REG, (uint8_t)REG_VFROM(gain, RANGE_GAIN_LO_SHIFT));
	reg_wr(COLOR_CSC_G_GAIN_HI_REG, CSC_GAIN_HI(COLOR_CSC_G_GAIN_HI_YCC2RGB_G_GAIN_B7_7,
						    COLOR_CSC_G_GAIN_HI_YCC2RGB_G_GAIN_B1_0, gain));
	reg_wr(COLOR_CSC_G_GAIN_LO_REG, (uint8_t)REG_VFROM(gain, RANGE_GAIN_LO_SHIFT));
	reg_wr(COLOR_CSC_B_GAIN_HI_REG, CSC_GAIN_HI(COLOR_CSC_B_GAIN_HI_YCC2RGB_B_GAIN_B7_7,
						    COLOR_CSC_B_GAIN_HI_YCC2RGB_B_GAIN_B1_0, gain));
	reg_wr(COLOR_CSC_B_GAIN_LO_REG, (uint8_t)REG_VFROM(gain, RANGE_GAIN_LO_SHIFT));
}

/* ycc_out() - the YCbCr to RGB block as an identity: offsets 0, gains 1.0, then on */
static void ycc_out(void)
{
	csc_codes(0u, RANGE_GAIN_ONE);
	reg_wr(COLOR_CSC_CTRL_REG,
	       COLOR_CSC_CTRL_REPLACE_MATRIX_EN_IDENTITY | COLOR_CSC_CTRL_YCC2RGB_EN_ON);
}

/*
 * luma() - one COLOUR_SHP_LUMA* setting (OF-COLOUR-SHP-LUMA): the pair as the Sharpness setting
 * uses it (ip/colour/csc.h), then for the proof of one conversion alone the other one off again
 */
static void luma(uint8_t s)
{
	uint8_t form = COLOUR_CSC_LUMA;

	/* another table may be on (COLOUR_SHP_YCC_*): off, so the luma table is loaded */
	reg_wr(COLOR_YCC_CTRL_REG, REG_FIELDS_OFF);
	reg_wr(COLOR_CSC_CTRL_REG, REG_FIELDS_OFF);
	if (s == COLOUR_SHP_LUMA_RANGE)
		form |= COLOUR_CSC_EXPAND;
	colour_csc_prepare(form);
	colour_csc_first(form);
	colour_csc_set(form);
	if (s == COLOUR_SHP_LUMA_IN)
		reg_wr(COLOR_CSC_CTRL_REG, REG_FIELDS_OFF);
	else if (s == COLOUR_SHP_LUMA_OUT)
		reg_wr(COLOR_YCC_CTRL_REG, REG_FIELDS_OFF);
}

/* paths() - one COLOUR_SHP_YCC_* / COLOUR_SHP_VSU_* setting (OF-COLOUR-SHP-PEAK) */
static void paths(uint8_t s)
{
	if (s == COLOUR_SHP_VSU_ON || s == COLOUR_SHP_VSU_OFF) {
		/* the 1:1 factor and the fixed coefficients stay as the scaler left them */
		reg_upd(SCALER_SU_CTRL_REG, SCALER_SU_CTRL_V_EN_MASK,
			s == COLOUR_SHP_VSU_ON ? SCALER_SU_CTRL_V_EN_ON : SCALER_SU_CTRL_V_EN_OFF);
		return;
	}
	reg_wr(COLOR_CSC_CTRL_REG, REG_FIELDS_OFF);
	if (s == COLOUR_SHP_YCC_OFF) {
		reg_wr(COLOR_YCC_CTRL_REG, REG_FIELDS_OFF);
		return;
	}
	ycc_in(s == COLOUR_SHP_YCC_ROT ? YCC_ROT_ONES : YCC_ID_ONES);
	if (s != COLOUR_SHP_YCC_IN)
		ycc_out();
}

/* double_buffer() - one COLOUR_SHP_DBUF_* setting, one whole-byte write (OF-RANGE-DBUF) */
static void double_buffer(uint8_t s)
{
	uint8_t v = SCALER_DBUF_CTRL_IMD_DB_EN_ON;

	if (s == COLOUR_SHP_DBUF_OFF)
		v = REG_FIELDS_OFF;
	else if (s == COLOUR_SHP_DBUF_APPLY)
		v |= SCALER_DBUF_CTRL_IMD_DB_READY_SET;
	reg_wr(SCALER_DBUF_CTRL_REG, v);
}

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
		reg_upd(CLK_DCLK_GATE1_SHPNR_CLKEN_REG, CLK_DCLK_GATE1_SHPNR_CLKEN_MASK,
			s == COLOUR_SHP_CLK_ON ? CLK_DCLK_GATE1_SHPNR_CLKEN_MASK : REG_FIELDS_OFF);
		return;
	}
	if (s >= COLOUR_SHP_SETTINGS)
		return;
	if (s >= COLOUR_SHP_LUMA_IN) {
		luma(s);
		return;
	}
	if (s >= COLOUR_SHP_DBUF_OFF) {
		double_buffer(s);
		return;
	}
	if (s >= COLOUR_SHP_YCC_IN) {
		paths(s);
		return;
	}
	if (s >= COLOUR_SHP_DBG_EDGE) {
		/* OF-COLOUR-SHP-PEAK: the control bytes and the clock gate kept */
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
