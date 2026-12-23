// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The Sharpness steps (ip/colour/sharp.h, design:colour "Sharpness"): the edge peaking alone. The
 * texture and vertical parts change a one-code ramp and the clamps are not modelled, so they stay
 * off with every step.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour_sharp.h"
#include "ip/colour/sharp.h"

STATIC_ASSERT(!SHARP_OFF && !SHARP_SETTING_DEFAULT, "sharpness setting zero = off");

void colour_sharp(uint8_t step) BANKED
{
	uint8_t gain;

	if (step == SHARP_OFF) {
		/*
		 * The enable is never cleared: doing so under a picture can leave the peaked lane
		 * (green for RGB) at one held level until the block is on again
		 *. On with every part off passes the picture unchanged, the
		 * state of the factory firmware; a block that no step
		 * turned on keeps its reset values.
		 */
		if (reg_ftest(COLOR_SHP_CTRL0_REG_SHARP_EN)) {
			reg_wr(COLOR_SHP_CTRL1_REG, REG_FIELDS_OFF);
			reg_wr_byte(COLOR_SHP_CTRL0, COLOR_SHP_CTRL0_REG_SHARP_EN_ON);
		}
		return;
	}
	/* the gain doubles from step to step */
	gain = (uint8_t)(SHARP_GAIN_FIRST << (uint8_t)(step - 1u));
	reg_fwr_rt(COLOR_SHP_EDGE_GAIN_POS_REG_EDGE_GAIN_POS, gain);
	reg_fwr_rt(COLOR_SHP_EDGE_GAIN_NEG_REG_EDGE_GAIN_NEG, gain);
	reg_wr(COLOR_SHP_CTRL1_REG, REG_FIELDS_OFF);
	reg_wr_byte(COLOR_SHP_CTRL0,
		    COLOR_SHP_CTRL0_REG_SHARP_EN_ON | COLOR_SHP_CTRL0_REG_EDGE_PEAKING_EN_ON);
}
