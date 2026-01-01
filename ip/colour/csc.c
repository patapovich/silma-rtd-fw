// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Colour space conversion block verbs (ip/colour/csc.h, design:range). The block sits in the
 * display domain after the scale-up. With the identity matrix it takes each 12-bit channel,
 * adds the offset (in sixteenths of a step), multiplies by the gain (1024 = 1.0), rounds to a
 * whole step and clamps to 12 bits (register text of a sibling chip and belief until the
 * bench proof). The codes come from spec/colour/range.tsv (ip/colour/colour_range.h).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour_range.h"
#include "ip/colour/csc.h"

/* the high gain byte: gain bit 0 in its bit 7, gain bits 10:9 in its bits 1:0 */
#define CSC_GAIN_HI(F_LOW, F_TOP)                \
	((uint8_t)(REG_VPUT(F_LOW, RANGE_GAIN) | \
		   REG_VPUT(F_TOP, REG_VFROM(RANGE_GAIN, RANGE_GAIN_HI_SHIFT))))

void colour_csc_expand(bool on) BANKED
{
	if (!on) {
		reg_wr_byte(COLOR_CSC_CTRL,
			    COLOR_CSC_CTRL_REPLACE_MATRIX_EN_OFF | COLOR_CSC_CTRL_YCC2RGB_EN_OFF);
		return;
	}
	/*
	 * Order (P14.AC-B7 before P14.A1): the offsets and gains while the block is still
	 * off or still runs on the same codes, then the control byte, so the block never computes
	 * with half-written codes. The same offset on every channel: minus the black level 16,
	 * plus the rounding bias
	 */
	reg_wr_byte(COLOR_CSC_R_OFS_HI, HI8(RANGE_OFFSET));
	reg_wr_byte(COLOR_CSC_R_OFS_LO, LO8(RANGE_OFFSET));
	reg_wr_byte(COLOR_CSC_G_OFS_HI, HI8(RANGE_OFFSET));
	reg_wr_byte(COLOR_CSC_G_OFS_LO, LO8(RANGE_OFFSET));
	reg_wr_byte(COLOR_CSC_B_OFS_HI, HI8(RANGE_OFFSET));
	reg_wr_byte(COLOR_CSC_B_OFS_LO, LO8(RANGE_OFFSET));
	/* the same gain 255 / 219 on every channel */
	reg_wr_byte(COLOR_CSC_R_GAIN_HI, CSC_GAIN_HI(COLOR_CSC_R_GAIN_HI_YCC2RGB_R_GAIN_B7_7,
						     COLOR_CSC_R_GAIN_HI_YCC2RGB_R_GAIN_B1_0));
	reg_wr_byte(COLOR_CSC_R_GAIN_LO, REG_VFROM(RANGE_GAIN, RANGE_GAIN_LO_SHIFT));
	reg_wr_byte(COLOR_CSC_G_GAIN_HI, CSC_GAIN_HI(COLOR_CSC_G_GAIN_HI_YCC2RGB_G_GAIN_B7_7,
						     COLOR_CSC_G_GAIN_HI_YCC2RGB_G_GAIN_B1_0));
	reg_wr_byte(COLOR_CSC_G_GAIN_LO, REG_VFROM(RANGE_GAIN, RANGE_GAIN_LO_SHIFT));
	reg_wr_byte(COLOR_CSC_B_GAIN_HI, CSC_GAIN_HI(COLOR_CSC_B_GAIN_HI_YCC2RGB_B_GAIN_B7_7,
						     COLOR_CSC_B_GAIN_HI_YCC2RGB_B_GAIN_B1_0));
	reg_wr_byte(COLOR_CSC_B_GAIN_LO, REG_VFROM(RANGE_GAIN, RANGE_GAIN_LO_SHIFT));
	/* identity matrix and the block on; the clamps stay off (RGB has no offset channel) */
	reg_wr_byte(COLOR_CSC_CTRL,
		    COLOR_CSC_CTRL_REPLACE_MATRIX_EN_IDENTITY | COLOR_CSC_CTRL_YCC2RGB_EN_ON);
}
