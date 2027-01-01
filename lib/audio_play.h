/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The audio math an image needs while it plays (design:audio, spec/audio/README.md S4): does the
 * sample count fit the rate code, the DAC clock range and the zero-cross window of a rate, the
 * volume law. 8 / 16-bit only, so it is small; the 32-bit math of the N / CTS judge stays in
 * lib/audio.c, which no image links and the host test compares this file with.
 */
#ifndef SILMA_LIB_AUDIO_PLAY_H
#define SILMA_LIB_AUDIO_PLAY_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/*
 * 2 ms counts summed for one verdict on the rate: the count of one window moves by 2
 *, the sum of eight tells 34.2 kHz from 32 kHz
 */
#define AUDIO_LOOKS 8u
/* highest rate code that is judged, 192 kHz (spec/audio/README.md A4) */
#define AUDIO_CODE_TOP 9u

/* audio_play_range() answers: the field values of the DAC clock register (A12) */
#define AUDIO_RANGE_LOW  0u /* up to 64 kHz */
#define AUDIO_RANGE_MID  1u /* up to 128 kHz */
#define AUDIO_RANGE_HIGH 2u /* above 128 kHz */

/* volume law (spec/audio/README.md C1): 0-100 linear to the 14-bit volume target */
#define AUDIO_VOL_MAX    100u    /* top of the stock volume scale */
#define AUDIO_DVC_TARGET 0x3FFFu /* 14-bit full scale of the volume target (A14) */

bool audio_play_rate_fits(uint8_t code, uint16_t sum);
uint8_t audio_play_range(uint8_t code);
uint8_t audio_play_window(uint8_t code);
uint16_t audio_vol_target(uint8_t vol);

#endif
