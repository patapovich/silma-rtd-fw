// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Colour space conversion verbs (ip/colour/csc.h, design:range, design:colour "Sharpness"). The
 * display-domain block sits after the scale-up and the sharpness block. With the identity matrix
 * it takes each 12-bit channel, adds the offset (in sixteenths of a step), multiplies by the gain
 * (1024 = 1.0), rounds to a whole step and clamps to 12 bits (register text of a sibling chip and
 *); with the inverse luma matrix the offset and gain come behind the matrix, so the
 * range expansion works in both forms. The codes come from
 * spec/colour/range.tsv and spec/colour/luma.tsv.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour_luma.h"
#include "ip/colour/colour_range.h"
#include "ip/colour/csc.h"
#include "lib/records.h" /* bool */

/*
 * the high gain byte: gain bit 0 in its bit 7, gain bits 10:9 in its bits 1:0; the three channels
 * share the layout, and every form uses one gain and one offset for all of them
 */
#define CSC_GAIN_HI(g)                                                      \
	((uint8_t)(REG_VPUT(COLOR_CSC_R_GAIN_HI_YCC2RGB_R_GAIN_B7_7, (g)) | \
		   REG_VPUT(COLOR_CSC_R_GAIN_HI_YCC2RGB_R_GAIN_B1_0,        \
			    REG_VFROM((g), RANGE_GAIN_HI_SHIFT))))
#define CSC_GAIN_LO(g) ((uint8_t)REG_VFROM((g), RANGE_GAIN_LO_SHIFT))
/* a macro: as arguments of a function the four bytes would take XDATA the DEBUG DP image lacks */
#define CSC_CODES(ofs, gain)                                                                 \
	(reg_wr(COLOR_CSC_R_OFS_HI_REG, HI8(ofs)), reg_wr(COLOR_CSC_R_OFS_LO_REG, LO8(ofs)), \
	 reg_wr(COLOR_CSC_G_OFS_HI_REG, HI8(ofs)), reg_wr(COLOR_CSC_G_OFS_LO_REG, LO8(ofs)), \
	 reg_wr(COLOR_CSC_B_OFS_HI_REG, HI8(ofs)), reg_wr(COLOR_CSC_B_OFS_LO_REG, LO8(ofs)), \
	 reg_wr(COLOR_CSC_R_GAIN_HI_REG, CSC_GAIN_HI(gain)),                                 \
	 reg_wr(COLOR_CSC_R_GAIN_LO_REG, CSC_GAIN_LO(gain)),                                 \
	 reg_wr(COLOR_CSC_G_GAIN_HI_REG, CSC_GAIN_HI(gain)),                                 \
	 reg_wr(COLOR_CSC_G_GAIN_LO_REG, CSC_GAIN_LO(gain)),                                 \
	 reg_wr(COLOR_CSC_B_GAIN_HI_REG, CSC_GAIN_HI(gain)),                                 \
	 reg_wr(COLOR_CSC_B_GAIN_LO_REG, CSC_GAIN_LO(gain)))

/*
 * (the 23 port rows of the RGB to YCbCr table): 9
 * coefficients of a high and a middle byte, row Y, Cb, Cr by column R, G, B, then 5 bytes of low
 * bits
 */
#define YCC_COEFS     9u
#define YCC_LOW_BYTES 5u
/* a negative coefficient of size @m as the port takes it, 19 bits two's complement */
#define YCC_NEG(m) (LUMA_NEG_BASE - (m))
/* the high (bits 18:11) and the middle byte (bits 10:3) of coefficient @c, then its low bits */
#define COEF_HI(c)  ((uint8_t)((c) >> LUMA_COEF_HI_SHIFT))
#define COEF_LO(c)  ((uint8_t)((c) >> LUMA_COEF_LO_SHIFT))
#define YCC_REST(c) ((uint8_t)((c) & LUMA_COEF_REST_MAX))
/* two coefficients share a low byte: the first in bits 6:4, the second in bits 2:0 */
#define YCC_PAIR(a, b) ((uint8_t)((uint8_t)(YCC_REST(a) << LUMA_COEF_REST_SHIFT) | YCC_REST(b)))

/* the luma table in port order (spec/colour/luma.tsv): rows Y, Cb, Cr by column R, G, B */
static const uint8_t ycc_luma[YCC_COEFS + YCC_COEFS + YCC_LOW_BYTES] = {
	COEF_HI(LUMA_Y_R),
	COEF_LO(LUMA_Y_R),
	COEF_HI(LUMA_Y_G),
	COEF_LO(LUMA_Y_G),
	COEF_HI(LUMA_Y_B),
	COEF_LO(LUMA_Y_B),
	COEF_HI(YCC_NEG(LUMA_CB_R_MAG)),
	COEF_LO(YCC_NEG(LUMA_CB_R_MAG)),
	COEF_HI(YCC_NEG(LUMA_CB_G_MAG)),
	COEF_LO(YCC_NEG(LUMA_CB_G_MAG)),
	COEF_HI(LUMA_HALF),
	COEF_LO(LUMA_HALF),
	COEF_HI(LUMA_HALF),
	COEF_LO(LUMA_HALF),
	COEF_HI(YCC_NEG(LUMA_CR_G_MAG)),
	COEF_LO(YCC_NEG(LUMA_CR_G_MAG)),
	COEF_HI(YCC_NEG(LUMA_CR_B_MAG)),
	COEF_LO(YCC_NEG(LUMA_CR_B_MAG)),
	YCC_PAIR(LUMA_Y_R, LUMA_Y_G),
	YCC_PAIR(LUMA_Y_B, YCC_NEG(LUMA_CB_R_MAG)),
	YCC_PAIR(YCC_NEG(LUMA_CB_G_MAG), LUMA_HALF),
	YCC_PAIR(LUMA_HALF, YCC_NEG(LUMA_CR_G_MAG)),
	YCC_PAIR(YCC_NEG(LUMA_CR_B_MAG), 0u),
};

