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

/**
 * colour_contrast_prepare() - the gain codes of a Contrast setting and a colour preset
 * @setting: 0 .. CONTRAST_SETTING_MAX
 * @preset: below COLOUR_PRESETS; COLOUR_PRESET_NATIVE with @setting CONTRAST_UNITY:
 * the stage off, the picture passes exactly
 *
 * Computed only, no register is written: before the blank, which is short at 60 Hz.
 *
 * Context: main; BANKED: code bank 5.
 */
void colour_contrast_prepare(uint8_t setting, uint8_t preset) BANKED;

/**
 * colour_contrast() - the prepared codes to the gain stage
 *
 * The codes of the three channels, then the stage bit. Every byte acts at the next pixel while the
 * stage is on: with a picture shown, call it in the vertical blank.
 *
 * Context: main; BANKED: code bank 5.
 */
void colour_contrast(void) BANKED;

#endif
