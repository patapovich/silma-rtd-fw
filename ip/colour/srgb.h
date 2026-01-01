/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The colour preset sRGB in linear light (spec/colour/curves.tsv, spec/colour/matrices.tsv,
 * design:colour "Colour presets"): input gamma (sRGB code to light), 3x3 matrix (sRGB primaries
 * and D65 to the panel), output gamma (light to the panel code). Owner: svc/svc_disp_pic.c; the
 * only writer of these stages but the DEBUG proof command (ip/colour/colour.h). Display power
 * group up. Main context only.
 */
#ifndef SILMA_IP_COLOUR_SRGB_H
#define SILMA_IP_COLOUR_SRGB_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* DEBUG DP images have no room for the chain: the preset sRGB shows as Neutral there */
#if SILMA_DEBUG && SILMA_DP
#define COLOUR_SRGB_IMAGE 0
#else
#define COLOUR_SRGB_IMAGE 1
#endif

/**
 * colour_srgb_load() - the next part of the tables and the matrix, the three stages left off
 * @preset: enum of ip/colour/colour_presets.h; nothing is done for another one than sRGB
 * @again: start over when all is loaded (a new show: the chip may have lost the tables); the
 *         stages go off: only while no picture is shown
 *
 * Nothing to do while they are in place. The stages are off, so a shown picture does not change.
 * One part takes up to 2 ms.
 *
 * Context: main; BANKED.
 * Return: true while more parts are left.
 */
bool colour_srgb_load(uint8_t preset, bool again) BANKED;

/**
 * colour_srgb_set() - the three stages on or off
 * @preset: sRGB turns them on once colour_srgb_load() is through, any other one turns them off and
 * forgets the tables, the next load writes them again
 *
 * No write when nothing changes, so stages the DEBUG command turned on stay. The enables act at
 * once: with a picture shown, call it in the vertical blank.
 *
 * Context: main; BANKED.
 */
void colour_srgb_set(uint8_t preset) BANKED;

/**
 * colour_srgb_matrix() - the matrix values, for colour_srgb_load() only; the stage stays off
 *
 * Context: main; BANKED. Return: false when the port does not answer.
 */
bool colour_srgb_matrix(void) BANKED;

#endif /* SILMA_IP_COLOUR_SRGB_H */
