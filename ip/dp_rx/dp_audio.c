// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The receiver's side of playing DP audio (spec/seq/dprx_audio.tsv): the samples of the secondary
 * data packets go through a buffer whose level steers the shared audio PLL. Every register is in
 * page B6 and belongs to this file; the stream attributes of the same page are ip/dp_rx/dp_rx.c's.
 * Code bank 7, as the caller svc/svc_audio_run.c. Main context, receive path = DP.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/dp_rx/dp_audio.h"
#include "ip/hdmi_rx/mac_audio.h" /* rxaud, RXAUD_* */

#define FIELD_ON  1u
#define FIELD_OFF 0u

#define BUF_FLAGS   (DPRX_AUD_BUF_ABUF_OVFL_MASK | DPRX_AUD_BUF_ABUF_UDFL_MASK)
#define BUF_WATCHES (DPRX_AUD_WDG_AWD_BY_ABUF_OVF_EN_MASK | DPRX_AUD_WDG_AWD_BY_ABUF_UDF_EN_MASK)

/*
 * polls (10 ms each) that agree on the other state before the mute of the VB-ID changes: a
 * lane with bit errors shows a wrong VB-ID in 2 to 4 % of the reads, and the
 * picture side waits the same 50 ms
 */
#define AMUTE_POLLS 5u

static struct {
	uint8_t on;    /* RXAUD_AVMUTE or 0: the state the service sees */
	uint8_t polls; /* polls in a row that say otherwise */
} XDATA amute;

/* set-up writes of whole registers, in the order of spec/seq/dprx_audio.tsv */
static const struct {
	uint16_t reg;
	uint8_t v;
} CODE dp_set[] = {
	{ DPRX_AUD_TH_H0_REG, REG_FIELDS_OFF },
	{ DPRX_AUD_TH_H1_REG, REG_FIELDS_OFF },
	{ DPRX_AUD_TH_NONE_REG, DPRX_AUD_TH_NONE_AUD_TH_NOAUDIO_WINDOW_2MS },
	{ DPRX_AUD_TH_G1_REG, DPRX_AUD_TH_G1_AUD_TH_GROUP1_WINDOW_2MS },
	{ DPRX_AUD_TH_G2_REG, DPRX_AUD_TH_G2_AUD_TH_GROUP2_WINDOW_2MS },
	{ DPRX_AUD_TH_G3_REG, DPRX_AUD_TH_G3_AUD_TH_GROUP3_WINDOW_2MS },
	{ DPRX_SDP_RS_REG, DPRX_SDP_RS_RS_DEC_EN_MASK | DPRX_SDP_RS_RS_ERR1_CLEAR |
				   DPRX_SDP_RS_RS_ERR2_CLEAR | DPRX_SDP_RS_RS_ERR2_ENH_MODE_MASK |
				   DPRX_SDP_RS_RS_ERR2_MODE_MASK },
	{ DPRX_AUD_XTAL_DIV_REG, DPRX_AUD_XTAL_DIV_AUD_XCLK_DIV_XTAL_27M },
	{ DPRX_AUD_BDRY_I_H_REG, REG_FIELDS_OFF },
	{ DPRX_AUD_BDRY_I_L_REG, DPRX_AUD_BDRY_I_L_I_CODE_BDRY_START },
	{ DPRX_AUD_BDRY_P_H_REG, DPRX_AUD_BDRY_P_H_P_CODE_BDRY_PLAY },
	{ DPRX_AUD_BDRY_P_L_REG, DPRX_AUD_BDRY_P_L_P_CODE_BDRY_PLAY },
	{ DPRX_AUD_TRND_I_H_REG, REG_FIELDS_OFF },
	{ DPRX_AUD_TRND_I_L_REG, DPRX_AUD_TRND_I_L_I_CODE_TRND_PLAY },
	{ DPRX_AUD_TRND_P_H_REG, DPRX_AUD_TRND_P_H_P_CODE_TRND_PLAY },
	{ DPRX_AUD_TRND_P_L_REG, DPRX_AUD_TRND_P_L_P_CODE_TRND_PLAY },
	{ DPRX_AUD_ID_REG, REG_FIELDS_OFF },
	{ DPRX_AUD_S_G1_REG, DPRX_AUD_S_G1_S_CODE_GROUP1_PLAY },
	{ DPRX_AUD_S_G2_REG, DPRX_AUD_S_G2_S_CODE_GROUP2_PLAY },
	{ DPRX_AUD_S_G3_REG, DPRX_AUD_S_G3_S_CODE_GROUP3_PLAY },
	{ DPRX_AUD_D_G1_H_REG, DPRX_AUD_D_G1_H_D_CODE_PRESET_GROUP1_PLAY },
	{ DPRX_AUD_D_G1_L_REG, DPRX_AUD_D_G1_L_D_CODE_PRESET_GROUP1_PLAY },
	{ DPRX_AUD_D_G2_H_REG, DPRX_AUD_D_G2_H_D_CODE_PRESET_GROUP2_PLAY },
	{ DPRX_AUD_D_G2_L_REG, DPRX_AUD_D_G2_L_D_CODE_PRESET_GROUP2_PLAY },
	{ DPRX_AUD_D_G3_H_REG, DPRX_AUD_D_G3_H_D_CODE_PRESET_GROUP3_PLAY },
	{ DPRX_AUD_D_G3_L_REG, DPRX_AUD_D_G3_L_D_CODE_PRESET_GROUP3_PLAY },
	{ DPRX_AUD_DVC_REG, DPRX_AUD_DVC_DPAUD_FAN_EN_MASK | DPRX_AUD_DVC_DVC_DOWN_DB_STEP_EIGHTH |
				    DPRX_AUD_DVC_DVC_UP_DB_STEP_EIGHTH },
	{ DPRX_AUD_DVC_STEP_REG, DPRX_AUD_DVC_STEP_DVC_VA_PLAY },
	{ DPRX_AUD_DVC_WIN_H_REG, REG_FIELDS_OFF },
	{ DPRX_AUD_DVC_WIN_L_REG, DPRX_AUD_DVC_WIN_L_DVC_ZC_WIN_PLAY },
	{ DPRX_AUD_CH_REG, DPRX_AUD_CH_AUD_CH_EN_CLOSED },
};

