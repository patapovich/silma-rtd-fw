/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The steps of the Sharpness setting in the display sharpness block (spec/chip/rl6492/regs.tsv
 * COLOR_SHP_*, spec/colour/sharp.tsv, design:colour "Sharpness"). The block peaks one lane; it
 * works on luma only while the luma form of ip/colour/csc.h is on, which the caller sets with a
 * step above off. Owner: svc/svc_disp_pic.c; the only writer of these registers but the DEBUG
 * proof command (ip/colour/shp.h). Display power group up. Main context only.
 */
#ifndef SILMA_IP_COLOUR_SHARP_H
#define SILMA_IP_COLOUR_SHARP_H

#include "port/compiler.h"

/**
 * colour_sharp() - one step of the Sharpness setting
 * @step: SHARP_OFF: the block passes the picture: its enable on with every part off, so that
 *        no change under a picture turns the block on or off;
 *        up to SHARP_SETTING_MAX: edge peaking alone with the gain of the step
 *
 * The gains first, the byte with the block enable last. The enable is double-buffered
 * (OF-RANGE-DBUF): a caller without a picture writes with the display double buffer off. Under a
 * picture the enable stays on, and the peaking bits act at once: in the display blank, only while
 * the luma form runs.
 *
 * Context: main; BANKED: code bank 5.
 */
void colour_sharp(uint8_t step) BANKED;

#endif
