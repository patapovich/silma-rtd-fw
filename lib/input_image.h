/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Which images have one HDMI connector as their one input: all but those with the DP receiver, with
 * the analog input (SILMA_VGA_IN, spec/vga/README.md "Builds"), with both (SILMA_THREE_IN) or with
 * a second HDMI connector (lib/hdmi2_image.h), which goes with neither. The input source over
 * DDC/CI is one code there, a select in the others (spec/ddcci/README.md "Input"). DDC/CI answers
 * on one DDC channel, or on two or three where the other inputs have a host of their own for it
 * (SILMA_CI_TWO, "Channel").
 */
#ifndef SILMA_LIB_INPUT_IMAGE_H
#define SILMA_LIB_INPUT_IMAGE_H

#include "lib/hdmi2_image.h"

#if defined(SILMA_VGA) && SILMA_VGA
#define SILMA_VGA_IN 1
#else
#define SILMA_VGA_IN 0
#endif

#if defined(SILMA_DP) && SILMA_DP && SILMA_VGA_IN
#define SILMA_THREE_IN 1
#else
#define SILMA_THREE_IN 0
#endif

/*
 * the status codes of DDC/CI (spec/ddcci/README.md "Status codes"): images with the USB-C input.
 * The one with three inputs has no code bank with room for them.
 */
#if defined(SILMA_DP) && SILMA_DP && !SILMA_VGA_IN
#define SILMA_STATUS_CODES 1
#else
#define SILMA_STATUS_CODES 0
#endif

#if (defined(SILMA_DP) && SILMA_DP) || SILMA_VGA_IN || HDMI2_IMAGE
#define SILMA_CI_TWO 1
#else
#define SILMA_CI_TWO 0
#endif

#if SILMA_CI_TWO
#define SILMA_HDMI_ONLY 0
#else
#define SILMA_HDMI_ONLY 1
#endif

#endif /* SILMA_LIB_INPUT_IMAGE_H */