/* the registers of one look (spec/audio/README.md "Debug window") */
static const uint16_t CODE dp_look[DPRX_AUDIO_LOOK_LEN] = {
	DPRX_VBID_REG,    DPRX_AUD_DET_REG,  DPRX_AUD_COUNT_H_REG, DPRX_AUD_COUNT_L_REG,
	DPRX_MAUD_H_REG,  DPRX_MAUD_M_REG,   DPRX_MAUD_L_REG,      DPRX_NAUD_H_REG,
	DPRX_NAUD_M_REG,  DPRX_NAUD_L_REG,   DPRX_AUD_CS0_REG,     DPRX_AUD_CS1_REG,
	DPRX_AUD_CS2_REG, DPRX_AUD_CS3_REG,  DPRX_AUD_CS4_REG,     DPRX_AUD_BUF_REG,
	DPRX_AUD_FSM_REG, DPRX_AUD_BDRY_REG, DPRX_AUD_CTRL_REG,
};

/* tracking off, then the nominal fine tuning code of the rate is loaded again */
static void dp_track_off(void)
{
	reg_wr_byte(DPRX_AUD_BDRY_I_L, DPRX_AUD_BDRY_I_L_I_CODE_BDRY_START);
	reg_fwr(DPRX_AUD_BDRY_TR_BDRY_EN, FIELD_OFF);
	reg_fwr(DPRX_AUD_TRND_TR_TRND_EN, FIELD_OFF);
	reg_fwr(DPRX_AUD_LOAD_AUD_LOAD_OFFSET, FIELD_ON);
}

/**
 * dprx_audio_path() - is the DP receiver the one on the receive path (A2)?
 *
 * Return: 1 = its samples reach the audio unit, 0 = the HDMI receiver's
 */
uint8_t dprx_audio_path(void)
{
	return reg_ftest(SYS_RXPATH_SEL_HDMI) == 0u ? 1u : 0u;
}

/**
 * dprx_audio_init() - set-up of the DP receiver's audio path, then the rate detector
 *
 * See spec/seq/dprx_audio.tsv. The audio PLL runs already. Afterwards the detector picks the clock
 * codes of a rate by itself; the tracking stays off until the service has judged the rate, the
 * output gate closed until dprx_audio_gate() opens it.
 */
