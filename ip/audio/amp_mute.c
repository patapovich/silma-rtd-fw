// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The mute of the speaker amplifier: the pin "amplifier mute" of the board's file. The amplifier
 * stays muted in every image (amp_release = forbidden in spec/board/<board>_audio.tsv): the one
 * value this file writes to its pin is the muted one.
 */
#include "board.h"
#include "board_gen.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/audio/audio.h"
#include "svc/svc_audio.h"

STATIC_ASSERT(BOARD_AUDIO_AMP_RELEASE == 0, "no board has a way to release its amplifier");

void audio_amp_mute(bool mute)
{
	(void)mute; /* never released */
	reg_wr(BOARD_PIN_AMP_MUTE_REG, BOARD_PIN_AMP_MUTE_ON);
}
