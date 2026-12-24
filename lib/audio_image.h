/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * SILMA_AUDIO_OUT: 1 in an image with the audio output (spec/audio/README.md S9): its timer
 * (kernel/k.h), the consumer of the audio settings (svc/svc.h) and the audio VCP codes
 * (lib/settings_values.h) exist only there.
 */
#ifndef SILMA_LIB_AUDIO_IMAGE_H
#define SILMA_LIB_AUDIO_IMAGE_H

#include "audio_cfg.h" /* BOARD_AUDIO_OUT: the board has an audio output */

/* DEBUG images of a board with an audio output; LAB images have no room */
#if BOARD_AUDIO_OUT && defined(SILMA_DEBUG) && SILMA_DEBUG && !(defined(SILMA_LAB) && SILMA_LAB)
#define SILMA_AUDIO_OUT 1
#else
#define SILMA_AUDIO_OUT 0
#endif

/* the menu page Audio (spec/osd/README.md "Audio page"): not in the menu of a DP image */
#if SILMA_AUDIO_OUT && !(defined(SILMA_DP) && SILMA_DP)
#define SILMA_AUDIO_PAGE 1
#else
#define SILMA_AUDIO_PAGE 0
#endif

#endif /* SILMA_LIB_AUDIO_IMAGE_H */
