/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Audio service (design:audio, spec/audio/README.md O1-O5, S2-S3): the DAC start timers, the play
 * gate and the mute / unmute order. It writes no register: the blocks give the verbs
 * (ip/audio/audio.h, audio_fifo_watch() below), the board the amp hook. svc/svc_audio_run.c runs
 * it in DEBUG images; tests/host/test_svc_audio.c runs it with fake verbs.
 */
#ifndef SILMA_SVC_SVC_AUDIO_H
#define SILMA_SVC_SVC_AUDIO_H

#include "port/compiler.h"
#include "kernel/kshared.h"
#include "lib/records.h" /* bool */

/*
 * (spec/board/pcb800869_audio.tsv amp_release = forbidden): a board whose
 * description does not allow the amp release keeps the amp muted in every state; the board audio
 * generator will define it per board
 */
#ifndef BOARD_AUDIO_AMP_RELEASE
#define BOARD_AUDIO_AMP_RELEASE 0
#endif

/* svc_audio_state answers (interface codes) */
#define AUD_ST_OFF       0u /* DAC powered down */
#define AUD_ST_DAC_INIT  1u /* DAC powered, first stage */
#define AUD_ST_DAC_CHG   2u /* outputs selected, charging */
#define AUD_ST_DAC_DEPOP 3u /* output drivers on */
#define AUD_ST_WAIT      4u /* DAC ready, muted, gate closed */
#define AUD_ST_RAMP_UP   5u /* gate open, volume ramping up, amp still muted */
#define AUD_ST_PLAY      6u /* playing (amp released only where the board allows it) */
#define AUD_ST_RAMP_DOWN 7u /* amp muted, volume ramping down */

/*
 * DAC start stage lengths, stock times 633 / 875 / 1387 / 1493 ms (spec/audio/README.md
 * A16; spec/board/pcb800869_audio.tsv dac_*_ms)
 */
#define AUD_DAC_CHARGE_MS 100u
#define AUD_DAC_DEPOP_MS  500u
#define AUD_DAC_NORMAL_MS 100u
/* belief: longest wait for the volume ramp down on a mute (O4; no trace holds a mute) */
#define AUD_RAMP_DOWN_MAX_MS 400u
/*
 * longest volume ramp up before the service gives up and mutes again (the mute ramp of
 * O4 is bounded by 400 ms); the amp stays muted meanwhile
 */
#define AUD_RAMP_UP_MAX_MS 1000u

/**
 * struct audio_view - what the service sees each step (svc/svc_audio_run.c fills it)
 * @power: 1 = the DAC may be powered (not in power saving)
 * @user_mute: 1 = muted by the user (OSD, DDC/CI VCP 0x8D)
 * @stream_ok: 1 = samples arrive: rate code not 0, LPCM, no AVMUTE, tracking on, no FIFO flag (O2)
 * @picture: 1 = the picture is active
 * @vol: user volume 0-100 (C1)
 * @now_ms: time in ms (wraps; every timed state is far below 65 s)
 *
 * Bytes, not bools: the image's bit space is full. One object, not a parameter: the large model
 * keeps every parameter in the linker XDATA, which has no room in a DEBUG image of layout L1b.
 */
struct audio_view {
	uint8_t power;
	uint8_t user_mute;
	uint8_t stream_ok;
	uint8_t picture;
	uint8_t vol;
	uint16_t now_ms;
};

STATIC_ASSERT(SILMA_TARGET == 0 || sizeof(struct audio_view) == AUDIO_VIEW_LEN,
	      "kernel/kshared.h keeps the room of the view");

extern struct audio_view XDATA __at(X_AUDIO_VIEW) aud_view;

/**
 * audio_fifo_watch() - receiver verb: arm or disarm the FIFO watchdog (A9)
 * @on: 0 = disarm; else clear the FIFO flags and arm
 *
 * Context: main (svc/svc_audio_run.c hands it to the receiver that plays).
 */
void audio_fifo_watch(uint8_t on);

/**
 * board_amp_mute() - board hook: amp mute pin (spec/board/pcb800869_audio.tsv amp_mute_*)
 * @mute: true = muted (the safe state), false = released
 */
void board_amp_mute(bool mute);

/* the output of a DEBUG image (svc/svc_audio_run.c), called by svc/svc_audio_dbg.c in HICODE */
#define AUD_VOL_MUTE    0x80u /* svc_audio_vol argument bit: user mute */
#define AUD_SEE_PICTURE 0x01u /* svc_audio_tick bit: the panel shows a picture */
#define AUD_SEE_RX      0x02u /* svc_audio_tick bit: the receiver has power */
/* svc_audio_tick bit: the receiver service has raised the hot-plug line after its init */
#define AUD_SEE_HPD 0x04u
/* svc_audio_tick return bits: drive the hot-plug line (its verb is HICODE), step again */
#define AUD_DO_HPD_LOW  0x01u
#define AUD_DO_HPD_HIGH 0x02u
#define AUD_DO_STEP     0x04u /* svc_audio_edid_step only: another step is due */
#define AUD_STEP_MS     10u   /* over the 2 ms of the PLL steps and of the count window */
uint8_t svc_audio_tick(uint8_t see) BANKED;
void svc_audio_out(uint8_t on) BANKED;
uint8_t svc_audio_vol(uint8_t v) BANKED;
uint8_t svc_audio_gen(uint8_t on) BANKED;
uint8_t svc_audio_peak(uint8_t level) BANKED;

/*
 * the settings and the served EDID (svc/svc_audio_set.c, spec/audio/README.md S10), whose store
 * side is svc_audio_values() of svc/svc.h
 */
void svc_audio_edid(uint8_t feat) BANKED;
uint8_t svc_audio_edid_step(uint8_t see) BANKED;

void svc_audio_init(void);
void svc_audio_step(void);
uint8_t svc_audio_state(void);
uint8_t svc_audio_ramp_faults(void);

#endif
