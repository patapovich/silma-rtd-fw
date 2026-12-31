/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Images that offer the board's second HDMI connector to a source: the list of timings on its own
 * DDC channel and its hot plug (ip/ddc/ddc_second.c, chip/<chip>/hdmi.c).
 */
#ifndef SILMA_LIB_HDMI2_IMAGE_H
#define SILMA_LIB_HDMI2_IMAGE_H

/*
 * DEBUG images only, as long as no image can show that input. A computer that sees a
 * display there puts a part of its desktop on it, and nobody would see it
 */
#ifndef HDMI2_IMAGE /* the host tests set it */
#if defined(SILMA_FRAMEMEM) && SILMA_FRAMEMEM && defined(SILMA_DEBUG) && SILMA_DEBUG
#include "board_wiring.h" /* BOARD_HDMI2; an image for a board nobody knows has no such file */
#define HDMI2_IMAGE BOARD_HDMI2
#else
#define HDMI2_IMAGE 0
#endif
#endif

#endif /* SILMA_LIB_HDMI2_IMAGE_H */
