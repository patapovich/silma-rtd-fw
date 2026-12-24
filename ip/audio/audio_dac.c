// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Stereo DAC and its analog outputs (spec/seq/audio_out.tsv, spec/audio/README.md A15, A16, O5):
 * the stages of the start without a pop and the way down. The times between the stages belong to
 * svc/svc_audio.c.
 */
#include "board.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/audio/audio.h"

/* the outputs rest on the common mode voltage while they switch */
static void dac_vcm_on(void)
{
	reg_upd(AUDIO_ANA_CTRL_REG, AUDIO_ANA_CTRL_REG_VCM_READY_MASK,
		AUDIO_ANA_CTRL_REG_VCM_READY_MASK);
}

static void dac_vcm_off(void)
{
	reg_upd(AUDIO_ANA_CTRL_REG, AUDIO_ANA_CTRL_REG_VCM_READY_MASK, REG_FIELDS_OFF);
}

/* power, pop suppression, clock; the outputs stay muted */
static void dac_power_on(void)
{
	board_audio_pins();
	reg_upd(AUDIO_DAC_PWR_REG,
		AUDIO_DAC_PWR_REG_POW_DAC_MASK | AUDIO_DAC_PWR_REG_POW_DACVREF_MASK |
			AUDIO_DAC_PWR_REG_POW_DF2SE_MASK | AUDIO_DAC_PWR_REG_POW_MBIAS_MASK |
			AUDIO_DAC_PWR_REG_POW_VCM_MASK,
		AUDIO_DAC_PWR_REG_POW_DAC_MASK | AUDIO_DAC_PWR_REG_POW_DACVREF_MASK |
			AUDIO_DAC_PWR_REG_POW_DF2SE_MASK | AUDIO_DAC_PWR_REG_POW_MBIAS_MASK |
			AUDIO_DAC_PWR_REG_POW_VCM_MASK);
	reg_upd(AUDIO_DAC_PWR_REG, AUDIO_DAC_PWR_REG_POW_AOUT_MASK,
		AUDIO_DAC_PWR_REG_POW_AOUT_MASK);
	reg_upd(AUDIO_DAC_PWR_REG, AUDIO_DAC_PWR_REG_POW_HPOUT_MASK,
		AUDIO_DAC_PWR_REG_POW_HPOUT_MASK);
	reg_upd(AUDIO_DA_CLK_REG, AUDIO_DA_CLK_DEPOP_CLK_EN_MASK, AUDIO_DA_CLK_DEPOP_CLK_EN_MASK);
	reg_upd(AUDIO_DAC_DEPOP_REG,
		AUDIO_DAC_DEPOP_REG_POW_DEPOP_MASK | AUDIO_DAC_DEPOP_REG_POW_DEPOP_CK_MASK |
			AUDIO_DAC_DEPOP_REG_POW_DEPOP_CORE_MASK |
			AUDIO_DAC_DEPOP_REG_POW_DEPOP_OP_MASK,
		AUDIO_DAC_DEPOP_REG_POW_DEPOP_MASK | AUDIO_DAC_DEPOP_REG_POW_DEPOP_CK_MASK |
			AUDIO_DAC_DEPOP_REG_POW_DEPOP_CORE_MASK |
			AUDIO_DAC_DEPOP_REG_POW_DEPOP_OP_MASK);
	reg_upd(AUDIO_DA_CTRL_REG, AUDIO_DA_CTRL_DA_DITHER_SEL_MASK, REG_FIELDS_OFF);
	/* the DAC's own mute off, samples from the volume block */
	reg_upd(AUDIO_DA_MUTE_REG,
		AUDIO_DA_MUTE_DA_MUTE_L_MASK | AUDIO_DA_MUTE_DA_MUTE_R_MASK |
			AUDIO_DA_MUTE_DAC_PCM_INSEL_MASK,
		REG_FIELDS_OFF);
	dac_vcm_on();
}

