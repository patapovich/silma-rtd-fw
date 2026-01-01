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
 * The user colours (preset COLOUR_PRESET_USER, live only): what the red, green and blue channel
 * lose of their gain code in 1 / COLOUR_PRESET_CUT_ONE, then their black levels XOR
 * CONTRAST_BLACK_ZERO: the zero of the cleared memory is the picture of the preset Native. Written
 * by svc/svc_vcp.c.
 */
/* index of the first black level */
#define COLOUR_USER_BLACK COLOUR_PRESET_CHANNELS
/* a cut and a black level of each channel */
#define COLOUR_USER_VALUES (2u * COLOUR_PRESET_CHANNELS)
extern uint8_t XDATA colour_user[COLOUR_USER_VALUES];
/* the gamma choice, COLOUR_GAMMA_* of ip/colour/colour_srgb.h, live only; written as colour_user[]
 */
extern uint8_t XDATA colour_user_gamma;

/**
 * struct colour_white - what colour_contrast_prepare() found last, for the stage behind the gains
 * @cut: what each channel loses of its gain code, as colour_user[]
 * @black: the black levels, as colour_user[]; 0 = none
 */
struct colour_white {
	uint8_t cut[COLOUR_PRESET_CHANNELS];
	uint8_t black[COLOUR_PRESET_CHANNELS];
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
