/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Which images take the user colours: gains, black levels and a colour temperature over DDC/CI
 * (spec/ddcci/README.md "User colours"). A DEBUG DP image has no room for them, as for the preset
 * sRGB: it neither answers nor lists their codes.
 *
 * SILMA_HDR_IN: the images with the setting HDR (design:hdr): those with the user colours, whose
 * tables and matrix the HDR picture uses, and with the served EDID that can change
 * (ip/ddc/ddc_feat.c, linked with the audio output).
 */
#ifndef SILMA_LIB_COLOUR_IMAGE_H
#define SILMA_LIB_COLOUR_IMAGE_H

#include "lib/audio_image.h" /* SILMA_AUDIO_OUT */

#if defined(SILMA_DEBUG) && SILMA_DEBUG && defined(SILMA_DP) && SILMA_DP
#define SILMA_COLOUR_USER 0
#else
#define SILMA_COLOUR_USER 1
#endif

#if SILMA_COLOUR_USER && SILMA_AUDIO_OUT
#define SILMA_HDR_IN 1
#else
#define SILMA_HDR_IN 0
#endif

#endif /* SILMA_LIB_COLOUR_IMAGE_H */