/* back to pop suppression with the drivers off, then everything off */
static void dac_power_off(void)
{
	dac_vcm_off();
	reg_upd(AUDIO_LINE_OUT_REG, AUDIO_LINE_OUT_REG_AOUT_NORM_MASK, REG_FIELDS_OFF);
	reg_upd(AUDIO_HP_OUT_REG, AUDIO_HP_OUT_REG_HP_NORM_MASK, REG_FIELDS_OFF);
	reg_upd(AUDIO_LINE_OUT_REG,
		AUDIO_LINE_OUT_REG_MUTE_AOUT_L_MASK | AUDIO_LINE_OUT_REG_MUTE_AOUT_R_MASK,
		AUDIO_LINE_OUT_REG_MUTE_AOUT_L_MASK | AUDIO_LINE_OUT_REG_MUTE_AOUT_R_MASK);
	reg_upd(AUDIO_HP_OUT_REG,
		AUDIO_HP_OUT_REG_MUTE_HPOUT_L_MASK | AUDIO_HP_OUT_REG_MUTE_HPOUT_R_MASK,
		AUDIO_HP_OUT_REG_MUTE_HPOUT_L_MASK | AUDIO_HP_OUT_REG_MUTE_HPOUT_R_MASK);
	dac_vcm_on();
	dac_vcm_off();
	reg_upd(AUDIO_DA_CLK_REG, AUDIO_DA_CLK_DEPOP_CLK_EN_MASK, REG_FIELDS_OFF);
	reg_upd(AUDIO_DAC_PWR_REG,
		AUDIO_DAC_PWR_REG_POW_DAC_MASK | AUDIO_DAC_PWR_REG_POW_DACVREF_MASK |
			AUDIO_DAC_PWR_REG_POW_DF2SE_MASK | AUDIO_DAC_PWR_REG_POW_MBIAS_MASK |
			AUDIO_DAC_PWR_REG_POW_VCM_MASK | AUDIO_DAC_PWR_REG_POW_AOUT_MASK |
			AUDIO_DAC_PWR_REG_POW_HPOUT_MASK,
		REG_FIELDS_OFF);
	reg_upd(AUDIO_DAC_DEPOP_REG,
		AUDIO_DAC_DEPOP_REG_POW_DEPOP_MASK | AUDIO_DAC_DEPOP_REG_POW_DEPOP_CK_MASK |
			AUDIO_DAC_DEPOP_REG_POW_DEPOP_CORE_MASK |
			AUDIO_DAC_DEPOP_REG_POW_DEPOP_OP_MASK,
		REG_FIELDS_OFF);
}

void audio_out_stage(uint8_t stage)
{
	switch (stage) {
	case AUD_OUT_INIT:
		dac_power_on();
		break;
	case AUD_OUT_CHARGE: /* both outputs selected: they are powered since INIT */
		dac_vcm_on();
		break;
	case AUD_OUT_DEPOP: /* the output drivers on, still in pop suppression */
		dac_vcm_off();
		reg_upd(AUDIO_LINE_OUT_REG,
			AUDIO_LINE_OUT_REG_MUTE_AOUT_L_MASK | AUDIO_LINE_OUT_REG_MUTE_AOUT_R_MASK,
			REG_FIELDS_OFF);
		reg_upd(AUDIO_HP_OUT_REG,
			AUDIO_HP_OUT_REG_MUTE_HPOUT_L_MASK | AUDIO_HP_OUT_REG_MUTE_HPOUT_R_MASK,
			REG_FIELDS_OFF);
		dac_vcm_on();
		break;
	case AUD_OUT_NORMAL:
		reg_upd(AUDIO_LINE_OUT_REG, AUDIO_LINE_OUT_REG_AOUT_NORM_MASK,
			AUDIO_LINE_OUT_REG_AOUT_NORM_MASK);
		reg_upd(AUDIO_HP_OUT_REG, AUDIO_HP_OUT_REG_HP_NORM_MASK,
			AUDIO_HP_OUT_REG_HP_NORM_MASK);
		dac_vcm_off();
		break;
	default: /* AUD_OUT_OFF */
		dac_power_off();
		break;
	}
}

/**
 * audio_out_range() - DAC clock range of the sample rate
 * @range: AUDIO_RANGE_* of lib/audio_play.h
 *
 * Context: main.
 */
void audio_out_range(uint8_t range)
{
	reg_fwr_rt(AUDIO_DA_CLK_DA_CLK_RATE, range);
}
