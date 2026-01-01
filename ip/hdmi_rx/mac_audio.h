/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Audio side of the receiver MAC (spec/seq/rx_audio.tsv, spec/audio/README.md A4-A8): the sample
 * rate detector and what the stream says about itself, and the verbs of a playing image
 * (spec/seq/rx_audio_play.tsv: audio PLL, clock codes, tracking, FIFO flags, generator). Main
 * context only, code bank 7: BANKED entries for the debug command in HICODE, plain calls inside the
 * bank for the play verbs.
 */
#ifndef SILMA_IP_HDMI_RX_MAC_AUDIO_H
#define SILMA_IP_HDMI_RX_MAC_AUDIO_H

#include "kernel/kshared.h"
#include "port/compiler.h"

/* bytes of one look (audio_look of ip/hdmi_rx/mac_audio.c) and of one store read */
#define RXAUD_LOOK_LEN  19u
#define RXAUD_STORE_LEN 16u

void hdmirx_audio_detect(uint8_t on) BANKED;
void hdmirx_audio_read(uint8_t XDATA *out) BANKED;
void hdmirx_audio_store(uint8_t XDATA *out, uint8_t at) BANKED;

/* rxaud.status (software bits, the same for every chip) */
#define RXAUD_AVMUTE 0x01u /* the source mutes picture and sound */
#define RXAUD_RAW    0x02u /* the stream is not LPCM */
#define RXAUD_FIFO   0x04u /* FIFO overflow or underflow since the last clear */

/**
 * struct rxaud_state - one poll of the stream (hdmirx_audio_poll())
 * @status: RXAUD_* bits (A8)
 * @code: rate code (A4)
 * @count_h: samples of the last 2 ms window, high bits (A5)
 * @count_l: low byte of it
 */
struct rxaud_state {
	uint8_t status;
	uint8_t code;
	uint8_t count_h;
	uint8_t count_l;
};

STATIC_ASSERT(sizeof(struct rxaud_state) == AUDIO_RX_LEN, "kernel/kshared.h keeps the room");

extern struct rxaud_state XDATA __at(X_AUDIO_RX) rxaud;

void hdmirx_audio_det_set(uint8_t on);
void hdmirx_audio_clk_src(uint8_t dp);
void hdmirx_audio_pll(uint8_t step);
void hdmirx_audio_play_init(void);
uint8_t hdmirx_audio_poll(void);
void hdmirx_audio_track(uint8_t on);
void hdmirx_audio_steady(void);
void hdmirx_audio_gate(uint8_t open);
void hdmirx_audio_fifo_clear(void);
void hdmirx_audio_watch(uint8_t on);
void hdmirx_audio_gen(void);
void hdmirx_audio_linein(void);
void hdmirx_audio_stop(void);

#endif /* SILMA_IP_HDMI_RX_MAC_AUDIO_H */
