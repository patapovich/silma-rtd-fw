/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * HDMIRX_VARY_IMAGE: 1 in an image whose HDMI receiver reads what the source says about variable
 * refresh (design:vrr "What the source says"), for the row VRR of the menu page Signal: the images
 * whose HDMI input is followed. The images with the DP receiver do not follow theirs
 * (svc/svc_vrr.h), and an image without the audio output has no page stream with the row; the
 * driver uses the port functions of the audio side too (ip/hdmi_rx/mac_audio.c). The condition
 * `!dp !rl6432 aout` of spec/build/modules.tsv links the driver.
 */
#ifndef SILMA_LIB_VARY_IMAGE_H
#define SILMA_LIB_VARY_IMAGE_H

#include "chip/chip.h"       /* CHIP_RX_PKT_SLOTS */
#include "lib/audio_image.h" /* SILMA_AUDIO_OUT */

#ifndef HDMIRX_VARY_IMAGE
#if CHIP_RX_PKT_SLOTS && SILMA_AUDIO_OUT && !(defined(SILMA_DP) && SILMA_DP)
#define HDMIRX_VARY_IMAGE 1
#else
#define HDMIRX_VARY_IMAGE 0
#endif
#endif

#endif /* SILMA_LIB_VARY_IMAGE_H */
