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

/* the port bytes; colour_contrast_prepare() sets the red one to 0 for the stage off: no code */
static struct {
	uint8_t r; /* bits 11:4 */
	uint8_t g;
	uint8_t b;
	uint8_t lo_rg;
	uint8_t lo_b;
} IDATA gain; /* DEBUG DP images have no XDATA left */

STATIC_ASSERT(CONTRAST_HI_MIN > 0, "a gain code never has a high byte 0");

void colour_contrast_prepare(uint8_t setting, uint8_t preset) BANKED
{
	const uint8_t CODE *cut = preset_cut[preset];
	uint16_t g; /* the gain code of a channel x 16: its two bytes hold the two port parts */

	gain.r = 0u;
	if (setting == CONTRAST_UNITY && preset == COLOUR_PRESET_NATIVE)
		return;
	/* the code before the cut waits in the blue byte: no register is left for it */
	gain.b = (uint8_t)(CONTRAST_HI_MIN + setting * CONTRAST_STEP_HI);
	g = PRESET_GAIN(gain.b, *cut);
	gain.r = HI8(g);
	/* the low bits of red and green share a byte */
	gain.lo_rg = LO8(g) & COLOR_GAIN_LO_RG_R_MASK;
	cut++;
	g = PRESET_GAIN(gain.b, *cut);
	gain.g = HI8(g);
	gain.lo_rg |= REG_VFROM(LO8(g), COLOR_GAIN_LO_RG_R_SHIFT);
	cut++;
	g = PRESET_GAIN(gain.b, *cut);
	gain.b = HI8(g);
	gain.lo_b = LO8(g) & COLOR_GAIN_LO_B_B_MASK;
}

void colour_contrast(void) BANKED
{
	if (gain.r == 0u) {
		reg_fwr_name(COLOR_PROC_CTRL_CTS_ENABLE, COLOR_PROC_CTRL_CTS_ENABLE_OFF);
		return;
	}
	(void)(REG_CONST_CHECK(COLOR_GAIN_R_PORT_ADDR != COLOR_CB_DATA_REG) +
	       REG_CONST_CHECK(COLOR_GAIN_LO_RG_PORT_ADDR != COLOR_CB_DATA_REG));
	reg_wr(COLOR_CB_IDX_REG, COLOR_GAIN_R_INDEX); /* the index steps up per data byte */
	reg_wr(COLOR_CB_DATA_REG, gain.r);
	reg_wr(COLOR_CB_DATA_REG, gain.g);
	reg_wr(COLOR_CB_DATA_REG, gain.b);
	reg_wr(COLOR_CB_IDX_REG, COLOR_GAIN_LO_RG_INDEX);
	reg_wr(COLOR_CB_DATA_REG, gain.lo_rg);
	reg_wr(COLOR_CB_DATA_REG, gain.lo_b);
	reg_fwr_name(COLOR_PROC_CTRL_CTS_ENABLE, COLOR_PROC_CTRL_CTS_ENABLE_ON);
}
