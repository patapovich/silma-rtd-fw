// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The user colours (spec/ddcci/README.md "User colours", design:colour "User colours"): how a gain,
 * a black level and a colour temperature change the values of the settings store, what a colour
 * preset answers for them, and the codes of VCP 0x72. It keeps no value itself. Main context only;
 * BANKED entries called by svc/svc_set.c and svc/svc_ddcci.c, calls nothing. Code bank 7.
 */
#include "ip/colour/colour_contrast.h"
#include "ip/colour/colour_presets.h"
#include "ip/colour/colour_srgb.h" /* COLOUR_GAMMA_* */
#include "ip/colour/contrast.h"
#include "lib/settings_values.h"
#include "svc/svc_vcp.h"

#if SILMA_COLOUR_USER

static const uint8_t CODE preset_temp[COLOUR_PRESETS] = COLOUR_PRESET_TEMPS;

static const uint8_t CODE temp_cut[][COLOUR_PRESET_CHANNELS] = COLOUR_TEMP_CUTS;
STATIC_ASSERT(sizeof(temp_cut) == (COLOUR_TEMP_MAX - COLOUR_TEMP_MIN + 1u) * COLOUR_PRESET_CHANNELS,
	      "a row for every colour temperature");

/* CALIBRATED counts as Native here: it has no gain cut and no colour temperature of its own */
#define SEED(preset) ((preset) < COLOUR_PRESETS ? (preset) : COLOUR_PRESET_NATIVE)

/* the gains of the presets (sRGB: its white is in its matrix) */
static const uint8_t CODE seed_cut[COLOUR_PRESETS][COLOUR_PRESET_CHANNELS] = {
	COLOUR_PRESET_CUT_NATIVE, COLOUR_PRESET_CUT_NEUTRAL, COLOUR_PRESET_CUT_WARM,
	COLOUR_PRESET_CUT_COOL,   COLOUR_PRESET_CUT_NATIVE,
};

STATIC_ASSERT(SV_GAIN_BLUE - SV_GAIN_RED + 1u == COLOUR_PRESET_CHANNELS &&
		      SV_BLACK_BLUE - SV_BLACK_RED + 1u == COLOUR_PRESET_CHANNELS,
	      "red, green and blue follow each other in the store");

uint8_t svc_vcp_preset(uint8_t id, uint8_t preset) BANKED
{
	if (id == SV_COLOUR_TEMP)
		return preset_temp[SEED(preset)];
	if (id >= SV_BLACK_RED)
		return CONTRAST_BLACK_ZERO;
	return (uint8_t)(U8_MAX - seed_cut[SEED(preset)][id - SV_GAIN_RED]);
}

void svc_vcp_user(uint8_t XDATA *live, uint8_t id, uint8_t v) BANKED
{
	uint8_t i;
	uint8_t preset = live[SV_COLOUR];

	if (preset != COLOUR_PRESET_USER) {
		preset = SEED(preset);
		/* the first change moves one value, not the whole picture */
		for (i = 0u; i < COLOUR_PRESET_CHANNELS; i++) {
			live[SV_GAIN_RED + i] = (uint8_t)(U8_MAX - seed_cut[preset][i]);
			live[SV_BLACK_RED + i] = CONTRAST_BLACK_ZERO;
		}
		live[SV_COLOUR_TEMP] = preset_temp[preset];
		live[SV_COLOUR] = COLOUR_PRESET_USER;
	}
	live[id] = v;
	if (id != SV_COLOUR_TEMP)
		return;
	v -= COLOUR_TEMP_MIN;
	for (i = 0u; i < COLOUR_PRESET_CHANNELS; i++)
		live[SV_GAIN_RED + i] = (uint8_t)(U8_MAX - temp_cut[v][i]);
}

/*
 * the value of VCP 0x72: the low byte is the kind: an absolute gamma, the high byte
 * gamma x 100 - 100; relative to the display's own, high byte 0 = no change; no gamma correction
 */
#define GAMMA_ABSOLUTE 0u /* MCCS 2.2 "White absolute adjustment" */
#define GAMMA_RELATIVE 4u /* MCCS 2.2 "White relative adjustment" */
#define GAMMA_DISABLED 5u /* MCCS 2.2 "Disable all gamma correction in display" */

/* the high byte of the absolute choices, from COLOUR_GAMMA_LOW on; sRGB answers as 2.2 */
static const uint8_t CODE gamma_abs[COLOUR_GAMMA_SRGB] = {
	COLOUR_GAMMA_LOW_VCP,
	COLOUR_GAMMA_MID_VCP,
	COLOUR_GAMMA_HIGH_VCP,
	COLOUR_GAMMA_MID_VCP,
};

uint16_t svc_vcp_gamma_get(uint8_t choice) BANKED
{
	if (choice == COLOUR_GAMMA_NATIVE)
		return GAMMA_DISABLED;
	return U16(gamma_abs[choice - COLOUR_GAMMA_LOW], GAMMA_ABSOLUTE);
}

uint8_t svc_vcp_gamma_choice(uint16_t v) BANKED
{
	uint8_t i;

	if (LO8(v) == GAMMA_DISABLED || v == GAMMA_RELATIVE)
		return COLOUR_GAMMA_NATIVE;
	if (LO8(v) != GAMMA_ABSOLUTE)
		return SV_NONE;
	for (i = COLOUR_GAMMA_LOW; i < COLOUR_GAMMA_SRGB; i++)
		if (gamma_abs[i - COLOUR_GAMMA_LOW] == HI8(v))
			return i;
	return SV_NONE;
}

#endif /* SILMA_COLOUR_USER */
