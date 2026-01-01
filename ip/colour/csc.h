/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The two colour space conversions of the picture path (design:range, design:colour "Sharpness"):
 * RGB to YCbCr on the capture side (spec/chip/rl6492/regs.tsv COLOR_YCC_*) and YCbCr to RGB in the
 * display domain (COLOR_CSC_*). The second block carries two jobs at once: the limited -> full
 * range expansion of RGB input in its offsets and gains (spec/colour/range.tsv), and the inverse
 * matrix of the luma form (spec/colour/luma.tsv), so one verb writes both. Owner:
 * svc/svc_disp_pic.c; the only writer of these registers but the DEBUG proof command
 * (ip/colour/shp.h path settings). Display power group up. Main context only.
 */
#ifndef SILMA_IP_COLOUR_CSC_H
#define SILMA_IP_COLOUR_CSC_H

#include "port/compiler.h"

/* bits of the colour_csc_set argument; 0 = both conversions off (the reset state) */
#define COLOUR_CSC_EXPAND 0x01u /* limited -> full: 16-235 becomes 0-255 on all three channels */
#define COLOUR_CSC_LUMA   0x02u /* luma form: YCbCr between the two blocks, RGB again after them */

/**
 * colour_csc_prepare() - what a form needs and the picture does not show yet
 * @form: COLOUR_CSC_* bits
 *
 * The luma form: the table of the first conversion and the inverse matrix of the second, not while
 * it runs already. While the second conversion is off: its offsets and gains. Nothing in the
 * picture changes. Double buffer off, as below.
 *
 * Context: main; BANKED: code bank 5.
 */
void colour_csc_prepare(uint8_t form) BANKED;

/**
 * colour_csc_first() - the first conversion, on for the luma form
 * @form: COLOUR_CSC_* bits
 *
 * This block sits on the capture side: under a shown picture its change belongs into the blank of
 * the input, which ends before the display blank does (scaler_blank_enter(),
 *). colour_csc_set follows in the display blank. The enable is
 * double-buffered: with the display double buffer on it waits for its ready bit (OF-RANGE-DBUF),
 * so the caller writes with the double buffer off.
 *
 * Context: main; BANKED: code bank 5.
 */
void colour_csc_first(uint8_t form) BANKED;

/**
 * colour_csc_set() - the second conversion, after colour_csc_prepare() and colour_csc_first()
 * @form: COLOUR_CSC_* bits
 *
 * One control byte; the offsets and gains before it only when it runs with other ones. Double
 * buffer off, as above.
 *
 * Context: main; BANKED: code bank 5.
 */
void colour_csc_set(uint8_t form) BANKED;

#endif