void dprx_audio_init(void)
{
	uint8_t i;

	/* the buffer stops; the mute bit of the stream is the service's (O4), not the hardware's */
	reg_upd(DPRX_AUD_FSM_REG, DPRX_AUD_FSM_AUD_EN_MASK | DPRX_AUD_FSM_VBID_AUD_MUTE_EN_MASK,
		REG_FIELDS_OFF);
	reg_upd(DPRX_AUD_DET_REG,
		DPRX_AUD_DET_AFREQ_DET_MASK | DPRX_AUD_DET_AUD_FREQ_TIME_MASK |
			DPRX_AUD_DET_AUD_441_48_SAME_EN_MASK,
		DPRX_AUD_DET_AUD_FREQ_TIME_MS_2);
	dprx_audio_watch(0u);
	for (i = 0u; i < ARRAY_LEN(dp_set); i++)
		reg_wr(dp_set[i].reg, dp_set[i].v);
	reg_upd(DPRX_AUD_SDM_REG, DPRX_AUD_SDM_AUD_SDM_EN_MASK | DPRX_AUD_SDM_D_CODE_AUTO_EN_MASK,
		REG_FIELDS_ON);
	dp_track_off();
	reg_upd(DPRX_AUD_CTRL_REG, DPRX_AUD_CTRL_ABUF_EN_MASK | DPRX_AUD_CTRL_ATYPE_SRC_MASK,
		REG_FIELDS_ON);
	reg_fwr(DPRX_AUD_DET_AFREQ_DET, FIELD_ON);
	reg_upd(DPRX_AUD_I2S_REG,
		DPRX_AUD_I2S_DP_I2S_3_SWITCH_MASK | DPRX_AUD_I2S_DP_I2S_2_SWITCH_MASK |
			DPRX_AUD_I2S_DP_I2S_1_SWITCH_MASK | DPRX_AUD_I2S_DP_I2S_0_SWITCH_MASK,
		REG_FIELDS_ON);
	reg_upd(DPRX_AUD_SPDIF_REG,
		DPRX_AUD_SPDIF_DP_SPDIF_3_SWITCH_MASK | DPRX_AUD_SPDIF_DP_SPDIF_2_SWITCH_MASK |
			DPRX_AUD_SPDIF_DP_SPDIF_1_SWITCH_MASK |
			DPRX_AUD_SPDIF_DP_SPDIF_0_SWITCH_MASK,
		REG_FIELDS_ON);
	dprx_audio_fifo_clear();
	amute.on = 0u;
	amute.polls = 0u;
	reg_fwr(DPRX_AUD_FSM_AUD_EN, FIELD_ON);
}

/* the mute bit of the VB-ID, without its single wrong reads */
static uint8_t dp_mute(void)
{
	uint8_t v = reg_ftest(DPRX_VBID_AMUTE) != 0u ? RXAUD_AVMUTE : 0u;

	if (v == amute.on) {
		amute.polls = 0u;
	} else {
		amute.polls++;
		if (amute.polls >= AMUTE_POLLS) {
			amute.on = v;
			amute.polls = 0u;
		}
	}
	return amute.on;
}

/**
 * dprx_audio_poll() - what the stream says now, into rxaud
 *
 * Return: 0 = the set-up is gone (a reset of the DP receiver): start again; 1 = rxaud is valid
 */
uint8_t dprx_audio_poll(void)
{
	uint8_t st;
	uint8_t v;

	if (reg_ftest(DPRX_AUD_FSM_AUD_EN) == 0u || reg_ftest(DPRX_AUD_CTRL_ABUF_EN) == 0u)
		return 0u;
	v = dp_mute();
	st = reg_rd(DPRX_AUD_CTRL_REG);
	if ((st & (DPRX_AUD_CTRL_ATYPE_MASK | DPRX_AUD_CTRL_DP_ATYPE_MASK)) != 0u)
		v |= RXAUD_RAW;
	if ((reg_rd(DPRX_AUD_BUF_REG) & BUF_FLAGS) != 0u)
		v |= RXAUD_FIFO;
	rxaud.status = v;
	st = reg_rd(DPRX_AUD_COUNT_H_REG);
	rxaud.code = (uint8_t)(st >> DPRX_AUD_COUNT_H_AUD_FREQ_RANGE_SHIFT);
	rxaud.count_h = st & DPRX_AUD_COUNT_H_AUD_SP_CNT_MASK;
	rxaud.count_l = reg_rd(DPRX_AUD_COUNT_L_REG);
	return 1u;
}

