/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The tables of the display colour stages (spec/colour/curves.tsv):
 * - the colour preset sRGB in linear light (design:colour "Colour presets"): input gamma (code to
 *   light: sRGB, or the law of a gamma choice), output gamma (light to the panel code); the matrix
 *   between them is in ip/colour/sathue.c;
 * - a gamma choice under every other preset (design:colour "Gamma"): the output gamma alone;
 * - the preset Calibrated: a curve of its own for each channel from a stored table (design:colour
 *   "Calibrated"), the output gamma alone, in images with such a table (lib/calib_image.h); with a
 *   matrix the input gamma of sRGB, the table read at the signal code of the light behind it;
 * - an HDR signal (design:hdr): both tables of its transfer function, the panel's peak as white.
 * One set at a time, COLOUR_TABLES_* of ip/colour/colour_srgb.h. Owner: svc/svc_disp_pic.c; the
 * only writer of these stages but the DEBUG proof command (ip/colour/colour.h). Display power
 * group up. Main context only.
 */
#ifndef SILMA_IP_COLOUR_SRGB_H
#define SILMA_IP_COLOUR_SRGB_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */
#include "lib/calib_image.h"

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
	/* a stored table: this + the part that colour_srgb_points() has to get next */
	COLOUR_LOAD_POINTS,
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

#if SILMA_CALIB
/* a stored table: its points on one channel, the parts they come in, all red ones first */
#define COLOUR_CAL_POINTS      256u /* one for each 8-bit input */
#define COLOUR_CAL_PART_POINTS 8u   /* a part takes about as long as one of a curve */
#define COLOUR_CAL_PARTS       (COLOUR_CAL_POINTS / COLOUR_CAL_PART_POINTS)

/**
 * colour_srgb_points() - a part of a stored table, right after COLOUR_LOAD_POINTS + its number
 * @p: COLOUR_CAL_PART_POINTS values of 16 bits, high byte first; 0xFFFF = full drive
 *
 * Point i is the output for the 8-bit input i; between two points the curve is a straight line. A
 * form with a matrix takes parts more than once: colour_srgb_load() names each.
 *
 * Context: main; BANKED.
 * Return: COLOUR_LOAD_MORE, COLOUR_LOAD_READY after the last part.
 */
uint8_t colour_srgb_points(const uint8_t XDATA *p) BANKED;
#endif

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
 * @form: COLOUR_TABLES_*; without the table of a gamma choice nothing changes
 *
 * A table bends the gains with everything else; the new cuts give white the colour the old ones
 * give without the table.
 *
 * Context: main; BANKED.
 */
void colour_gamma_cuts(uint8_t XDATA *cuts, uint8_t form) BANKED;

#endif /* SILMA_IP_COLOUR_SRGB_H */
