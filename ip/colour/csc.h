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
 * colour_csc_set() - what the two conversions do to an RGB picture
 * @form: COLOUR_CSC_* bits
 *
 * The tables, offsets and gains first, then the two control bytes one after the other, so a block
 * never starts on half-written codes and the picture is in YCbCr on one side only for a few
 * lines at most. The luma table of the first conversion is loaded only while that conversion is
 * off: loading turns it off, so a range change with the luma form on leaves it alone. The control
 * bytes are double-buffered: with the display double buffer on they wait for its ready bit
 * (OF-RANGE-DBUF), so the caller writes with the double buffer off.
 *
 * Context: main; BANKED: code bank 5.
 */
void colour_csc_set(uint8_t form) BANKED;

#endif
