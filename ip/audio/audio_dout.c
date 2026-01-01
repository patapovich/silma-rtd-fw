// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Digital audio outputs I2S and SPDIF (spec/audio/README.md A17, A18, S12), for a board that has an
 * external codec in place of the chip's DAC. The receiver gives the clock and the samples
 * (ip/hdmi_rx/mac_audio_play.c switches its lines), so there is nothing to charge and no stage to
 * wait for. No board has it: a compile check (make AUDIO=dout), never run on a chip.
 */
#include "board.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/audio/audio.h"

void audio_out_stage(uint8_t stage)
{
	if (stage != AUD_OUT_INIT)
		return;
	reg_fwr_name(AUDIO_DIG_SRC_I2S, AUDIO_DIG_SRC_I2S_RX);
	reg_fwr_name(AUDIO_DIG_SRC_SPDIF, AUDIO_DIG_SRC_SPDIF_RX);
	board_audio_pins();
}

/**
 * audio_out_range() - the codec follows the bit clock: no range to set
 * @range: AUDIO_RANGE_* of lib/audio_play.h
 *
 * Context: main.
 */
void audio_out_range(uint8_t range)
{
	(void)range;
}
