// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The receiver's side of playing HDMI audio (spec/seq/rx_audio_play.tsv): audio PLL, clock codes,
 * clock tracking, FIFO flags with their watchdog, and the internal sine generator. Code bank 7, as
 * the callers (svc/svc_audio.c, svc/svc_audio_run.c). Main context, receiver powered and after
 * hdmirx_mac_init().
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/mac_audio.h"
#include "ip/hdmi_rx/mac_audio_port.h"
#include "svc/svc_audio.h"

#define PLL_CAL_2 2u /* hdmirx_audio_pll step of the second calibration bit */

/* detector and automatic load of the clock codes: both on while the receiver plays */
#define DET_PLAY \
	(HDMIRX_P_AUDIO_DET_AUDIO_FREQ_DETECT_MASK | HDMIRX_P_AUDIO_DET_AUTO_LOAD_SCODE_MASK)
#define TRACK_ON (HDMIRX_P_AUD_TRACK_ETFD_MASK | HDMIRX_P_AUD_TRACK_ETFBC_MASK)
/* every line of the receiver: the volume block hangs on them (CA[62]) */
#define OUT_ALL                                                              \
	(HDMIRX_P_AUDIO_OUT_SPDIFO1_MASK | HDMIRX_P_AUDIO_OUT_SPDIFO2_MASK | \
	 HDMIRX_P_AUDIO_OUT_SPDIFO3_MASK | HDMIRX_P_AUDIO_OUT_SPDIFO4_MASK | \
	 HDMIRX_P_AUDIO_OUT_I2SO1_MASK | HDMIRX_P_AUDIO_OUT_I2SO2_MASK |     \
	 HDMIRX_P_AUDIO_OUT_I2SO3_MASK | HDMIRX_P_AUDIO_OUT_I2SO4_MASK)
#define GATE_OPEN    (HDMIRX_P_AVMUTE_CTRL_AUIDO_OUTPUT_EN_MASK | HDMIRX_P_AVMUTE_CTRL_AOMC_MASK)
#define FIFO_WATCHES (HDMIRX_P_WDG0_AWDFO_MASK | HDMIRX_P_WDG0_AWDFU_MASK)
#define FIFO_FLAGS   (HDMIRX_STATUS_AFIFOOF_MASK | HDMIRX_STATUS_AFIFOUF_MASK)
#define FIFO_CTRL_ALL                                                                       \
	(HDMIRX_P_AUD_FIFO_CTRL_AOEM_MASK | HDMIRX_P_AUD_FIFO_CTRL_AUDIO_TEST_ENABLE_MASK | \
	 HDMIRX_P_AUD_FIFO_CTRL_MGC_MASK | HDMIRX_P_AUD_FIFO_CTRL_AFIFOWE_MASK |            \
	 HDMIRX_P_AUD_FIFO_CTRL_AFIFORE_MASK)
/* the reset state without the generator: the hardware runs the output flow (A13) */
#define FIFO_CTRL_PLAY                                                        \
	(HDMIRX_P_AUD_FIFO_CTRL_AOEM_MASK | HDMIRX_P_AUD_FIFO_CTRL_MGC_MASK | \
	 HDMIRX_P_AUD_FIFO_CTRL_AFIFORE_MASK)

