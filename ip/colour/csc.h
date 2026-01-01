/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The two colour space conversions of the picture path (design:range, design:colour "Sharpness"):
 * RGB to YCbCr on the capture side (spec/chip/rl6492/regs.tsv COLOR_YCC_*) and YCbCr to RGB in the
 * display domain (COLOR_CSC_*). The second block carries two jobs at once: the limited -> full
 * range expansion of RGB input in its offsets and gains (spec/colour/range.tsv), and the inverse
 * matrix of the luma form (spec/colour/luma.tsv), so one verb writes both. A YCbCr input takes the
 * second block alone, with the matrix of its source (spec/colour/ycc.tsv, design:ycc). Owner:
 * svc/svc_disp_pic.c; the only writer of these registers but the DEBUG proof command
 * (ip/colour/shp.h path settings). Display power group up. Main context only.
 */
#ifndef SILMA_IP_COLOUR_CSC_H
#define SILMA_IP_COLOUR_CSC_H

#include "port/compiler.h"

/* bits of the colour_csc_set argument; 0 = both conversions off (the reset state) */
#define COLOUR_CSC_EXPAND 0x01u /* limited -> full: 16-235 becomes 0-255 on all three channels */
#define COLOUR_CSC_LUMA   0x02u /* luma form: YCbCr between the two blocks, RGB again after them */
#define COLOUR_CSC_YCC    0x0Cu /* a YCbCr input: the matrix, one of COLOUR_CSC_YCC_* */
#define COLOUR_CSC_HALF   0x10u /* a YCbCr input is 4:2:2: Cb and Cr of every second pixel */
/* the values of COLOUR_CSC_YCC; 0 = RGB input. Never with COLOUR_CSC_LUMA: luma is there */
#define COLOUR_CSC_YCC_601  0x04u
#define COLOUR_CSC_YCC_709  0x08u
#define COLOUR_CSC_YCC_2020 0x0Cu

/**
 * colour_csc_prepare() - what a form needs and the picture does not show yet
 * @form: COLOUR_CSC_* bits
 *
 * The luma form: the table of the first conversion and the inverse matrix of the second, not while
 * it runs already. While the second conversion is off: its offsets and gains, for a YCbCr input its
 * matrix too. Nothing in the picture changes.
 *
 * Context: main; BANKED: code bank 5 (release DP: 7).
 */
void colour_csc_prepare(uint8_t form) BANKED;

/**
 * colour_csc_first() - the first conversion, on for the luma form
 * @form: COLOUR_CSC_* bits
 *
 * This block sits on the capture side, and its enable written with the double buffer off acts some
 * lines late: under a shown picture it shows one mixed frame at 60 Hz. So
 * there both conversions are written with the double buffer on, where they wait, and
 * scaler_double_buffer_ready() lets the chip take them together (OF-RANGE-DBUF). Without a picture
 * the caller writes with the double buffer off. The 4:2:2 conversion beside it is written when it
 * changes, which only another input does.
 *
 * Context: main; BANKED: code bank 5 (release DP: 7).
 */
void colour_csc_first(uint8_t form) BANKED;

/**
 * colour_csc_set() - the second conversion, after colour_csc_prepare()
 * @form: COLOUR_CSC_* bits
 *
 * One control byte, which waits in the double buffer as a whole while that is on; the offsets,
 * gains and the matrix of a YCbCr input before it only when it runs with other ones. These act at
 * once: under a picture they belong into the display blank.
 *
 * Context: main; BANKED: code bank 5 (release DP: 7).
 */
void colour_csc_set(uint8_t form) BANKED;

#endif
