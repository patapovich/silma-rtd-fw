/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The display sharpness block (spec/chip/rl6492/regs.tsv COLOR_SHP_*, design:colour "Sharpness"):
 * its enable settings and the peaking gain, for the DEBUG proof command (OF-COLOUR-SHP). The block
 * resets with its enable off and its peaking sub-blocks on (Silma's state in every build); the
 * factory firmware turns the enable on with every sub-block off. Which of the two leaves a picture
 * with edges as it came is the open fact; the menu Sharpness waits for the answer. DEBUG builds
 * only (code bank 6), not LAB, not DP.
 */
#ifndef SILMA_IP_COLOUR_SHP_H
#define SILMA_IP_COLOUR_SHP_H

#include "port/compiler.h"

/* the enable settings of colour_shp_set(): which control bits are on */
enum colour_shp {
	COLOUR_SHP_RESET,  /* the reset values: enable off, edge, texture and vertical peaking on */
	COLOUR_SHP_VENDOR, /* the factory firmware's: enable on, every sub-block off */
	COLOUR_SHP_PEAK,   /* enable on, the three peaking parts and the second byte as at reset */
	COLOUR_SHP_EDGE,   /* enable on, edge peaking only */
	COLOUR_SHP_OFF,    /* every bit off */
	COLOUR_SHP_EMF,    /* enable on, only the edge clamp parts (horizontal and vertical) */
	COLOUR_SHP_CLK_ON, /* the block's clock gate opened (the control bytes kept) */
	COLOUR_SHP_CLK_OFF,  /* the block's clock gate closed again, as Silma leaves it */
	COLOUR_SHP_DBG_EDGE, /* debug view: the horizontal edge detection in place of the picture */
	COLOUR_SHP_DBG_TEX,  /* debug view: the horizontal texture detection */
	COLOUR_SHP_DBG_PKOUT, /* debug view: the horizontal peaking output (edge / texture blend) */
	COLOUR_SHP_DBG_LEVEL, /* debug view: the detail level, unshifted */
	COLOUR_SHP_DBG_OFF,   /* no debug view (the reset value of the debug byte) */
	COLOUR_SHP_SETTINGS,
};

/**
 * colour_shp_set() - one enable setting of the display sharpness block
 * @s: enum colour_shp (COLOUR_SHP_SETTINGS or above: nothing done)
 *
 * The second control byte first, then the first one with the block enable, so the enable comes
 * last; the block takes the enable at the next display frame start. COLOUR_SHP_CLK_ON / _OFF only
 * open or close the block's clock gate: it resets closed and Silma never opens it, the factory
 * firmware does (OF-COLOUR-SHP-PEAK). COLOUR_SHP_DBG_* write only the block's debug byte: a debug
 * view replaces the picture with an inner signal of the block, so a D CRC that does not change
 * under it tells that the block is not in the measured path (OF-COLOUR-SHP-PEAK). Context: main.
 */
void colour_shp_set(uint8_t s) BANKED;

/**
 * colour_shp_gain() - the peaking gain of the display sharpness block
 * @g: the gain in 64ths of the detail (0 adds nothing), on the positive and the negative side
 *
 * The same gain for the edge, the texture and the vertical peaking; the enables stay as they are.
 * Context: main.
 */
void colour_shp_gain(uint8_t g) BANKED;

#endif /* SILMA_IP_COLOUR_SHP_H */