/* whole-byte port writes of hdmirx_audio_play_init() */
static const struct {
	uint8_t index;
	uint8_t v;
} CODE play_set[] = {
	{ HDMIRX_P_AUD_LOAD_TIME_L_INDEX, HDMIRX_P_AUD_LOAD_TIME_L_LDP_TIME_PLAY },
	{ HDMIRX_P_AUD_TREND_I_H_INDEX, HDMIRX_P_AUD_TREND_I_H_ICT0_START },
	{ HDMIRX_P_AUD_TREND_I_L_INDEX, HDMIRX_P_AUD_TREND_I_L_ICT1_START },
	{ HDMIRX_P_AUD_TREND_P_H_INDEX, HDMIRX_P_AUD_TREND_P_H_PCT0_START },
	{ HDMIRX_P_AUD_TREND_P_L_INDEX, HDMIRX_P_AUD_TREND_P_L_PCT1_START },
	{ HDMIRX_P_AUD_BOUND_I_H_INDEX, HDMIRX_P_AUD_BOUND_I_H_ICB0_START },
	{ HDMIRX_P_AUD_BOUND_I_L_INDEX, HDMIRX_P_AUD_BOUND_I_L_ICB1_START },
	{ HDMIRX_P_AUD_BOUND_P_H_INDEX, HDMIRX_P_AUD_BOUND_P_H_PCB0_START },
	{ HDMIRX_P_AUD_BOUND_P_L_INDEX, HDMIRX_P_AUD_BOUND_P_L_PCB1_START },
	{ HDMIRX_P_AUD_FINE_G1_H_INDEX, HDMIRX_P_AUD_FINE_G1_H_D_CODE_PRESET_GROUP1_PLAY },
	{ HDMIRX_P_AUD_FINE_G1_L_INDEX, HDMIRX_P_AUD_FINE_G1_L_D_CODE_PRESET_GROUP1_PLAY },
	{ HDMIRX_P_AUD_FINE_G2_H_INDEX, HDMIRX_P_AUD_FINE_G2_H_D_CODE_PRESET_GROUP2_PLAY },
	{ HDMIRX_P_AUD_FINE_G2_L_INDEX, HDMIRX_P_AUD_FINE_G2_L_D_CODE_PRESET_GROUP2_PLAY },
	{ HDMIRX_P_AUD_FINE_G3_H_INDEX, HDMIRX_P_AUD_FINE_G3_H_D_CODE_PRESET_GROUP3_PLAY },
	{ HDMIRX_P_AUD_FINE_G3_L_INDEX, HDMIRX_P_AUD_FINE_G3_L_D_CODE_PRESET_GROUP3_PLAY },
};

/* the buffered audio clock registers take effect */
static void audio_clk_take(void)
{
	PORT_UPD(HDMIRX_P_AUD_CLK_CTRL, HDMIRX_P_AUD_CLK_CTRL_DBDCB_MASK,
		 HDMIRX_P_AUD_CLK_CTRL_DBDCB_MASK);
}

/* output enable of the samples, with the gate bit @gate (HDMIRX_P_AVMUTE_CTRL_AOMC_MASK = open) */
static void audio_gate(uint8_t gate)
{
	rxaud_port_upd(HDMIRX_P_AVMUTE_CTRL_INDEX,
		       (uint8_t)(U8_MAX ^ (HDMIRX_P_AVMUTE_CTRL_AUIDO_OUTPUT_EN_MASK |
					   HDMIRX_P_AVMUTE_CTRL_AOMC_MASK)),
		       (uint8_t)(HDMIRX_P_AVMUTE_CTRL_AUIDO_OUTPUT_EN_MASK | gate));
}

/* tracking off, then the nominal clock code of the rate is loaded again */
static void audio_track_off(void)
{
	PORT_WR(HDMIRX_P_AUD_BOUND_I_L, HDMIRX_P_AUD_BOUND_I_L_ICB1_START);
	PORT_UPD(HDMIRX_P_AUD_TRACK, TRACK_ON, REG_FIELDS_OFF);
	audio_clk_take();
	PORT_UPD(HDMIRX_P_WDG0, HDMIRX_P_WDG0_LOAD_D_CODE_MASK, HDMIRX_P_WDG0_LOAD_D_CODE_MASK);
	PORT_UPD(HDMIRX_P_WDG0, HDMIRX_P_WDG0_LOAD_D_CODE_MASK, REG_FIELDS_OFF);
}

