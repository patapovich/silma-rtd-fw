/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * HDMIRX_VARY_IMAGE: 1 in an image whose HDMI receiver reads what the source says about variable
 * refresh (design:vrr "What the source says"). The DEBUG images with the bench studies: only the
 * debug view shows it until the menu has a row for it. The driver uses the port functions of the
 * audio side (ip/hdmi_rx/mac_audio.c), so an image without the audio output has none. The condition
 * `study !rl6432 aout` of spec/build/modules.tsv links the driver.
 */
#ifndef SILMA_LIB_VARY_IMAGE_H
#define SILMA_LIB_VARY_IMAGE_H

#include "chip/chip.h"       /* CHIP_RX_PKT_SLOTS */
#include "lib/audio_image.h" /* SILMA_AUDIO_OUT */
#include "lib/study_image.h"

#ifndef HDMIRX_VARY_IMAGE
#if SILMA_STUDY && CHIP_RX_PKT_SLOTS && SILMA_AUDIO_OUT
#define HDMIRX_VARY_IMAGE 1
#else
#define HDMIRX_VARY_IMAGE 0
#endif
#endif

#endif /* SILMA_LIB_VARY_IMAGE_H */
