/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Colour space conversion block of the display domain (spec/chip/rl6492/regs.tsv COLOR_CSC_*):
 * the limited -> full range expansion of RGB input (design:range, spec/colour/range.tsv). Owner:
 * svc_disp; the only writer of these registers. Display power group up. Main context only.
 */
#ifndef SILMA_IP_COLOUR_CSC_H
#define SILMA_IP_COLOUR_CSC_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/**
 * colour_csc_expand() - limited -> full range expansion of the picture on or off
 * @on: true = 16-235 becomes 0-255 on all three channels; false = the block passes the picture
 *      unchanged (the reset state)
 *
 * On: the offsets and gains first, then the control byte (identity matrix, block on), so the
 * block never runs on half-written codes. Off: the control byte only. The control byte is
 * double-buffered: with the display double buffer on it takes effect at a frame start, so the
 * caller writes it with the double buffer off (svc_disp).
 *
 * Context: main; BANKED: code bank 5.
 */
void colour_csc_expand(bool on) BANKED;

#endif