/* audio PLL off, its calibration steps back at the start */
static void audio_pll_off(void)
{
	PORT_UPD(HDMIRX_P_AUD_PLL_PWR,
		 HDMIRX_P_AUD_PLL_PWR_REG_DPLL_PWDN_MASK |
			 HDMIRX_P_AUD_PLL_PWR_REG_DPLL_CALSW_MASK |
			 HDMIRX_P_AUD_PLL_PWR_REG_DPLL_CALLCH_MASK |
			 HDMIRX_P_AUD_PLL_PWR_REG_DPLL_CMPEN_MASK,
		 HDMIRX_P_AUD_PLL_PWR_REG_DPLL_PWDN_MASK);
}

/**
 * hdmirx_audio_clk_src() - the receiver whose samples steer the audio PLL (A2)
 * @dp: 0 = the HDMI receiver, else the DP receiver
 *
 * Before the first call of hdmirx_audio_pll().
 */
void hdmirx_audio_clk_src(uint8_t dp)
{
	uint8_t v = REG_FIELDS_ON;

	if (dp != 0u)
		v = REG_FIELDS_OFF;
	reg_upd(HDMIRX_AUDIO_SYNC_SEL_REG, HDMIRX_AUDIO_SYNC_SEL_AUD_HD_DP_SEL_MASK, v);
}

/**
 * hdmirx_audio_pll() - one step of the audio PLL start (A11)
 * @step: 0 = dividers, VCO range, power on; 1 to 3 = calibration steps, after the last one the
 *        output lines to the volume block; at least 2 ms between two
 *
 * See spec/seq/rx_audio_play.tsv.
 */
void hdmirx_audio_pll(uint8_t step)
{
	if (step == 0u) {
		audio_pll_off();
		PORT_WR(HDMIRX_P_AUD_PLL_M, HDMIRX_P_AUD_PLL_M_REG_DPLL_M_VCO_378M);
		PORT_UPD(HDMIRX_P_AUD_PLL_PWR, HDMIRX_P_AUD_PLL_PWR_REG_DPLL_O_MASK,
			 REG_FIELDS_OFF);
		PORT_UPD(HDMIRX_P_AUD_CLK_CTRL,
			 HDMIRX_P_AUD_CLK_CTRL_DBDCB_MASK | HDMIRX_P_AUD_CLK_CTRL_REG_DPLL_N_MASK,
			 HDMIRX_P_AUD_CLK_CTRL_DBDCB_MASK);
		PORT_UPD(HDMIRX_P_AUD_PLL_VCO,
			 HDMIRX_P_AUD_PLL_VCO_REG_DPLL_VCOMD_MASK |
				 HDMIRX_P_AUD_PLL_VCO_REG_DPLL_RESERVE_MASK |
				 HDMIRX_P_AUD_PLL_VCO_REG_DPLL_STOP_MASK,
			 HDMIRX_P_AUD_PLL_VCO_REG_DPLL_VCOMD_VCO_378M |
				 HDMIRX_P_AUD_PLL_VCO_REG_DPLL_RESERVE_MASK |
				 HDMIRX_P_AUD_PLL_VCO_REG_DPLL_STOP_MASK);
		PORT_UPD(HDMIRX_P_AUD_PLL_PWR, HDMIRX_P_AUD_PLL_PWR_REG_DPLL_PWDN_MASK,
			 REG_FIELDS_OFF);
	} else if (step == 1u) {
		PORT_UPD(HDMIRX_P_AUD_PLL_PWR, HDMIRX_P_AUD_PLL_PWR_REG_DPLL_CMPEN_MASK,
			 HDMIRX_P_AUD_PLL_PWR_REG_DPLL_CMPEN_MASK);
	} else if (step == PLL_CAL_2) {
		PORT_UPD(HDMIRX_P_AUD_PLL_PWR, HDMIRX_P_AUD_PLL_PWR_REG_DPLL_CALLCH_MASK,
			 HDMIRX_P_AUD_PLL_PWR_REG_DPLL_CALLCH_MASK);
	} else {
		PORT_UPD(HDMIRX_P_AUD_PLL_PWR, HDMIRX_P_AUD_PLL_PWR_REG_DPLL_CALSW_MASK,
			 HDMIRX_P_AUD_PLL_PWR_REG_DPLL_CALSW_MASK);
		PORT_WR(HDMIRX_P_AUDIO_OUT, OUT_ALL);
	}
}

