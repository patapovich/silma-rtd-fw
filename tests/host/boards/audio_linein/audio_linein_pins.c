// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Compile check of a board with a line-in (audio.tsv beside this file): its two pins. The DAC side
 * is the one of board/<board>/audio_out.c. No such board exists.
 */
#include "board.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/audio/audio.h"

void board_linein_pins(void)
{
	reg_wr_byte(SYS_PINFN_AUDIO_LINE_L, SYS_PINFN_AUDIO_LINE_L_FN_AUDIO);
	reg_wr_byte(SYS_PINFN_AUDIO_LINE_R, SYS_PINFN_AUDIO_LINE_R_FN_AUDIO);
}