/**
 * dprx_audio_track() - clock tracking of the sample buffer on or off
 * @on: 0 = off, and the nominal clock code of the rate is loaded again; else on
 *
 * A buffer whose flags stay up after a clear is started anew before the tracking (A23).
 */
void dprx_audio_track(uint8_t on)
{
	if (on == 0u) {
		dp_track_off();
		return;
	}
	dprx_audio_fifo_clear();
	if ((reg_rd(DPRX_AUD_BUF_REG) & BUF_FLAGS) != 0u) {
		reg_fwr(DPRX_AUD_FSM_AUD_EN, FIELD_OFF);
		dprx_audio_fifo_clear();
		reg_fwr(DPRX_AUD_FSM_AUD_EN, FIELD_ON);
	}
	reg_wr_byte(DPRX_AUD_BDRY_I_L, DPRX_AUD_BDRY_I_L_I_CODE_BDRY_START);
	reg_fwr(DPRX_AUD_BDRY_TR_BDRY_EN, FIELD_ON);
	reg_fwr(DPRX_AUD_TRND_TR_TRND_EN, FIELD_ON);
}

/**
 * dprx_audio_steady() - the slower tracking of a stream that has settled
 */
void dprx_audio_steady(void)
{
	reg_wr_byte(DPRX_AUD_BDRY_I_L, DPRX_AUD_BDRY_I_L_I_CODE_BDRY_STEADY);
}

/**
 * dprx_audio_gate() - output gate of the DP receiver's samples
 * @open: 0 = closed, else open
 */
void dprx_audio_gate(uint8_t open)
{
	if (open != 0u)
		reg_wr_byte(DPRX_AUD_CH, DPRX_AUD_CH_AUD_CH_EN_OPEN);
	else
		reg_wr_byte(DPRX_AUD_CH, DPRX_AUD_CH_AUD_CH_EN_CLOSED);
}

/**
 * dprx_audio_fifo_clear() - clear the overflow and underflow flags of the sample buffer
 */
void dprx_audio_fifo_clear(void)
{
	reg_wr_byte(DPRX_AUD_BUF, DPRX_AUD_BUF_ABUF_OVFL_CLEAR | DPRX_AUD_BUF_ABUF_UDFL_CLEAR);
}

/**
 * dprx_audio_watch() - arm or disarm the hardware mute on a buffer fault
 * @on: 0 = disarm; else clear the flags and arm
 */
void dprx_audio_watch(uint8_t on)
{
	if (on == 0u) {
		reg_upd(DPRX_AUD_WDG_REG, BUF_WATCHES, REG_FIELDS_OFF);
		return;
	}
	dprx_audio_fifo_clear();
	reg_upd(DPRX_AUD_WDG_REG, BUF_WATCHES, REG_FIELDS_ON);
}

/**
 * dprx_audio_stop() - gate closed, tracking, detector and sample buffer off
 */
void dprx_audio_stop(void)
{
	dprx_audio_gate(0u);
	dp_track_off();
	reg_fwr(DPRX_AUD_DET_AFREQ_DET, FIELD_OFF);
	reg_fwr(DPRX_AUD_FSM_AUD_EN, FIELD_OFF);
	reg_fwr(DPRX_AUD_CTRL_ABUF_EN, FIELD_OFF);
}

/**
 * dprx_audio_look() - one look at the audio stream while the DP receiver is on the receive path
 * @out: DPRX_AUDIO_LOOK_LEN bytes out
 *
 * Takes the last complete audio M / N pair into its registers (they read 0 without it), then reads;
 * no flag is cleared.
 *
 * Context: main; BANKED: code bank 7.
 *
 * Return: 1 = done, 0 = the HDMI receiver is on the receive path, nothing read
 */
uint8_t dprx_audio_look(uint8_t XDATA *out) BANKED
{
	uint8_t i;

	if (dprx_audio_path() == 0u)
		return 0u;
	reg_fwr_name(DPRX_MSA_CTRL_MN_AUDIO_POPUP, DPRX_MSA_CTRL_MN_AUDIO_POPUP_POPUP);
	for (i = 0u; i < DPRX_AUDIO_LOOK_LEN; i++)
		*out++ = reg_rd(dp_look[i]);
	return 1u;
}
