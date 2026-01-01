/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Audio service (design:audio, spec/audio/README.md O1-O5, S2-S3): the DAC start timers, the play
 * gate and the mute / unmute order. It writes no register: the blocks give the verbs below, the
 * board the amp hook. No image links it yet: tests/host/test_svc_audio.c runs it with fake verbs;
 * the kernel step and the real verbs come with the receiver's audio rows (design:audio, order of
 * the work).
 */
#ifndef SILMA_SVC_SVC_AUDIO_H
#define SILMA_SVC_SVC_AUDIO_H

#include "port/compiler.h"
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

/* audio_dac_stage stages (DAC verb codes, spec/audio/README.md A16, O5) */
#define AUD_DAC_OFF    0u /* depop with the drivers off, then all DAC power off */
#define AUD_DAC_INIT   1u /* power, clock, common mode; outputs muted */
#define AUD_DAC_CHARGE 2u /* outputs selected */
#define AUD_DAC_DEPOP  3u /* output drivers on */
#define AUD_DAC_NORMAL 4u /* normal mode: DAC ready */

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
 * struct audio_view - what the service sees each step (from the input and display services)
 * @power: 1 = the DAC may be powered (not in power saving)
 * @user_mute: 1 = muted by the user (OSD, DDC/CI VCP 0x8D)
 * @stream_ok: 1 = samples arrive: rate code not 0, LPCM, no AVMUTE, tracking on, no FIFO flag (O2)
 * @picture: 1 = the picture is active
 * @vol: user volume 0-100 (C1)
 *
 * Bytes, not bools: the image's bit space is full.
 */
struct audio_view {
	uint8_t power;
	uint8_t user_mute;
	uint8_t stream_ok;
	uint8_t picture;
	uint8_t vol;
};

/**
 * audio_dac_stage() - DAC verb: move the DAC to a stage (A16, O5)
 * @stage: AUD_DAC_*
 */
void audio_dac_stage(uint8_t stage);

/**
 * audio_dvc_target() - volume verb: set the 14-bit DVC target and apply it (A14)
 * @target: 0 .. AUDIO_DVC_TARGET
 */
void audio_dvc_target(uint16_t target);

/**
 * audio_dvc_done() - volume verb: has the ramp reached a target?
 * @target: the target the caller set last
 *
 * True only when the ramp-done flag is set AND the live gain read-back equals @target (A14): a
 * done flag left from an earlier ramp never counts for a new target.
 *
 * Return: true when the ramp to @target is complete
 */
bool audio_dvc_done(uint16_t target);

/**
 * audio_fifo_watch() - receiver verb: arm or disarm the FIFO watchdog (A9)
 * @on: true = clear the FIFO flags and arm, false = disarm
 */
void audio_fifo_watch(bool on);

/**
 * board_amp_mute() - board hook: amp mute pin (spec/board/pcb800869_audio.tsv amp_mute_*)
 * @mute: true = muted (the safe state), false = released
 */
void board_amp_mute(bool mute);

void svc_audio_init(void);
void svc_audio_step(const struct audio_view *v, uint16_t now_ms);
uint8_t svc_audio_state(void);
uint8_t svc_audio_ramp_faults(void);

#endif