/**
 * hdmirx_audio_play_init() - set-up of the receiver's audio path, then the rate detector
 *
 * See spec/seq/rx_audio_play.tsv. Afterwards the detector loads the clock codes of a rate by
 * itself; the tracking stays off until the service has judged the rate, the output gate closed
 * until hdmirx_audio_gate() opens it.
 */
void hdmirx_audio_play_init(void)
{
	uint8_t i;

	PORT_UPD(HDMIRX_P_AUDIO_DET, DET_PLAY, REG_FIELDS_OFF);
	PORT_UPD(HDMIRX_P_AUD_FIFO_CTRL, FIFO_CTRL_ALL, FIFO_CTRL_PLAY); /* generator off */
	PORT_UPD(HDMIRX_P_WDG0, HDMIRX_P_WDG0_AUDIO_WD_BY_VIC_MASK | FIFO_WATCHES,
		 HDMIRX_P_WDG0_AUDIO_WD_BY_VIC_MASK);
	PORT_UPD(HDMIRX_P_AUD_TRACK, HDMIRX_P_AUD_TRACK_FDINT_MASK | TRACK_ON,
		 HDMIRX_P_AUD_TRACK_FDINT_MASK);
	PORT_UPD(HDMIRX_P_AUD_SDM, HDMIRX_P_AUD_SDM_ESDM_MASK, HDMIRX_P_AUD_SDM_ESDM_MASK);
	PORT_UPD(HDMIRX_P_AUD_GAIN, HDMIRX_P_AUD_GAIN_AUTO_DLY_MOD_MASK, REG_FIELDS_OFF);
	PORT_UPD(HDMIRX_P_AUD_LOAD_TIME_H, HDMIRX_P_AUD_LOAD_TIME_H_LDP_TIME_MASK, REG_FIELDS_OFF);
	PORT_UPD(HDMIRX_P_AUD_ZC_TIMEOUT, HDMIRX_P_AUD_ZC_TIMEOUT_ZCD_TIMEOUT_MASK,
		 HDMIRX_P_AUD_ZC_TIMEOUT_ZCD_TIMEOUT_PLAY);
	PORT_UPD(HDMIRX_P_AUD_TRACK_DIST, HDMIRX_P_AUD_TRACK_DIST_BAD_MASK,
		 HDMIRX_P_AUD_TRACK_DIST_BAD_PLAY);
	PORT_UPD(HDMIRX_P_AUD_TRACK_DIST_H, HDMIRX_P_AUD_TRACK_DIST_H_BAD_MSB_MASK, REG_FIELDS_OFF);
	PORT_UPD(HDMIRX_P_WDG1, HDMIRX_P_WDG1_XV_MASK, HDMIRX_P_WDG1_XV_PLAY);
	PORT_UPD(HDMIRX_P_WDG2, HDMIRX_P_WDG2_YV_MASK, HDMIRX_P_WDG2_YV_PLAY);
	PORT_UPD(HDMIRX_P_AUD_FSM, HDMIRX_P_AUD_FSM_DBUF_FREQ_CHANGE_SEL_MASK,
		 HDMIRX_P_AUD_FSM_DBUF_FREQ_CHANGE_SEL_MASK);
	PORT_UPD(HDMIRX_P_AUD_DIV_G1, HDMIRX_P_AUD_DIV_G1_PRESET_S_GROUP1_MASK,
		 HDMIRX_P_AUD_DIV_G1_PRESET_S_GROUP1_PLAY);
	PORT_UPD(HDMIRX_P_AUD_DIV_G2, HDMIRX_P_AUD_DIV_G2_PRESET_S_GROUP2_MASK,
		 HDMIRX_P_AUD_DIV_G2_PRESET_S_GROUP2_PLAY);
	PORT_UPD(HDMIRX_P_AUD_DIV_G3, HDMIRX_P_AUD_DIV_G3_PRESET_S_GROUP3_MASK,
		 HDMIRX_P_AUD_DIV_G3_PRESET_S_GROUP3_PLAY);
	for (i = 0u; i < ARRAY_LEN(play_set); i++)
		rxaud_port_wr(play_set[i].index, play_set[i].v);
	audio_gate(REG_FIELDS_OFF);
	PORT_UPD(HDMIRX_P_AUDIO_DET, HDMIRX_P_AUDIO_DET_AUTO_LOAD_SCODE_MASK,
		 HDMIRX_P_AUDIO_DET_AUTO_LOAD_SCODE_MASK);
	audio_clk_take();
	hdmirx_audio_det_set(1u);
}

