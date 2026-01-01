// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The pins of the audio DAC. They have this one job in the chip: a board only says that it uses
 * the DAC (hw/boards/<board>.conf, audio = dac).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/audio/audio.h"

/**
 * audio_pins() - give the DAC its pins (RL6492: 71-75): reference, speakers, headphones
 *
 * Context: main, before the DAC gets its power.
 */
void audio_pins(void)
{
	reg_wr_byte(SYS_PINFN_AUDIO_REF, SYS_PINFN_AUDIO_REF_FN_AUDIO);
	reg_wr_byte(SYS_PINFN_AUDIO_SPK_L, SYS_PINFN_AUDIO_SPK_L_FN_AUDIO);
	reg_wr_byte(SYS_PINFN_AUDIO_SPK_R, SYS_PINFN_AUDIO_SPK_R_FN_AUDIO);
	reg_wr_byte(SYS_PINFN_AUDIO_HP_L, SYS_PINFN_AUDIO_HP_L_FN_AUDIO);
	reg_wr_byte(SYS_PINFN_AUDIO_HP_R, SYS_PINFN_AUDIO_HP_R_FN_AUDIO);
}
