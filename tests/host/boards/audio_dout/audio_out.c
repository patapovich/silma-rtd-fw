// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Compile check of a board with digital audio outputs (audio.tsv beside this file): I2S on pins
 * 71-73, SPDIF on pin 74, the shutdown pin of the codec's amplifier on pin 81. No such board
 * exists.
 */
#include "board.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/audio/audio.h"
#include "svc/svc_audio.h"

STATIC_ASSERT(BOARD_AUDIO_AMP_RELEASE == 1, "audio_amp_mute() below releases the amplifier");

/**
 * audio_pins() - give the pins to the digital outputs
 *
 * Context: main.
 */
void audio_pins(void)
{
	reg_wr_byte(SYS_PINFN_AUDIO_REF, SYS_PINFN_AUDIO_REF_FN_I2S);
	reg_wr_byte(SYS_PINFN_AUDIO_SPK_L, SYS_PINFN_AUDIO_SPK_L_FN_I2S);
	reg_wr_byte(SYS_PINFN_AUDIO_SPK_R, SYS_PINFN_AUDIO_SPK_R_FN_I2S);
	reg_wr_byte(SYS_PINFN_AUDIO_HP_L, SYS_PINFN_AUDIO_HP_L_FN_SPDIF);
}

void audio_amp_mute(bool mute)
{
	if (mute)
		reg_wr_byte(SYS_PIN_AMP_MUTE, SYS_PIN_AMP_MUTE_PORT84_PIN_REG_HIGH);
	else
		reg_wr_byte(SYS_PIN_AMP_MUTE, SYS_PIN_AMP_MUTE_PORT84_PIN_REG_LOW);
}
