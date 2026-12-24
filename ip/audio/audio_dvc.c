// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Digital volume block and peak detector (spec/seq/audio_out.tsv, spec/audio/README.md A13, A14).
 * The block sits behind every receiver and in front of the DAC. Its target after reset is full
 * scale, so the service sets 0 before any output opens.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/audio/audio.h"

/**
 * audio_dvc_init() - volume block: the DAC plays the receivers, the ramp counter starts anew
 *
 * See spec/seq/audio_out.tsv. The ramp form is the reset state (1/8 dB steps up and down).
 *
 * Context: main.
 */
void audio_dvc_init(void)
{
	reg_fwr_name(AUDIO_DAC_SRC_SRC, AUDIO_DAC_SRC_SRC_RX);
	reg_upd(AUDIO_DVC_CTRL_REG, AUDIO_DVC_CTRL_AUD_CNT_DISABLE_MASK,
		AUDIO_DVC_CTRL_AUD_CNT_DISABLE_MASK);
	reg_upd(AUDIO_DVC_CTRL_REG, AUDIO_DVC_CTRL_AUD_CNT_DISABLE_MASK, REG_FIELDS_OFF);
}

/**
 * audio_dvc_window() - longest wait of a ramp step for a zero cross
 * @samples: the window, lib/audio_play.h audio_play_window()
 *
 * Context: main.
 */
void audio_dvc_window(uint8_t samples)
{
	reg_upd(AUDIO_DVC_ZC_H_REG, AUDIO_DVC_ZC_H_DVC_ZC_WIN_MASK, REG_FIELDS_OFF);
	reg_wr(AUDIO_DVC_ZC_L_REG, samples);
}

/**
 * audio_dvc_direct() - volume 0 at once instead of by the ramp
 * @on: 0 = back to the ramp; else the target and the gain in use are 0 now
 *
 * The ramp runs with the samples only: behind a closed output gate it never ends. The caller keeps
 * that gate closed while @on is set, so the step is not heard.
 *
 * Context: main.
 */
void audio_dvc_direct(uint8_t on)
{
	if (on == 0u) {
		reg_upd(AUDIO_DVC_CTRL_REG, AUDIO_DVC_CTRL_DVC_EN_MASK, AUDIO_DVC_CTRL_DVC_EN_MASK);
		return;
	}
	reg_upd(AUDIO_DVC_CTRL_REG, AUDIO_DVC_CTRL_DVC_EN_MASK, REG_FIELDS_OFF);
	audio_dvc_target(0u);
}

void audio_dvc_target(uint16_t target)
{
	reg_upd(AUDIO_DVC_GAIN_H_REG, AUDIO_DVC_GAIN_H_DVC_GAIN_MASK, HI8(target));
	reg_wr(AUDIO_DVC_GAIN_L_REG, LO8(target));
	reg_upd(AUDIO_DVC_READ_H_REG, AUDIO_DVC_READ_H_DVC_GAIN_DB_MASK,
		AUDIO_DVC_READ_H_DVC_GAIN_DB_MASK);
}

uint16_t audio_dvc_gain(void)
{
	uint8_t h = reg_frd(AUDIO_DVC_READ_H_DVC_GAIN_READ);

	return U16(h, reg_rd(AUDIO_DVC_READ_L_REG));
}

bool audio_dvc_done(uint16_t target)
{
	return reg_ftest(AUDIO_DVC_DONE_DVC_DONE) != 0u && audio_dvc_gain() == target;
}

/**
 * audio_peak_set() - peak detector of both channels on with a new threshold, or off
 * @level: threshold in 1/128 of full scale (bit 7 has no effect); 0 = detector off
 *
 * Context: main.
 */
void audio_peak_set(uint8_t level)
{
	reg_upd(AUDIO_PEAK_CTRL_REG, AUDIO_PEAK_CTRL_PDETECT_ENABLE_MASK, REG_FIELDS_OFF);
	if (level == 0u)
		return;
	/* the flags are latched */
	reg_wr_byte(AUDIO_PEAK_CTRL,
		    AUDIO_PEAK_CTRL_PEAK_OVFL_DET_L_CLEAR | AUDIO_PEAK_CTRL_PEAK_OVFL_DET_R_CLEAR);
	reg_wr(AUDIO_PEAK_TH_L2_REG, level);
	reg_wr(AUDIO_PEAK_TH_R2_REG, level);
	reg_upd(AUDIO_PEAK_CTRL_REG, AUDIO_PEAK_CTRL_PDETECT_ENABLE_MASK,
		AUDIO_PEAK_CTRL_PDETECT_ENABLE_MASK);
}

/**
 * audio_peak_flags() - which channels are above the threshold
 *
 * Context: main.
 * Return: bit 1 = left, bit 0 = right
 */
uint8_t audio_peak_flags(void)
{
	return (uint8_t)(reg_rd(AUDIO_PEAK_CTRL_REG) & (AUDIO_PEAK_CTRL_PEAK_OVFL_DET_L_MASK |
							AUDIO_PEAK_CTRL_PEAK_OVFL_DET_R_MASK));
}
