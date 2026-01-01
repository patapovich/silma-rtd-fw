// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The user colours over DDC/CI (spec/ddcci/README.md "User colours", design:colour "User
 * colours"): VCP 0x16 / 0x18 / 0x1A gains, 0x6C / 0x6E / 0x70 black levels, 0x0B / 0x0C colour
 * temperature request, 0x72 gamma, 0x8A saturation, 0x90 hue, 0x08 colour defaults. Live only:
 * nothing is saved. Main context only; BANKED entries called by svc/svc_ddcci.c, calls nothing.
 * Code bank 7.
 */
#include "ip/colour/colour_contrast.h"
#include "ip/colour/colour_presets.h"
#include "ip/colour/colour_srgb.h" /* COLOUR_GAMMA_* */
#include "ip/colour/contrast.h"
#include "ip/colour/sathue.h"
#include "lib/settings_values.h"
#include "svc/svc_vcp.h"

#if SILMA_COLOUR_USER

static const uint8_t CODE preset_temp[COLOUR_PRESETS] = COLOUR_PRESET_TEMPS;

static const uint8_t CODE temp_cut[][COLOUR_PRESET_CHANNELS] = COLOUR_TEMP_CUTS;
STATIC_ASSERT(sizeof(temp_cut) == (COLOUR_TEMP_MAX - COLOUR_TEMP_MIN + 1u) * COLOUR_PRESET_CHANNELS,
	      "a row for every colour temperature");

/* the gains of the presets (sRGB: its white is in its matrix) */
static const uint8_t CODE seed_cut[COLOUR_PRESETS][COLOUR_PRESET_CHANNELS] = {
	COLOUR_PRESET_CUT_NATIVE, COLOUR_PRESET_CUT_NEUTRAL, COLOUR_PRESET_CUT_WARM,
	COLOUR_PRESET_CUT_COOL,   COLOUR_PRESET_CUT_NATIVE,
};

/* the codes of colour_user[], in its order */
static const uint8_t CODE user_code[COLOUR_USER_VALUES] = {
	VCP_VIDEO_GAIN_RED,        VCP_VIDEO_GAIN_GREEN,        VCP_VIDEO_GAIN_BLUE,
	VCP_VIDEO_BLACK_LEVEL_RED, VCP_VIDEO_BLACK_LEVEL_GREEN, VCP_VIDEO_BLACK_LEVEL_BLUE,
};

/* the last colour temperature request of the user colours, XOR COLOUR_TEMP_D65 */
static uint8_t XDATA user_temp;

/* the index of a code in colour_user[], COLOUR_USER_VALUES for another code */
static uint8_t user_index(uint8_t vcp)
{
	uint8_t i;

	for (i = 0u; i < COLOUR_USER_VALUES; i++)
		if (user_code[i] == vcp)
			break;
	return i;
}

/* the value of a code from its byte of colour_user[], and back */
static uint8_t user_swap(uint8_t i, uint8_t x)
{
	return i < COLOUR_USER_BLACK ? (uint8_t)(U8_MAX - x) : (uint8_t)(x ^ CONTRAST_BLACK_ZERO);
}

uint16_t svc_vcp_colour_get(uint8_t vcp, uint8_t preset) BANKED
{
	uint8_t i;
	uint8_t x = 0u;

	if (vcp == VCP_COLOUR_TEMPERATURE_INCREMENT)
		return U16(COLOUR_TEMP_INC, COLOUR_TEMP_INC);
	if (vcp == VCP_COLOUR_SATURATION)
		return U16(COLOUR_SATHUE_MAX, colour_user_sat ^ COLOUR_SATHUE_OFF);
	if (vcp == VCP_HUE)
		return U16(COLOUR_SATHUE_MAX, colour_user_hue ^ COLOUR_SATHUE_OFF);
	if (vcp == VCP_COLOUR_TEMPERATURE_REQUEST) {
		x = preset < COLOUR_PRESETS ? preset_temp[preset] :
					      (uint8_t)(user_temp ^ COLOUR_TEMP_D65);
		return U16(COLOUR_TEMP_MAX, x);
	}
	i = user_index(vcp);
	if (i == COLOUR_USER_VALUES)
		return 0u;
	if (preset >= COLOUR_PRESETS)
		x = colour_user[i];
	else if (i < COLOUR_USER_BLACK)
		x = seed_cut[preset][i];
	return U16(U8_MAX, user_swap(i, x));
}

uint8_t svc_vcp_colour_set(uint8_t vcp, uint8_t v, uint8_t preset) BANKED
{
	uint8_t i;
	uint8_t at = user_index(vcp);

	if (vcp == VCP_RESTORE_COLOUR_DEFAULTS) {
		if (v == 0u)
			return SV_NONE;
		for (i = 0u; i < COLOUR_USER_VALUES; i++)
			colour_user[i] = 0u;
		user_temp = 0u;
		colour_user_gamma = COLOUR_GAMMA_NATIVE;
		colour_user_sat = 0u;
		colour_user_hue = 0u;
		return COLOUR_PRESET_NEUTRAL;
	}
	if (vcp == VCP_COLOUR_SATURATION || vcp == VCP_HUE) {
		/* they go with every preset, which stays */
		if (v > COLOUR_SATHUE_MAX)
			v = COLOUR_SATHUE_MAX;
		v ^= COLOUR_SATHUE_OFF;
		if (vcp == VCP_HUE)
			colour_user_hue = v;
		else
			colour_user_sat = v;
		return preset;
	}
	if (at == COLOUR_USER_VALUES && vcp != VCP_COLOUR_TEMPERATURE_REQUEST)
		return SV_NONE;
	if (preset < COLOUR_PRESETS) {
		/* the first change moves one value, not the whole picture */
		for (i = 0u; i < COLOUR_PRESET_CHANNELS; i++) {
			colour_user[i] = seed_cut[preset][i];
			colour_user[COLOUR_USER_BLACK + i] = 0u;
		}
		user_temp = preset_temp[preset] ^ COLOUR_TEMP_D65;
	}
	if (at != COLOUR_USER_VALUES) {
		colour_user[at] = user_swap(at, v);
		return COLOUR_PRESET_USER;
	}
	if (v > COLOUR_TEMP_MAX)
		v = COLOUR_TEMP_MAX;
	if (v < COLOUR_TEMP_MIN)
		v = COLOUR_TEMP_MIN;
	user_temp = v ^ COLOUR_TEMP_D65;
	v -= COLOUR_TEMP_MIN;
	for (i = 0u; i < COLOUR_PRESET_CHANNELS; i++)
		colour_user[i] = temp_cut[v][i];
	return COLOUR_PRESET_USER;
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

uint16_t svc_vcp_gamma_get(void) BANKED
{
	if (colour_user_gamma == COLOUR_GAMMA_NATIVE)
		return GAMMA_DISABLED;
	return U16(gamma_abs[colour_user_gamma - COLOUR_GAMMA_LOW], GAMMA_ABSOLUTE);
}

bool svc_vcp_gamma_set(uint16_t v) BANKED
{
	uint8_t i;

	if (LO8(v) == GAMMA_DISABLED || v == GAMMA_RELATIVE) {
		colour_user_gamma = COLOUR_GAMMA_NATIVE;
		return true;
	}
	if (LO8(v) != GAMMA_ABSOLUTE)
		return false;
	for (i = COLOUR_GAMMA_LOW; i < COLOUR_GAMMA_SRGB; i++) {
		if (gamma_abs[i - COLOUR_GAMMA_LOW] == HI8(v)) {
			colour_user_gamma = i;
			return true;
		}
	}
	return false;
}

#endif /* SILMA_COLOUR_USER */
