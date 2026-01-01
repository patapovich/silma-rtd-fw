/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Audio side of the DP receiver (spec/seq/dprx_audio.tsv, spec/audio/README.md A20-A24): sample
 * rate detector, sample buffer, clock tracking and output gate, the counterparts of the
 * hdmirx_audio_*() verbs (ip/hdmi_rx/mac_audio.h), with the result in the same rxaud. The audio
 * PLL is the shared one (hdmirx_audio_pll()). DEBUG DP images only. Main context, code bank 7:
 * plain calls inside the bank, one BANKED entry for the debug command in HICODE.
 */
#ifndef SILMA_IP_DP_RX_DP_AUDIO_H
#define SILMA_IP_DP_RX_DP_AUDIO_H

#include "port/compiler.h"

/* bytes of one look, as many as of an HDMI look (ip/hdmi_rx/mac_audio.h) */
#define DPRX_AUDIO_LOOK_LEN 19u

#if SILMA_DP
uint8_t dprx_audio_path(void);
void dprx_audio_init(void);
uint8_t dprx_audio_poll(void);
void dprx_audio_track(uint8_t on);
void dprx_audio_steady(void);
void dprx_audio_gate(uint8_t open);
void dprx_audio_fifo_clear(void);
void dprx_audio_watch(uint8_t on);
void dprx_audio_stop(void);
uint8_t dprx_audio_look(uint8_t XDATA *out) BANKED;
#else
/* an image without the DP receiver: the HDMI receiver is always the one that plays */
#define dprx_audio_path()       0u
#define dprx_audio_init()       ((void)0)
#define dprx_audio_poll()       1u
#define dprx_audio_track(on)    ((void)(on))
#define dprx_audio_steady()     ((void)0)
#define dprx_audio_gate(open)   ((void)(open))
#define dprx_audio_fifo_clear() ((void)0)
#define dprx_audio_watch(on)    ((void)(on))
#define dprx_audio_stop()       ((void)0)
#endif

#endif /* SILMA_IP_DP_RX_DP_AUDIO_H */
