// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Colour space conversion verbs (ip/colour/csc.h, design:range, design:colour "Sharpness"). The
 * display-domain block sits after the scale-up and the sharpness block. With the identity matrix
 * it takes each 12-bit channel, adds the offset (in sixteenths of a step), multiplies by the gain
 * (1024 = 1.0), rounds to a whole step and clamps to 12 bits (register text of a sibling chip and
 *); with the inverse luma matrix the offset and gain come behind the matrix, so the
 * range expansion works in both forms. A YCbCr input runs through the same
 * matrix with the coefficients of its source; its lanes R, G, B carry Cr, Y, Cb, as the first
 * conversion hands them on. The codes come from spec/colour/range.tsv, luma.tsv and ycc.tsv.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour_luma.h"
#include "ip/colour/colour_range.h"
#include "ip/colour/colour_ycc.h"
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
/* one offset and one gain for the three channels, as the bytes of their registers */
#define CSC_CODES(ofs, gain) { HI8(ofs), LO8(ofs), CSC_GAIN_HI(gain), CSC_GAIN_LO(gain) }
#define CSC_CODE_BYTES       4u /* offset and gain, high byte first */
#define CSC_CODE_OFS_LO      1u
#define CSC_CODE_GAIN        2u /* the gain behind the offset */
#define CSC_CHANNELS         3u /* red, green, blue */
/* minus the black level 16, plus the rounding bias; 255 / 219 */
static const uint8_t CODE csc_expand[CSC_CODE_BYTES] = CSC_CODES(RANGE_OFFSET, RANGE_GAIN);
static const uint8_t CODE csc_unity[CSC_CODE_BYTES] = CSC_CODES(0u, RANGE_GAIN_ONE);
/* minus the black level of a limited-range Y; the gains are in the matrix */
static const uint8_t CODE csc_black[CSC_CODE_BYTES] = CSC_CODES(YCC_OFS, RANGE_GAIN_ONE);
STATIC_ASSERT(COLOR_CSC_B_GAIN_LO_REG - COLOR_CSC_R_OFS_HI_REG + 1u ==
		      CSC_CHANNELS * CSC_CODE_BYTES,
	      "a byte for every code register");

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

/* a matrix, the bytes from COLOR_CSC_K11_HI up (the identity form ignores them) */
#define CSC_MATRIX(k11, k13, k22, k23, k32)                           \
	{ CSC_COEF_HI(COLOR_CSC_K11_HI_YCC2RGB_COEF_K11_B7_5,         \
		      COLOR_CSC_K11_HI_YCC2RGB_COEF_K11_B3_0, (k11)), \
	  COEF_LO(k11),                                               \
	  CSC_COEF_HI(COLOR_CSC_K13_HI_YCC2RGB_COEF_K13_B7_5,         \
		      COLOR_CSC_K13_HI_YCC2RGB_COEF_K13_B3_0, (k13)), \
	  COEF_LO(k13),                                               \
	  CSC_COEF_HI(COLOR_CSC_K22_HI_YCC2RGB_COEF_K22_B7_5,         \
		      COLOR_CSC_K22_HI_YCC2RGB_COEF_K22_B1_0, (k22)), \
	  COEF_LO(k22),                                               \
	  CSC_COEF_HI(COLOR_CSC_K23_HI_YCC2RGB_COEF_K23_B7_5,         \
		      COLOR_CSC_K23_HI_YCC2RGB_COEF_K23_B1_0, (k23)), \
	  COEF_LO(k23),                                               \
	  CSC_COEF_HI(COLOR_CSC_K32_HI_YCC2RGB_COEF_K32_B7_5,         \
		      COLOR_CSC_K32_HI_YCC2RGB_COEF_K32_B3_0, (k32)), \
	  COEF_LO(k32) }
#define CSC_MATRIX_BYTES  10u /* the registers K11 to K32, asserted below */
#define CSC_MATRIX_K13_HI 2u  /* the high byte of K13, another one in every row below */
STATIC_ASSERT(COLOR_CSC_K32_LO_REG - COLOR_CSC_K11_HI_REG == CSC_MATRIX_BYTES - 1u,
	      "a byte for every matrix register");
STATIC_ASSERT(COLOR_CSC_K13_HI_REG - COLOR_CSC_K11_HI_REG == CSC_MATRIX_K13_HI, "the K13 byte");

/* by the bits COLOUR_CSC_YCC and COLOUR_CSC_EXPAND: each matrix for full, then limited range */
#define CSC_YCC_STEP  (COLOUR_CSC_YCC_601 / 2u) /* two rows for a matrix */
#define CSC_YCC_FIRST 2u                        /* no rows for the value 0, RGB */

static const uint8_t CODE csc_matrix[][CSC_MATRIX_BYTES] = {
	CSC_MATRIX(YCC_ONE, YCC_K13_601_FULL, YCC_K22_601_FULL, YCC_K23_601_FULL, YCC_K32_601_FULL),
	CSC_MATRIX(YCC_Y_LIM, YCC_K13_601_LIM, YCC_K22_601_LIM, YCC_K23_601_LIM, YCC_K32_601_LIM),
	/* the inverse matrix of the luma form too */
	CSC_MATRIX(YCC_ONE, YCC_K13_709_FULL, YCC_K22_709_FULL, YCC_K23_709_FULL, YCC_K32_709_FULL),
	CSC_MATRIX(YCC_Y_LIM, YCC_K13_709_LIM, YCC_K22_709_LIM, YCC_K23_709_LIM, YCC_K32_709_LIM),
	CSC_MATRIX(YCC_ONE, YCC_K13_2020_FULL, YCC_K22_2020_FULL, YCC_K23_2020_FULL,
		   YCC_K32_2020_FULL),
	CSC_MATRIX(YCC_Y_LIM, YCC_K13_2020_LIM, YCC_K22_2020_LIM, YCC_K23_2020_LIM,
		   YCC_K32_2020_LIM),
};

