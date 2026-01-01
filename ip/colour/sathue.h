/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The 3x3 matrix stage of the picture (design:colour "Saturation and hue"): saturation and hue
 * under every colour preset, and the matrix of the preset sRGB, alone or with them. Owner:
 * svc/svc_disp_pic.c; the only writer of the stage but the DEBUG proof command
 * (ip/colour/colour.h). Display power group up. Main context only. Images: lib/colour_image.h.
 */
#ifndef SILMA_IP_COLOUR_SATHUE_H
#define SILMA_IP_COLOUR_SATHUE_H

#include "port/compiler.h"
#include "lib/colour_image.h"

/* what colour_sathue_prepare() returns */
enum colour_matrix_state {
	COLOUR_MATRIX_READY, /* the chip has the values, or none are wanted */
	COLOUR_MATRIX_MORE,  /* the values were computed: call again */
	COLOUR_MATRIX_BLANK, /* the stage runs with others: colour_sathue_load() in a blank */
};

#if SILMA_COLOUR_USER
/*
 * the settings XOR COLOUR_SATHUE_OFF, live only: the zero of the cleared memory is the unchanged
 * picture. Written by svc/svc_vcp.c.
 */
extern uint8_t XDATA colour_user_sat;
extern uint8_t XDATA colour_user_hue;

/**
 * colour_sathue_prepare() - the matrix for the settings and the white in use
 * @form: the tables around the stage, COLOUR_TABLES_* (the chain has the matrix of the preset sRGB)
 *
 * After colour_contrast_prepare(), whose white (colour_white) it takes. New values take a call of
 * their own (up to some ms). While the stage is off they go to the chip here: a shown picture does
 * not change.
 *
 * Context: main; BANKED.
 * Return: enum colour_matrix_state.
 */
uint8_t colour_sathue_prepare(uint8_t form) BANKED;

/**
 * colour_sathue_load() - the prepared values to the chip
 *
 * While the stage is on: in the vertical blank. The picture has them one frame later than an
 * enable or a gain written in the same blank, so those of the same change
 * go in the next blank.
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
#define colour_sathue_prepare(form) ((void)(form), COLOUR_MATRIX_READY)
#define colour_sathue_load()        ((void)0)
#define colour_sathue_set()         ((void)0)
#define colour_sathue_forget()      ((void)0)
#endif

#endif /* SILMA_IP_COLOUR_SATHUE_H */
