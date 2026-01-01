/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The 3x3 matrix stage of the picture (design:colour "Saturation and hue"): saturation and hue
 * under every colour preset, and the matrix of the preset sRGB or of a stored calibration table
 * (lib/calib_image.h SILMA_CALIB), alone or with them. Owner:
 * svc/svc_disp_pic.c; the only writer of the stage but the DEBUG proof command
 * (ip/colour/colour.h). Display power group up. Main context only. Images: lib/colour_image.h.
 */
#ifndef SILMA_IP_COLOUR_SATHUE_H
#define SILMA_IP_COLOUR_SATHUE_H

#include "port/compiler.h"
#include "lib/colour_image.h"
#include "lib/records.h" /* bool */

/* what colour_sathue_prepare() returns */
enum colour_matrix_state {
	COLOUR_MATRIX_READY, /* the chip has the values, or none are wanted */
	COLOUR_MATRIX_MORE,  /* a part is done: the whole preparation again, from the plan */
	COLOUR_MATRIX_BLANK, /* the stage runs with others: colour_sathue_load() in a blank */
};

#if SILMA_COLOUR_USER
#if SILMA_CALIB
/**
 * colour_sathue_row() - a row of the matrix of a stored table (design:colour "Calibrated")
 * @row: 0 to 2, the row of the red channel first
 * @p: three signed values of 16 bits, high byte first; COLOUR_SATHUE_ONE = 1.0
 *
 * The value on the diagonal is formed from the other two, so that a grey stays. All three before
 * the first colour_sathue_plan() with COLOUR_TABLES_CAL_MX_*, while the stage is off or has other
 * tables. Context: main; BANKED.
 */
void colour_sathue_row(uint8_t row, const uint8_t XDATA *p) BANKED;
#endif

/**
 * colour_sathue_plan() - whether the next picture has the matrix, and with it the white
 * @form: the tables around the stage, COLOUR_TABLES_* (the chain has the matrix of the preset sRGB)
 * @shown: a picture is shown
 *
 * Before colour_contrast_prepare(), which leaves the white and the black levels to the matrix
 * (colour_white.in_matrix): so a preset changes in one frame, with the values of the matrix.
 *
 * Context: main; BANKED.
 * Return: true when the stage runs beside other tables: the next picture is without it, then again.
 */
bool colour_sathue_plan(uint8_t form, bool shown) BANKED;

/**
 * colour_sathue_skip() - the next picture is without the matrix
 *
 * Context: main; BANKED.
 */
void colour_sathue_skip(void) BANKED;

/**
 * colour_sathue_prepare() - the matrix as planned
 *
 * After colour_contrast_prepare(), whose white (colour_white) it takes. New values take calls of
 * their own, one for each row (about 3 ms). While the stage is off they go to the chip here: a
 * shown picture does not change.
 *
 * Context: main; BANKED.
 * Return: enum colour_matrix_state.
 */
uint8_t colour_sathue_prepare(void) BANKED;

/**
 * colour_sathue_load() - the prepared values to the chip
 *
 * While the stage is on: in the vertical blank, all of a load in one. The scale acts at once. The
 * values act at once while the input gamma is on, else one frame later than an enable or a gain
 * written in the same blank, with the apply flag. So a new scale under a
 * stage that is on needs the input gamma on: without it one frame has the old values with it.
 *
 * Context: main; BANKED.
 */
void colour_sathue_load(void) BANKED;

/**
 * colour_sathue_set() - the stage on or off, as colour_sathue_prepare() found
 *
 * No write when nothing changes, so a stage the DEBUG command turned on stays. Acts at once: with a
 * picture shown, call it in the vertical blank.
 *
 * Context: main; BANKED.
 */
void colour_sathue_set(void) BANKED;

/**
 * colour_sathue_forget() - the stage off, the next prepare loads the values again
 *
 * For a new show: the chip may have lost them. Only while no picture is shown.
 *
 * Context: main; BANKED.
 */
void colour_sathue_forget(void) BANKED;
#else
#define colour_sathue_plan(form, shown) ((void)(form), (void)(shown), false)
#define colour_sathue_skip()            ((void)0)
#define colour_sathue_prepare()         COLOUR_MATRIX_READY
#define colour_sathue_load()            ((void)0)
#define colour_sathue_set()             ((void)0)
#define colour_sathue_forget()          ((void)0)
#endif

#endif /* SILMA_IP_COLOUR_SATHUE_H */