/**
 * hdmirx_audio_poll() - what the stream says now, into rxaud
 *
 * The caller knows that the receiver has power.
 *
 * Return: 0 = the set-up is gone (a power cycle of the receiver resets it): start again; 1 = rxaud
 * is valid
 */
uint8_t hdmirx_audio_poll(void)
{
	uint8_t st;
	uint8_t v = 0u;

	if ((PORT_RD(HDMIRX_P_AUDIO_DET) & DET_PLAY) != DET_PLAY)
		return 0u;
	PORT_UPD(HDMIRX_P_AUD_COUNT_H, HDMIRX_P_AUD_COUNT_H_POP_AFREQ_MEAS_RESULT_MASK,
		 HDMIRX_P_AUD_COUNT_H_POP_AFREQ_MEAS_RESULT_MASK);
	st = reg_rd(HDMIRX_STATUS_REG);
	if ((st & HDMIRX_STATUS_AVMUTE_MASK) != 0u)
		v |= RXAUD_AVMUTE;
	if ((st & HDMIRX_STATUS_SPDIFTYPE_MASK) != 0u)
		v |= RXAUD_RAW;
	if ((st & FIFO_FLAGS) != 0u)
		v |= RXAUD_FIFO;
	rxaud.status = v;
	rxaud.code = PORT_RD(HDMIRX_P_AUD_RATE) & HDMIRX_P_AUD_RATE_AFREQ_MEAS_RANGE_MASK;
	rxaud.count_h = PORT_RD(HDMIRX_P_AUD_COUNT_H) & HDMIRX_P_AUD_COUNT_H_AFREQ_MEAS_RESULT_MASK;
	rxaud.count_l = PORT_RD(HDMIRX_P_AUD_COUNT_L);
	return 1u;
}

/**
 * hdmirx_audio_track() - clock tracking of the audio FIFO on or off (A12)
 * @on: 0 = off, and the nominal clock code of the rate is loaded again; else on
 */
void hdmirx_audio_track(uint8_t on)
{
	if (on == 0u) {
		audio_track_off();
		return;
	}
	PORT_WR(HDMIRX_P_AUD_BOUND_I_L, HDMIRX_P_AUD_BOUND_I_L_ICB1_START);
	PORT_UPD(HDMIRX_P_AUD_TRACK, TRACK_ON, TRACK_ON);
	audio_clk_take();
}

/**
 * hdmirx_audio_steady() - the slower tracking of a stream that has settled (A12)
 */
void hdmirx_audio_steady(void)
{
	PORT_WR(HDMIRX_P_AUD_BOUND_I_L, HDMIRX_P_AUD_BOUND_I_L_ICB1_STEADY);
}

/**
 * hdmirx_audio_gate() - output gate of the receiver's samples (A10)
 * @open: 0 = closed, else open
 *
 * Called in every step while the path runs: the hardware may close the gate by itself when the
 * audio PLL loses its lock (A10).
 */