STATIC_ASSERT(sizeof(csc_matrix) == (COLOUR_CSC_YCC_2020 / CSC_YCC_STEP) * CSC_MATRIX_BYTES,
	      "two rows for every matrix");
STATIC_ASSERT(YCC_ONE == LUMA_ONE && YCC_K13_709_FULL == LUMA_K13 && YCC_K22_709_FULL == LUMA_K22 &&
		      YCC_K23_709_FULL == LUMA_K23 && YCC_K32_709_FULL == LUMA_K32,
	      "BT.709 full range is the inverse of the luma form");

/* the form in work, for the functions below (one byte: XDATA is short in DP images) */
static uint8_t XDATA csc_form;

/* ycc_row() - the matrix of a YCbCr input, else of the luma form (range: in the codes) */
static uint8_t ycc_row(void)
{
	uint8_t form = csc_form;

	if ((form & COLOUR_CSC_YCC) == 0u)
		form = COLOUR_CSC_YCC_709;
	return (uint8_t)((form & COLOUR_CSC_YCC) / CSC_YCC_STEP - CSC_YCC_FIRST +
			 (form & COLOUR_CSC_EXPAND));
}

/* csc_codes_of() - offset and gain of the form */
static const uint8_t CODE *csc_codes_of(void)
{
	if ((csc_form & COLOUR_CSC_EXPAND) == 0u)
		return csc_unity;
	return (csc_form & COLOUR_CSC_YCC) != 0u ? csc_black : csc_expand;
}

/* matrix_load() - the matrix of the form */
static void matrix_load(void)
{
	uint8_t row = ycc_row();
	uint8_t i;

	for (i = 0u; i < CSC_MATRIX_BYTES; i++)
		reg_wr((uint16_t)(COLOR_CSC_K11_HI_REG + i), csc_matrix[row][i]);
}

/* code_load() - offsets and gains of the form, before them the matrix of a YCbCr input */
static void code_load(void)
{
	const uint8_t CODE *code = csc_codes_of();
	uint16_t reg = COLOR_CSC_R_OFS_HI_REG;
	uint8_t i;

	if ((csc_form & COLOUR_CSC_YCC) != 0u)
		matrix_load();
	for (i = 0u; i < CSC_CHANNELS + CSC_CHANNELS; i++) {
		if (i == CSC_CHANNELS)
			code += CSC_CODE_GAIN;
		reg_wr(reg++, *code);
		reg_wr(reg++, code[CSC_CODE_OFS_LO]);
	}
}

void colour_csc_prepare(uint8_t form) BANKED
{
	csc_form = form;
	if (!reg_ftest(COLOR_CSC_CTRL_YCC2RGB_EN))
		code_load();
	/* the luma form runs: it has its tables, and a load would turn the first block off */
	if ((form & COLOUR_CSC_LUMA) == 0u || reg_ftest(COLOR_YCC_CTRL_RGB2YCC_EN))
		return;
	ycc_load();
	matrix_load();
}

void colour_csc_first(uint8_t form) BANKED
{
	/*
	 * the shift acts at once, the enable may wait in the double buffer: the shift stays on, a
	 * conversion that is off ignores it
	 */
	uint8_t ctrl = COLOR_YCC_CTRL_CB_CR_OUT_SHIFT_ADD_2048;

	if ((form & COLOUR_CSC_LUMA) != 0u)
		ctrl |= COLOR_YCC_CTRL_RGB2YCC_EN_ON;
	reg_wr(COLOR_YCC_CTRL_REG, ctrl);
	/* another input only, so not under a picture: what a write there does is not known */
	ctrl = (form & COLOUR_CSC_HALF) != 0u ? COLOR_CHROMA_CTRL_TR422TO444_EN_PATH0_ON : 0u;
	if (reg_rd(COLOR_CHROMA_CTRL_REG) != ctrl)
		reg_wr(COLOR_CHROMA_CTRL_REG, ctrl);
}

/* csc_other() - the second block runs with other codes, or with the matrix of another input */
static bool csc_other(void)
{
	if (reg_rd(COLOR_CSC_R_OFS_LO_REG) != csc_codes_of()[CSC_CODE_OFS_LO])
		return true;
	if ((csc_form & COLOUR_CSC_YCC) == 0u)
		return false;
	return reg_rd(COLOR_CSC_K13_HI_REG) != csc_matrix[ycc_row()][CSC_MATRIX_K13_HI];
}

void colour_csc_set(uint8_t form) BANKED
{
	uint8_t ctrl = REG_FIELDS_OFF;

	csc_form = form;
	/*
	 * Order (P14.AC-B7 before P14.A1): offsets and gains, then the control byte. The
	 * codes are here already, unless the block runs with other ones
	 */
	if (form != 0u) {
		if (csc_other())
			code_load();
		/* RGB: identity matrix, the clamps off (no offset channel) */
		ctrl = COLOR_CSC_CTRL_REPLACE_MATRIX_EN_IDENTITY | COLOR_CSC_CTRL_YCC2RGB_EN_ON;
		/* the clamp of the matrix takes the mid-scale off Cb and Cr */
		if ((form & (COLOUR_CSC_LUMA | COLOUR_CSC_YCC)) != 0u)
			ctrl = COLOR_CSC_CTRL_CB_CR_CLAMP_ON | COLOR_CSC_CTRL_YCC2RGB_EN_ON;
	}
	reg_wr(COLOR_CSC_CTRL_REG, ctrl);
}
