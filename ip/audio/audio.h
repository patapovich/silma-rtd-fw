/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Audio core behind the receivers (design:audio): the digital volume block with the peak detector
 * (ip/audio/audio_dvc.c) and the DAC with its outputs (ip/audio/audio_dac.c). Verbs only; the
 * order and the times are svc/svc_audio.c's. Main context, code bank 7 (docs/banking.md): callers
 * in the same bank, the verbs call the common area only.
 */
#ifndef SILMA_IP_AUDIO_AUDIO_H
#define SILMA_IP_AUDIO_AUDIO_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* audio_out_stage stages (DAC verb codes, spec/audio/README.md A16, O5) */
#define AUD_OUT_OFF    0u /* depop with the drivers off, then all DAC power off */
#define AUD_OUT_INIT   1u /* power, clock, common mode; outputs muted */
#define AUD_OUT_CHARGE 2u /* outputs selected */
#define AUD_OUT_DEPOP  3u /* output drivers on */
#define AUD_OUT_NORMAL 4u /* normal mode: DAC ready */

/**
 * audio_out_stage() - move the DAC to a stage (A16, O5)
 * @stage: AUD_DAC_*
 */
void audio_out_stage(uint8_t stage);
void audio_out_range(uint8_t range);

/**
 * audio_dvc_target() - set the 14-bit volume target and apply it (A14)
 * @target: 0 .. AUDIO_DVC_TARGET
 */
void audio_dvc_target(uint16_t target);

/**
 * audio_dvc_done() - has the volume ramp reached a target?
 * @target: the target the caller set last
 *
 * True only when the ramp-done flag is set AND the gain in use equals @target (A14): a done flag
 * left from an earlier ramp never counts for a new target.
 *
 * Return: true when the ramp to @target is complete
 */
bool audio_dvc_done(uint16_t target);

/**
 * audio_dvc_gain() - gain in use
 *
 * Return: the 14-bit read-back (A14)
 */
uint16_t audio_dvc_gain(void);
void audio_dvc_init(void);
void audio_dvc_window(uint8_t samples);
void audio_dvc_direct(uint8_t on);
void audio_peak_set(uint8_t level);
uint8_t audio_peak_flags(void);

void audio_pins(void); /* ip/audio/audio_pins.c: the pins of the outputs */

/**
 * audio_amp_mute() - the mute pin of the speaker amplifier (ip/audio/amp_mute.c)
 * @mute: true = muted (the safe state), false = released
 */
void audio_amp_mute(bool mute);

/* a board with a line-in only (BOARD_AUDIO_LINE_IN): ip/audio/audio_linein.c, the board's pins */
void audio_linein(uint8_t on);

/**
 * board_linein_pins() - board hook: give the two pins of the line-in to its converter
 *
 * Context: main, before the converter gets its power.
 */
void board_linein_pins(void);

#endif /* SILMA_IP_AUDIO_AUDIO_H */
