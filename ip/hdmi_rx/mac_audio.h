/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Audio side of the receiver MAC (spec/seq/rx_audio.tsv, spec/audio/README.md A4-A8): the sample
 * rate detector and what the stream says about itself. Main context only, HICODE. No FIFO, audio
 * PLL or output here.
 */
#ifndef SILMA_IP_HDMI_RX_MAC_AUDIO_H
#define SILMA_IP_HDMI_RX_MAC_AUDIO_H

#include "port/compiler.h"

/* bytes of one look (audio_look of ip/hdmi_rx/mac_audio.c) and of one store read */
#define RXAUD_LOOK_LEN  19u
#define RXAUD_STORE_LEN 16u

void hdmirx_audio_detect(uint8_t on);
void hdmirx_audio_read(uint8_t XDATA *out);
void hdmirx_audio_store(uint8_t XDATA *out, uint8_t at);

#endif /* SILMA_IP_HDMI_RX_MAC_AUDIO_H */
