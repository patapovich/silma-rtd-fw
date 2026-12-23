/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * SILMA_AUDIO_OUT: 1 in an image with the audio output (spec/audio/README.md S9): its timer
 * (kernel/k.h), the consumer of the audio settings (svc/svc.h) and the audio VCP codes
 * (lib/settings_values.h) exist only there.
 */
#ifndef SILMA_LIB_AUDIO_IMAGE_H
#define SILMA_LIB_AUDIO_IMAGE_H

/*
 * DEBUG images; LAB and DP images have no room. A board without an audio output gets no such image
 */
#if defined(SILMA_DEBUG) && SILMA_DEBUG && !(defined(SILMA_LAB) && SILMA_LAB) && \
	!(defined(SILMA_DP) && SILMA_DP)
#define SILMA_AUDIO_OUT 1
#else
#define SILMA_AUDIO_OUT 0
#endif

#endif /* SILMA_LIB_AUDIO_IMAGE_H */