/* a coefficient of the inverse matrix: bits 2:0 in bits 7:5 of its high byte, bits 11 up below */
#define CSC_COEF_HI(F_LOW, F_TOP, k) \
	((uint8_t)(REG_VPUT(F_LOW, (k)) | REG_VPUT(F_TOP, REG_VFROM((k), LUMA_COEF_HI_SHIFT))))

/* ycc_load() - the luma table into the RGB to YCbCr conversion, which this turns off */
static void ycc_load(void)
{
	uint8_t i;

	reg_wr(COLOR_YCC_CTRL_REG, COLOR_YCC_CTRL_RGB2YCC_COEF_ACCESS_ON);
	for (i = 0u; i < sizeof(ycc_luma); i++)
		reg_wr(COLOR_YCC_COEF_DATA_REG, ycc_luma[i]);
	/* the port closed; Cb and Cr at mid-scale from the start */
	reg_wr(COLOR_YCC_CTRL_REG, COLOR_YCC_CTRL_CB_CR_OUT_SHIFT_ADD_2048);
}

/* csc_matrix() - the inverse matrix (the block ignores it in its identity form) */
static void csc_matrix(void)
{
	reg_wr(COLOR_CSC_K11_HI_REG, CSC_COEF_HI(COLOR_CSC_K11_HI_YCC2RGB_COEF_K11_B7_5,
						 COLOR_CSC_K11_HI_YCC2RGB_COEF_K11_B3_0, LUMA_ONE));
	reg_wr(COLOR_CSC_K11_LO_REG, COEF_LO(LUMA_ONE));
	reg_wr(COLOR_CSC_K13_HI_REG, CSC_COEF_HI(COLOR_CSC_K13_HI_YCC2RGB_COEF_K13_B7_5,
						 COLOR_CSC_K13_HI_YCC2RGB_COEF_K13_B3_0, LUMA_K13));
	reg_wr(COLOR_CSC_K13_LO_REG, COEF_LO(LUMA_K13));
	reg_wr(COLOR_CSC_K22_HI_REG, CSC_COEF_HI(COLOR_CSC_K22_HI_YCC2RGB_COEF_K22_B7_5,
						 COLOR_CSC_K22_HI_YCC2RGB_COEF_K22_B1_0, LUMA_K22));
	reg_wr(COLOR_CSC_K22_LO_REG, COEF_LO(LUMA_K22));
	reg_wr(COLOR_CSC_K23_HI_REG, CSC_COEF_HI(COLOR_CSC_K23_HI_YCC2RGB_COEF_K23_B7_5,
						 COLOR_CSC_K23_HI_YCC2RGB_COEF_K23_B1_0, LUMA_K23));
	reg_wr(COLOR_CSC_K23_LO_REG, COEF_LO(LUMA_K23));
	reg_wr(COLOR_CSC_K32_HI_REG, CSC_COEF_HI(COLOR_CSC_K32_HI_YCC2RGB_COEF_K32_B7_5,
						 COLOR_CSC_K32_HI_YCC2RGB_COEF_K32_B3_0, LUMA_K32));
	reg_wr(COLOR_CSC_K32_LO_REG, COEF_LO(LUMA_K32));
}

void colour_csc_prepare(void) BANKED
{
	/* the luma form runs: it has its tables, and a load would turn the first block off */
	if (reg_ftest(COLOR_YCC_CTRL_RGB2YCC_EN))
		return;
	ycc_load();
	csc_matrix();
}

void colour_csc_set(uint8_t form) BANKED
{
	/*
	 * Order (P14.AC-B7 before P14.A1): offsets and gains, then the two control
	 * bytes next to each other. Both off: the codes stay, nothing reads them
	 */
	if ((form & COLOUR_CSC_EXPAND) != 0u) {
		/* minus the black level 16, plus the rounding bias; 255 / 219 */
		CSC_CODES(RANGE_OFFSET, RANGE_GAIN);
	} else if (form != 0u) {
		CSC_CODES(0u, RANGE_GAIN_ONE);
	}
	if ((form & COLOUR_CSC_LUMA) != 0u) {
		reg_wr(COLOR_YCC_CTRL_REG,
		       COLOR_YCC_CTRL_CB_CR_OUT_SHIFT_ADD_2048 | COLOR_YCC_CTRL_RGB2YCC_EN_ON);
		/* the clamp of this form takes the mid-scale off Cb and Cr again */
		reg_wr(COLOR_CSC_CTRL_REG,
		       COLOR_CSC_CTRL_CB_CR_CLAMP_ON | COLOR_CSC_CTRL_YCC2RGB_EN_ON);
		return;
	}
	reg_wr(COLOR_YCC_CTRL_REG, REG_FIELDS_OFF);
	/* RGB: identity matrix, the clamps off (no offset channel) */
	if ((form & COLOUR_CSC_EXPAND) != 0u)
		reg_wr(COLOR_CSC_CTRL_REG,
		       COLOR_CSC_CTRL_REPLACE_MATRIX_EN_IDENTITY | COLOR_CSC_CTRL_YCC2RGB_EN_ON);
	else
		reg_wr(COLOR_CSC_CTRL_REG, REG_FIELDS_OFF);
}
