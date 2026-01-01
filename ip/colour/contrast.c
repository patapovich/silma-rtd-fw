// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The Contrast setting (ip/colour/contrast.h, design:colour "Contrast"): one gain code for the
 * three channels, a whole high byte a step, so the low bits stay 0.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour_contrast.h"
#include "ip/colour/colour_pipe.h"
#include "ip/colour/contrast.h"

/* colour.contrast: the gain code's high byte at setting 0 */
#define CONTRAST_HI_MIN \
	((COLOUR_GAIN_UNITY >> COLOUR_GAIN_HI_SHIFT) - CONTRAST_UNITY * CONTRAST_STEP_HI)

STATIC_ASSERT(CONTRAST_HI_MIN + CONTRAST_SETTING_MAX * CONTRAST_STEP_HI <=
		      (COLOUR_GAIN_MAX >> COLOUR_GAIN_HI_SHIFT),
	      "the highest setting fits the high byte of the gain code");

void colour_contrast(uint8_t setting) BANKED
{
	uint8_t hi;

	if (setting == CONTRAST_UNITY) {
		reg_fwr_name(COLOR_PROC_CTRL_CTS_ENABLE, COLOR_PROC_CTRL_CTS_ENABLE_OFF);
		return;
	}
	hi = (uint8_t)(CONTRAST_HI_MIN + setting * CONTRAST_STEP_HI);
	(void)(REG_CONST_CHECK(COLOR_GAIN_R_PORT_ADDR != COLOR_CB_DATA_REG) +
	       REG_CONST_CHECK(COLOR_GAIN_LO_RG_PORT_ADDR != COLOR_CB_DATA_REG));
	reg_wr(COLOR_CB_IDX_REG, COLOR_GAIN_R_INDEX); /* the index steps up per data byte */
	reg_wr(COLOR_CB_DATA_REG, hi);
	reg_wr(COLOR_CB_DATA_REG, hi);
	reg_wr(COLOR_CB_DATA_REG, hi);
	reg_wr(COLOR_CB_IDX_REG, COLOR_GAIN_LO_RG_INDEX);
	reg_wr(COLOR_CB_DATA_REG, REG_FIELDS_OFF);
	reg_wr(COLOR_CB_DATA_REG, REG_FIELDS_OFF);
	reg_fwr_name(COLOR_PROC_CTRL_CTS_ENABLE, COLOR_PROC_CTRL_CTS_ENABLE_ON);
}