void hdmirx_audio_gate(uint8_t open)
{
	uint8_t now = PORT_RD(HDMIRX_P_AVMUTE_CTRL);

	/* written on a change only: the video watchdog owns a bit of the same register */
	if (open == 0u && (now & HDMIRX_P_AVMUTE_CTRL_AOMC_MASK) != 0u)
		audio_gate(REG_FIELDS_OFF);
	else if (open != 0u && (now & GATE_OPEN) != GATE_OPEN)
		audio_gate(HDMIRX_P_AVMUTE_CTRL_AOMC_MASK);
}

/**
 * hdmirx_audio_fifo_clear() - clear the FIFO overflow and underflow flags (A8)
 */
void hdmirx_audio_fifo_clear(void)
{
	reg_wr_byte(HDMIRX_STATUS, HDMIRX_STATUS_AFIFOOF_CLEAR | HDMIRX_STATUS_AFIFOUF_CLEAR);
}

/**
 * hdmirx_audio_watch() - arm or disarm the hardware mute on a FIFO fault (A9)
 * @on: 0 = disarm; else clear the FIFO flags and arm
 */
void hdmirx_audio_watch(uint8_t on)
{
	if (on == 0u) {
		PORT_UPD(HDMIRX_P_WDG0, FIFO_WATCHES, REG_FIELDS_OFF);
		return;
	}
	hdmirx_audio_fifo_clear();
	PORT_UPD(HDMIRX_P_WDG0, FIFO_WATCHES, FIFO_WATCHES);
}

/**
 * hdmirx_audio_stop() - tracking, detector, generator, output lines and audio PLL off
 */
void hdmirx_audio_stop(void)
{
	audio_track_off();
	PORT_UPD(HDMIRX_P_AUDIO_DET, DET_PLAY, REG_FIELDS_OFF);
	PORT_UPD(HDMIRX_P_AUD_FIFO_CTRL, FIFO_CTRL_ALL, FIFO_CTRL_PLAY);
	PORT_WR(HDMIRX_P_AUDIO_OUT, REG_FIELDS_OFF);
	audio_pll_off();
}

/**
 * hdmirx_audio_gen() - internal sine generator instead of the FIFO, at the 48 kHz clock (A13)
 *
 * The way back is hdmirx_audio_play_init() with hdmirx_audio_pll() before it.
 */
void hdmirx_audio_gen(void)
{
	PORT_UPD(HDMIRX_P_AUD_FIFO_CTRL, FIFO_CTRL_ALL,
		 HDMIRX_P_AUD_FIFO_CTRL_AUDIO_TEST_ENABLE_MASK);
	PORT_UPD(HDMIRX_P_AUD_PLL_VCO, HDMIRX_P_AUD_PLL_VCO_REG_DPLL_STOP_MASK, REG_FIELDS_OFF);
	PORT_WR(HDMIRX_P_AUD_S_CODE, HDMIRX_P_AUD_S_CODE_SLC_MASK | HDMIRX_P_AUD_S_CODE_SC_GEN_48K);
	PORT_WR(HDMIRX_P_AUD_D_CODE_H, HDMIRX_P_AUD_D_CODE_H_DCAPR0_GEN_48K);
	PORT_WR(HDMIRX_P_AUD_D_CODE_L, HDMIRX_P_AUD_D_CODE_L_DCAPR1_GEN_48K);
	PORT_UPD(HDMIRX_P_AUDIO_DET, DET_PLAY, REG_FIELDS_OFF);
	audio_clk_take();
	audio_gate(REG_FIELDS_OFF);
}

#if BOARD_AUDIO_LINE_IN
/**
 * hdmirx_audio_linein() - the 48 kHz clock of the generator without its samples (S13)
 *
 * The line-in converter runs on it. The way back is that of hdmirx_audio_gen().
 */
void hdmirx_audio_linein(void)
{
	hdmirx_audio_gen();
	PORT_UPD(HDMIRX_P_AUD_FIFO_CTRL, FIFO_CTRL_ALL, REG_FIELDS_OFF);
}
#endif
