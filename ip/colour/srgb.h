/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The tables of the display colour stages (spec/colour/curves.tsv, spec/colour/matrices.tsv):
 * - the colour preset sRGB in linear light (design:colour "Colour presets"): input gamma (code to
 *   light: sRGB, or the law of a gamma choice), 3x3 matrix (sRGB primaries and D65 to the panel),
 *   output gamma (light to the panel code);
 * - a gamma choice under every other preset (design:colour "Gamma"): the output gamma alone.
 * One set at a time, COLOUR_TABLES_* of ip/colour/colour_srgb.h. Owner: svc/svc_disp_pic.c; the
 * only writer of these stages but the DEBUG proof command (ip/colour/colour.h). Display power
 * group up. Main context only.
 */
#ifndef SILMA_IP_COLOUR_SRGB_H
#define SILMA_IP_COLOUR_SRGB_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* DEBUG DP images have no room: the preset sRGB shows as Neutral there, no gamma choice exists */
#if SILMA_DEBUG && SILMA_DP
#define COLOUR_SRGB_IMAGE 0
#else
#define COLOUR_SRGB_IMAGE 1
#endif

/* what colour_srgb_load() returns */
enum colour_load {
	COLOUR_LOAD_READY, /* the tables are in place, or none are wanted */
	COLOUR_LOAD_MORE,  /* more parts are left: call again */
	COLOUR_LOAD_CLEAR, /* other tables are in use: colour_srgb_set(COLOUR_TABLES_NONE) first */
};

/**
 * colour_srgb_load() - the next part of the tables, the stages left off
 * @form: COLOUR_TABLES_*; nothing is done for COLOUR_TABLES_NONE
 * @again: start over when all is loaded (a new show: the chip may have lost the tables); the
 *         stages go off: only while no picture is shown
 *
 * Nothing to do while they are in place. The tables have no second buffer, so tables in use are
 * not touched: the answer is COLOUR_LOAD_CLEAR. While parts are written the stages are off and a
 * shown picture does not change. One part takes up to 2 ms.
 *
 * Context: main; BANKED.
 * Return: enum colour_load.
 */
uint8_t colour_srgb_load(uint8_t form, bool again) BANKED;

/**
 * colour_srgb_set() - the stages of a form on, or all off
 * @form: turned on once colour_srgb_load() is through with it, nothing done before;
 * COLOUR_TABLES_NONE turns the stages off and forgets the tables, the next load writes them again
 *
 * No write when nothing changes, so stages the DEBUG command turned on stay. The enables act at
 * once: with a picture shown, call it in the vertical blank.
 *
 * Context: main; BANKED.
 */
void colour_srgb_set(uint8_t form) BANKED;

/**
 * colour_gamma_cuts() - the gain cuts of a white point for the table behind the gain stage
 * @cuts: the cut of each channel, COLOUR_PRESET_CHANNELS bytes, replaced
 * @form: COLOUR_TABLES_*; without a table alone nothing changes
 *
 * A table bends the gains with everything else; the new cuts give white the colour the old ones
 * give without the table.
 *
 * Context: main; BANKED.
 */
void colour_gamma_cuts(uint8_t XDATA *cuts, uint8_t form) BANKED;

/**
 * colour_srgb_matrix() - the matrix values, for colour_srgb_load() only; the stage stays off
 *
 * Context: main; BANKED. Return: false when the port does not answer.
 */
bool colour_srgb_matrix(void) BANKED;

#endif /* SILMA_IP_COLOUR_SRGB_H */
