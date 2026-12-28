// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Board side of the audio outputs (spec/board/pcb800869_audio.tsv): the pins of the DAC and the
 * mute of the speaker amplifier. The amplifier stays muted in every image (amp_release =
 * forbidden): the one value this file writes to its pin is the muted one.
 */
#include "board.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "svc/svc_audio.h"
#include "board_gen.h"

STATIC_ASSERT(BOARD_AUDIO_AMP_RELEASE == 0, "PCB800869 has no way to release its amplifier");

/**
 * board_audio_pins() - give pins 71-75 to the audio DAC: reference, speaker and headphone outputs
 *
 * Context: main, before the DAC gets its power.
 */
void board_audio_pins(void)
{
	reg_wr_byte(SYS_PINFN_AUDIO_REF, SYS_PINFN_AUDIO_REF_FN_AUDIO);
	reg_wr_byte(SYS_PINFN_AUDIO_SPK_L, SYS_PINFN_AUDIO_SPK_L_FN_AUDIO);
	reg_wr_byte(SYS_PINFN_AUDIO_SPK_R, SYS_PINFN_AUDIO_SPK_R_FN_AUDIO);
	reg_wr_byte(SYS_PINFN_AUDIO_HP_L, SYS_PINFN_AUDIO_HP_L_FN_AUDIO);
	reg_wr_byte(SYS_PINFN_AUDIO_HP_R, SYS_PINFN_AUDIO_HP_R_FN_AUDIO);
}

void board_amp_mute(bool mute)
{
	(void)mute; /* never released on this board */
	reg_wr(BOARD_PIN_AMP_MUTE_REG, BOARD_PIN_AMP_MUTE_ON);
}
