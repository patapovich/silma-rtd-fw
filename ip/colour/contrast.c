// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Contrast and the colour preset (ip/colour/contrast.h, design:colour "Contrast", "Colour
 * presets"): one gain code from the Contrast setting, less the part the preset takes off a channel.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour_contrast.h"
#include "ip/colour/colour_pipe.h"
#include "ip/colour/colour_presets.h"
#include "ip/colour/contrast.h"
#include "ip/colour/srgb.h"

/* colour.contrast: the gain code's high byte at setting 0 */
#define CONTRAST_HI_MIN \
	((COLOUR_GAIN_UNITY >> COLOUR_GAIN_HI_SHIFT) - CONTRAST_UNITY * CONTRAST_STEP_HI)

STATIC_ASSERT(CONTRAST_HI_MIN + CONTRAST_SETTING_MAX * CONTRAST_STEP_HI <=
		      (COLOUR_GAIN_MAX >> COLOUR_GAIN_HI_SHIFT),
	      "the highest setting fits the high byte of the gain code");

/* the high byte @hi of the gain code (low bits 0) less the part @cut, x 16 */
#define PRESET_GAIN(hi, cut) ((uint16_t)((hi) * COLOUR_PRESET_CUT_ONE - (uint16_t)(hi) * (cut)))

/* sRGB: its white is in the chain of ip/colour/srgb.c; an image without the chain shows Neutral */
#if COLOUR_SRGB_IMAGE
#define PRESET_CUT_SRGB COLOUR_PRESET_CUT_NATIVE
#else
#define PRESET_CUT_SRGB COLOUR_PRESET_CUT_NEUTRAL
#endif

static const uint8_t CODE preset_cut[COLOUR_PRESETS][COLOUR_PRESET_CHANNELS] = {
	COLOUR_PRESET_CUT_NATIVE, COLOUR_PRESET_CUT_NEUTRAL, COLOUR_PRESET_CUT_WARM,
	COLOUR_PRESET_CUT_COOL,   PRESET_CUT_SRGB,
};

void colour_contrast(uint8_t setting, uint8_t preset) BANKED
{
	const uint8_t CODE *cut = preset_cut[preset];
	uint8_t hi;
	uint8_t lo;
	uint16_t g; /* the gain code of a channel x 16: its two bytes hold the two port parts */

	if (setting == CONTRAST_UNITY && preset == COLOUR_PRESET_NATIVE) {
		reg_fwr_name(COLOR_PROC_CTRL_CTS_ENABLE, COLOR_PROC_CTRL_CTS_ENABLE_OFF);
		return;
	}
	hi = (uint8_t)(CONTRAST_HI_MIN + setting * CONTRAST_STEP_HI);
	(void)(REG_CONST_CHECK(COLOR_GAIN_R_PORT_ADDR != COLOR_CB_DATA_REG) +
	       REG_CONST_CHECK(COLOR_GAIN_LO_RG_PORT_ADDR != COLOR_CB_DATA_REG));
	reg_wr(COLOR_CB_IDX_REG, COLOR_GAIN_R_INDEX); /* the index steps up per data byte */
	/* the red code: its low bits wait for those of the green one */
	g = PRESET_GAIN(hi, *cut);
	reg_wr(COLOR_CB_DATA_REG, HI8(g));
	lo = LO8(g) & COLOR_GAIN_LO_RG_R_MASK;
	g = PRESET_GAIN(hi, *++cut);
	reg_wr(COLOR_CB_DATA_REG, HI8(g));
	lo |= REG_VFROM(LO8(g), COLOR_GAIN_LO_RG_R_SHIFT);
	g = PRESET_GAIN(hi, *++cut);
	reg_wr(COLOR_CB_DATA_REG, HI8(g));
	reg_wr(COLOR_CB_IDX_REG, COLOR_GAIN_LO_RG_INDEX);
	reg_wr(COLOR_CB_DATA_REG, lo);
	reg_wr(COLOR_CB_DATA_REG, LO8(g) & COLOR_GAIN_LO_B_B_MASK);
	reg_fwr_name(COLOR_PROC_CTRL_CTS_ENABLE, COLOR_PROC_CTRL_CTS_ENABLE_ON);
}
