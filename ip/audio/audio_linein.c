// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Line-in converter of the chip (spec/seq/audio_linein.tsv, spec/audio/README.md S13), for a board
 * whose description lists linein among its inputs. The samples go through the volume block to the
 * DAC, so the mute and volume order of svc/svc_audio.c stays; the audio PLL at the 48 kHz clock is
 * the receiver's side (hdmirx_audio_linein()). No board has it: make AUDIO=linein is a compile
 * check, and an image with it ran on PCB800869 with open inputs.
 */
#include "board.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/audio/audio.h"

/*
 * Power, offset cancellation, the converter's own mute, gains. The mute bits and the gain codes
 * take effect with ad_gain_db only: written before the mute is off, it leaves every sample at 0
 *.
 */
static void linein_start(void)
{
	board_linein_pins();
	reg_upd(AUDIO_AD_CTRL_REG,
		AUDIO_AD_CTRL_ADDA_LP_EN_MASK | AUDIO_AD_CTRL_AD_HPF_EN_MASK |
			AUDIO_AD_CTRL_AD_ZDET_FUNC_MASK,
		AUDIO_AD_CTRL_AD_HPF_EN_MASK | AUDIO_AD_CTRL_AD_ZDET_FUNC_PLAY);
	reg_upd(AUDIO_AD_PWR_REG, AUDIO_AD_PWR_REG_POW_ADC_MASK | AUDIO_AD_PWR_POW_ADC_2_MASK,
		AUDIO_AD_PWR_REG_POW_ADC_MASK | AUDIO_AD_PWR_POW_ADC_2_MASK);
	/* shared with the DAC, which has them on already */
	reg_upd(AUDIO_DAC_PWR_REG,
		AUDIO_DAC_PWR_REG_POW_MBIAS_MASK | AUDIO_DAC_PWR_REG_POW_VCM_MASK,
		AUDIO_DAC_PWR_REG_POW_MBIAS_MASK | AUDIO_DAC_PWR_REG_POW_VCM_MASK);
	reg_upd(AUDIO_AD_CTRL0_REG, AUDIO_AD_CTRL0_CHOP_CLK_MASK | AUDIO_AD_CTRL0_REG_CHOPCK_MASK,
		AUDIO_AD_CTRL0_CHOP_CLK_PLAY | AUDIO_AD_CTRL0_REG_CHOPCK_MASK);
	reg_upd(AUDIO_AD_FE_GAIN_REG,
		AUDIO_AD_FE_GAIN_REG_AFE_VOL_L_MASK | AUDIO_AD_FE_GAIN_REG_AFE_VOL_R_MASK,
		AUDIO_AD_FE_GAIN_REG_AFE_VOL_L_M5DB | AUDIO_AD_FE_GAIN_REG_AFE_VOL_R_M5DB);
	reg_upd(AUDIO_AD_PWR_REG, AUDIO_AD_PWR_INBUF_BYPASS_MASK, AUDIO_AD_PWR_INBUF_BYPASS_MASK);
	reg_wr(AUDIO_AD_MUTE_REG, REG_FIELDS_OFF);
	reg_upd(AUDIO_AD_GAIN_L_REG, AUDIO_AD_GAIN_L_AD_GAIN_L_MASK,
		AUDIO_AD_GAIN_L_AD_GAIN_L_UNITY);
	reg_upd(AUDIO_AD_GAIN_R_REG, AUDIO_AD_GAIN_R_AD_GAIN_R_MASK,
		AUDIO_AD_GAIN_R_AD_GAIN_R_UNITY);
	reg_upd(AUDIO_AD_GAIN_L_REG, AUDIO_AD_GAIN_L_AD_GAIN_DB_MASK,
		AUDIO_AD_GAIN_L_AD_GAIN_DB_MASK);
}

/**
 * audio_linein() - the volume block and the DAC play the line-in, or the receivers again
 * @on: 0 = the receivers, converter muted and without power; else the line-in
 *
 * See spec/seq/audio_linein.tsv. The caller has the volume at 0, the DAC powered and, for the
 * line-in, its clock running (hdmirx_audio_linein()).
 *
 * Context: main.
 */
void audio_linein(uint8_t on)
{
	if (on != 0u) {
		linein_start();
		reg_upd(AUDIO_DA_MUTE_REG, AUDIO_DA_MUTE_DAC_PCM_INSEL_MASK,
			AUDIO_DA_MUTE_DAC_PCM_INSEL_MASK);
		reg_fwr_name(AUDIO_DAC_SRC_SRC, AUDIO_DAC_SRC_SRC_LINE_IN);
		reg_upd(AUDIO_DVC_CTRL_REG, AUDIO_DVC_CTRL_AUD_CNT_DISABLE_MASK,
			AUDIO_DVC_CTRL_AUD_CNT_DISABLE_MASK);
		reg_upd(AUDIO_DVC_CTRL_REG, AUDIO_DVC_CTRL_AUD_CNT_DISABLE_MASK, REG_FIELDS_OFF);
		return;
	}
	audio_dvc_init();
	reg_upd(AUDIO_DA_MUTE_REG, AUDIO_DA_MUTE_DAC_PCM_INSEL_MASK, REG_FIELDS_OFF);
	reg_upd(AUDIO_AD_MUTE_REG, AUDIO_AD_MUTE_AD_MUTE_L_MASK | AUDIO_AD_MUTE_AD_MUTE_R_MASK,
		AUDIO_AD_MUTE_AD_MUTE_L_MASK | AUDIO_AD_MUTE_AD_MUTE_R_MASK);
	reg_upd(AUDIO_AD_PWR_REG,
		AUDIO_AD_PWR_REG_POW_ADC_MASK | AUDIO_AD_PWR_POW_ADC_2_MASK |
			AUDIO_AD_PWR_INBUF_BYPASS_MASK,
		REG_FIELDS_OFF);
}
