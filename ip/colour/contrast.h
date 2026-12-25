/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Contrast and the colour preset in the display gain stage (spec/chip/rl6492/regs.tsv
 * COLOR_GAIN_*, spec/colour/contrast.tsv, spec/colour/matrices.tsv, design:colour "Contrast",
 * "Colour presets"). Owner: svc/svc_disp_pic.c; the only writer
 * of the gain codes but the DEBUG proof command (ip/colour/colour.h). Display power group up. Main
 * context only.
 */
#ifndef SILMA_IP_COLOUR_CONTRAST_H
#define SILMA_IP_COLOUR_CONTRAST_H

#include "port/compiler.h"
#include "lib/colour_image.h"
#include "ip/colour/colour_presets.h"

#if SILMA_COLOUR_USER
/*
 * The colour values the settings store hands over (spec/settings/values.tsv gain_red .. gamma),
 * each XOR its default: the zero of the cleared memory is the unchanged picture. The user colours
 * (preset COLOUR_PRESET_USER) are the first six: what the red, green and blue channel lose of
 * their gain code in 1 / COLOUR_PRESET_CUT_ONE, then their black levels XOR CONTRAST_BLACK_ZERO.
 * Saturation, hue (XOR COLOUR_SATHUE_OFF, ip/colour/sathue.h) and the gamma choice (COLOUR_GAMMA_*
 * of ip/colour/colour_srgb.h) go with every preset. Written by svc/svc_disp_pic.c.
 */
/* index of the first black level */
#define COLOUR_USER_BLACK COLOUR_PRESET_CHANNELS
/* a cut and a black level of each channel, then the values of every preset */
#define COLOUR_USER_SAT    (2u * COLOUR_PRESET_CHANNELS)
#define COLOUR_USER_HUE    (COLOUR_USER_SAT + 1u)
#define COLOUR_USER_GAMMA  (COLOUR_USER_HUE + 1u)
#define COLOUR_USER_VALUES (COLOUR_USER_GAMMA + 1u)
extern uint8_t XDATA colour_user[COLOUR_USER_VALUES];

/**
 * struct colour_white - what colour_contrast_prepare() found last, for the stage behind the gains
 * @cut: what each channel loses of its gain code, as colour_user[]
 * @black: the black levels, as colour_user[]; 0 = none
 * @in_matrix: the matrix has both (written by colour_sathue_plan()): neither is in the gain and
 * offset stages
 */
struct colour_white {
	uint8_t cut[COLOUR_PRESET_CHANNELS];
	uint8_t black[COLOUR_PRESET_CHANNELS];
	uint8_t in_matrix;
};

extern struct colour_white XDATA colour_white;
#endif

/**
 * colour_contrast_prepare() - the gain codes of a Contrast setting and a colour preset
 * @setting: 0 .. CONTRAST_SETTING_MAX
 * @preset: below COLOUR_PRESETS, or COLOUR_PRESET_USER in images with the user colours
 * (colour_user[] as it is now); COLOUR_PRESET_NATIVE with @setting CONTRAST_UNITY:
 * the stage off, the gain changes nothing
 * @form: the tables behind the gain stage, COLOUR_TABLES_* (colour_gamma_cuts())
 *
 * Computed only, no register is written: before the blank, which is short at 60 Hz.
 *
 * Context: main; BANKED: code bank 5.
 */
void colour_contrast_prepare(uint8_t setting, uint8_t preset, uint8_t form) BANKED;

/**
 * colour_contrast() - the prepared codes to the gain stage
 *
 * The codes of the three channels, then the stage bit; the user colours write the offset stage of
 * their black levels first, which every other preset turns off. Every byte acts at the next pixel
 * while the stage is on: with a picture shown, call it in the vertical
 * blank.
 *
 * Context: main; BANKED: code bank 5.
 */
void colour_contrast(void) BANKED;

#endif
