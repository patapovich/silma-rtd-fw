/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The display sharpness block (spec/chip/rl6492/regs.tsv COLOR_SHP_*, design:colour "Sharpness"):
 * its enable settings and the peaking gain, for the DEBUG proof command (OF-COLOUR-SHP). The block
 * resets with its enable off and its peaking sub-blocks on (Silma's state in every build); the
 * factory firmware turns the enable on with every sub-block off. Both leave a picture with edges
 * as it came (OF-COLOUR-SHP). The Sharpness setting itself is ip/colour/sharp.h; a setting made
 * here lasts until the next show or change of that setting. A setting here that clears the block
 * enable can leave the green lane frozen until the enable is on again (OF-COLOUR-SHP-FREEZE).
 * DEBUG builds only (code bank 7), not LAB, not DP.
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
	COLOUR_SHP_YCC_IN,    /* the RGB to YCbCr conversion on, its identity table, nothing else */
	COLOUR_SHP_YCC_ID,    /* round trip: COLOUR_SHP_YCC_IN and the YCbCr to RGB block on */
	COLOUR_SHP_YCC_OFF,   /* both conversions off (the RGB state of every build) */
	COLOUR_SHP_VSU_ON,    /* the vertical scale-up on at its 1:1 factor (fixed coefficients) */
	COLOUR_SHP_VSU_OFF,   /* the vertical scale-up off again, as Silma leaves it at 1:1 */
	COLOUR_SHP_YCC_ROT,   /* round trip with the diagonal table: R, G, B come out as B, R, G */
	COLOUR_SHP_DBUF_OFF,  /* the display double buffer off: enables written later act */
	COLOUR_SHP_DBUF_ON,   /* the double buffer on again, as every shown picture has it */
	COLOUR_SHP_DBUF_APPLY, /* on and the ready bit set: takes the enables that wait */
	COLOUR_SHP_LUMA_IN,  /* the RGB to YCbCr conversion on with the luma table, nothing else */
	COLOUR_SHP_LUMA_OUT, /* the YCbCr to RGB block on with the inverse matrix, nothing else */
	COLOUR_SHP_LUMA,     /* both: the block works on luma, the picture stays RGB */
	COLOUR_SHP_LUMA_RANGE, /* both, with the limited -> full expansion in the second block */
	COLOUR_SHP_SETTINGS,
};

/**
 * colour_shp_set() - one enable setting of the display sharpness block
 * @s: enum colour_shp (COLOUR_SHP_SETTINGS or above: nothing done)
 *
 * The second control byte first, then the first one with the block enable, so the enable comes
 * last. Double buffer: a shown picture runs with the display double buffer on, and there the
 * enables of this block and of the RGB to YCbCr conversion (belief: of the other two paths too)
 * wait until COLOUR_SHP_DBUF_APPLY, or act by themselves after COLOUR_SHP_DBUF_OFF
 * (OF-RANGE-DBUF): without one of the
 * two a setting changes nothing on the panel. COLOUR_SHP_CLK_ON / _OFF only open or close the
 * block's clock gate: it resets closed and Silma never opens it, the factory firmware does; the
 * block works either way. COLOUR_SHP_DBG_* write only the block's debug byte: a debug view
 * replaces the picture with an inner signal of the block. COLOUR_SHP_YCC_* and COLOUR_SHP_VSU_*
 * set up the YCbCr form between the capture-side conversion and the display side one, both as
 * identities (each channel passes unchanged), and the vertical scale-up at 1:1; the block works
 * the same with and without them. COLOUR_SHP_YCC_ROT loads the diagonal table (Y = R, Cb = G,
 * Cr = B) instead, so a live conversion rotates the channels. COLOUR_SHP_LUMA* load the full-range
 * BT.709 matrix pair (spec/colour/luma.tsv, OF-COLOUR-SHP-LUMA): the first conversion puts luma on
 * the lane the block peaks and Cb / Cr around mid-scale on the other two, the second one takes them
 * back to RGB; COLOUR_SHP_LUMA_RANGE adds the offsets and gains of the range expansion behind the
 * inverse matrix; COLOUR_SHP_YCC_OFF ends them. They write registers the range
 * expansion (ip/colour/csc.h) and the scaler (ip/scaler) own: DEBUG proof only. The
 * next mode set or range change writes the offsets, the gains and the enables of the two owners
 * again; the coefficients stay until the next setting that loads them. A table of COLOUR_SHP_YCC_*
 * left on is not replaced by a Sharpness step: end with COLOUR_SHP_YCC_OFF. Context: main.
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
