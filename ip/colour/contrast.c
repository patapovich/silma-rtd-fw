// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Contrast and the colour preset (ip/colour/contrast.h, design:colour "Contrast", "Colour
 * presets"): one gain code from the Contrast setting, less the part the preset takes off a channel;
 * with the user colours the black levels in the offset stage behind it.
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

/* interface code in the free bits of the port byte lo_b: the stage off, no code */
#define GAIN_OFF 0x01u

/* the port bytes */
static struct {
	uint8_t r; /* bits 11:4 */
	uint8_t g;
	uint8_t b;
	uint8_t lo_rg;
	uint8_t lo_b; /* or GAIN_OFF */
} IDATA gain;         /* DEBUG DP images have no XDATA left */

STATIC_ASSERT((COLOR_GAIN_LO_B_B_MASK & GAIN_OFF) == 0u, "no gain code looks like the stage off");

#if SILMA_COLOUR_USER
#define CUT_AREA XDATA

uint8_t XDATA colour_user[COLOUR_USER_VALUES];

struct colour_white XDATA colour_white; /* of the preset in use */

/*
 * the offset stage: its port bytes (R, G, B bits 9:2, then the low bits of all), whether a black
 * level is set, and whether the stage was turned on before
 */
static struct {
	uint8_t hi[COLOUR_PRESET_CHANNELS];
	uint8_t lo;
	uint8_t on;
	uint8_t was;
} XDATA ofs;

/* the offset code of black level 0 (one value = one code): its low bits are 0 */
#define OFS_MIN       (COLOUR_OFS_ZERO - CONTRAST_BLACK_ZERO)
#define OFS_LO_MASK   ((1u << COLOUR_OFS_HI_SHIFT) - 1u)
#define OFS_VALUE_MAX U8_MAX
STATIC_ASSERT((OFS_MIN & OFS_LO_MASK) == 0u && OFS_MIN + OFS_VALUE_MAX <= COLOUR_OFS_MAX,
	      "a black level gives its low bits unchanged and fits the code");
STATIC_ASSERT(COLOR_OFS_LO_R_SHIFT - COLOR_OFS_LO_G_SHIFT == COLOUR_OFS_HI_SHIFT &&
		      COLOR_OFS_LO_G_SHIFT - COLOR_OFS_LO_B_SHIFT == COLOUR_OFS_HI_SHIFT,
	      "the low bits of the channels follow each other");

/* the cuts of @preset; the offset bytes of the user colours, none for another preset */
static const uint8_t XDATA *cuts_of(uint8_t preset)
{
	uint8_t i;
	uint8_t v;

	ofs.on = 0u;
	ofs.lo = 0u;
	for (i = 0u; i < COLOUR_PRESET_CHANNELS; i++) {
		if (preset != COLOUR_PRESET_USER) {
			colour_white.cut[i] = preset_cut[preset][i];
			colour_white.black[i] = 0u;
			continue;
		}
		colour_white.cut[i] = colour_user[i];
		v = colour_user[COLOUR_USER_BLACK + i];
		colour_white.black[i] = v;
		ofs.on |= v;
		v ^= CONTRAST_BLACK_ZERO;
		ofs.hi[i] =
			(uint8_t)((OFS_MIN >> COLOUR_OFS_HI_SHIFT) + (v >> COLOUR_OFS_HI_SHIFT));
		ofs.lo = (uint8_t)((ofs.lo << COLOUR_OFS_HI_SHIFT) | (v & OFS_LO_MASK));
	}
	ofs.lo <<= COLOR_OFS_LO_B_SHIFT;
	return colour_white.cut;
}

/* the same white behind the table of @form */
#define table_cuts(form) colour_gamma_cuts(colour_white.cut, form)

/* the white and the black levels are in the matrix: the Contrast alone is left for the gains */
static bool gain_alone(void)
{
	if (colour_white.in_matrix == 0u)
		return false;
	ofs.on = 0u;
	gain.r = gain.b;
	gain.g = gain.b;
	gain.lo_rg = 0u;
	gain.lo_b = 0u;
	return true;
}

/* the prepared black levels; nothing for a preset while the stage is off: the blank is short */
static void ofs_write(void)
{
	uint8_t i;

	if (ofs.on == 0u) {
		if (ofs.was != 0u)
			reg_fwr_name(COLOR_PROC_CTRL_BRI_ENABLE, COLOR_PROC_CTRL_BRI_ENABLE_OFF);
		ofs.was = 0u;
		return;
	}
	(void)(REG_CONST_CHECK(COLOR_OFS_R_PORT_ADDR != COLOR_CB_DATA_REG) +
	       REG_CONST_CHECK(COLOR_OFS_LO_PORT_ADDR != COLOR_CB_DATA_REG));
	reg_wr(COLOR_CB_IDX_REG, COLOR_OFS_R_INDEX);
	for (i = 0u; i < COLOUR_PRESET_CHANNELS; i++)
		reg_wr(COLOR_CB_DATA_REG, ofs.hi[i]);
	reg_wr(COLOR_CB_IDX_REG, COLOR_OFS_LO_INDEX);
	reg_wr(COLOR_CB_DATA_REG, ofs.lo);
	reg_fwr_name(COLOR_PROC_CTRL_BRI_ENABLE, COLOR_PROC_CTRL_BRI_ENABLE_ON);
	ofs.was = 1u;
}
#else
#define CUT_AREA         CODE
#define cuts_of(preset)  (preset_cut[preset])
#define table_cuts(form) ((void)(form)) /* no tables in these images */
#define gain_alone()     false
#define ofs_write()      ((void)0)
#endif

void colour_contrast_prepare(uint8_t setting, uint8_t preset, uint8_t form) BANKED
{
	const uint8_t CUT_AREA *cut = cuts_of(preset);
	uint16_t g; /* the gain code of a channel x 16: its two bytes hold the two port parts */

	gain.lo_b = GAIN_OFF;
	if (setting == CONTRAST_UNITY && preset == COLOUR_PRESET_NATIVE)
		return;
	table_cuts(form);
	/* the code before the cut waits in the blue byte: no register is left for it */
	gain.b = (uint8_t)(CONTRAST_HI_MIN + setting * CONTRAST_STEP_HI);
	if (gain_alone())
		return;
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
	ofs_write();
	if (gain.lo_b == GAIN_OFF) {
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
