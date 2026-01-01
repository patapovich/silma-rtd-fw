/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * HDMIRX_DEEP_IMAGE: 1 in an image whose HDMI receiver takes 10 and 12 bits per component
 * (design:hdmi-deep, OF-HDR-DEPTH): the images of the RL6492 with the audio output, whose port
 * functions the driver uses (ip/hdmi_rx/mac_audio.c). LAB images and the RL6432 refuse it
 * (E_FMT_DEPTH). The condition `!rl6432 aout` of spec/build/modules.tsv links the same modules.
 */
#ifndef SILMA_LIB_DEEP_IMAGE_H
#define SILMA_LIB_DEEP_IMAGE_H

#include "chip/chip.h"       /* CHIP_RX_DEEP */
#include "lib/audio_image.h" /* SILMA_AUDIO_OUT */

#ifndef HDMIRX_DEEP_IMAGE
#if CHIP_RX_DEEP && SILMA_AUDIO_OUT
#define HDMIRX_DEEP_IMAGE 1
#else
#define HDMIRX_DEEP_IMAGE 0
#endif
#endif

/* an input record says when its source sends more than 8 bits (svc/svc.h SVC_IN_DEEP()) */
#if HDMIRX_DEEP_IMAGE || (defined(SILMA_DP) && SILMA_DP)
#define SVC_DEEP_IMAGE 1
#else
#define SVC_DEEP_IMAGE 0
#endif

#endif /* SILMA_LIB_DEEP_IMAGE_H */
