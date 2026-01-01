// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Audio side of the receiver MAC (spec/seq/rx_audio.tsv): sample rate detector, N / CTS, channel
 * status and the packet store. The registers sit behind the MAC port, whose index this block owns
 * (ip/hdmi_rx/mac_audio_port.h, spec/audio/README.md S5). Code bank 7.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/mac_audio.h"
#include "ip/hdmi_rx/mac_audio_port.h"

/* the port registers of one look, after P02.CB (spec/audio/README.md "Debug window") */
static const uint8_t CODE audio_look[RXAUD_LOOK_LEN - 1u] = {
	HDMIRX_P_AUDIO_DET_INDEX,   HDMIRX_P_AUD_RATE_INDEX,    HDMIRX_P_AUD_COUNT_H_INDEX,
	HDMIRX_P_AUD_COUNT_L_INDEX, HDMIRX_P_ACR_CTS_H_INDEX,   HDMIRX_P_ACR_CTS_M_INDEX,
	HDMIRX_P_ACR_CTS_N_INDEX,   HDMIRX_P_ACR_N_M_INDEX,     HDMIRX_P_ACR_N_L_INDEX,
	HDMIRX_P_AUD_CS0_INDEX,     HDMIRX_P_AUD_CS1_INDEX,     HDMIRX_P_AUD_CS2_INDEX,
	HDMIRX_P_AUD_CS3_INDEX,     HDMIRX_P_AUD_CS4_INDEX,     HDMIRX_P_AUD_FIFO_CTRL_INDEX,
	HDMIRX_P_AUD_TRACK_INDEX,   HDMIRX_P_AVMUTE_CTRL_INDEX, HDMIRX_P_WDG0_INDEX,
};

uint8_t rxaud_port_rd(uint8_t index)
{
	reg_wr(HDMIRX_PORT_ADDR_REG, index);
	return reg_rd(HDMIRX_PORT_DATA_REG);
}

void rxaud_port_wr(uint8_t index, uint8_t v)
{
	reg_wr(HDMIRX_PORT_ADDR_REG, index);
	reg_wr(HDMIRX_PORT_DATA_REG, v);
}

void rxaud_port_upd(uint8_t index, uint8_t keep, uint8_t v)
{
	rxaud_port_wr(index, (uint8_t)(rxaud_port_rd(index) & keep) | v);
}

/**
 * hdmirx_audio_det_set() - switch the sample rate detector on or off
 * @on: 0 = off, else on
 *
 * See spec/seq/rx_audio.tsv. On: the internal sine generator (on after reset) off, one code for
 * each rate, a 2 ms counting window with its limits, then the detector. The clock codes are not
 * loaded by the detector: the audio PLL does not run here.
 *
 * Context: main, after hdmirx_mac_init().
 */
void hdmirx_audio_det_set(uint8_t on)
{
	if (on == 0u) {
		PORT_UPD(HDMIRX_P_AUDIO_DET, HDMIRX_P_AUDIO_DET_AUDIO_FREQ_DETECT_MASK,
			 REG_FIELDS_OFF);
		return;
	}
	PORT_UPD(HDMIRX_P_AUD_FIFO_CTRL, HDMIRX_P_AUD_FIFO_CTRL_AUDIO_TEST_ENABLE_MASK,
		 REG_FIELDS_OFF);
	PORT_WR(HDMIRX_P_AUD_RATE, REG_FIELDS_OFF);
	PORT_UPD(HDMIRX_P_AUD_COUNT_H, HDMIRX_P_AUD_COUNT_H_AUD_FREQ_TIME_MASK,
		 HDMIRX_P_AUD_COUNT_H_AUD_FREQ_TIME_MS_2);
	PORT_WR(HDMIRX_P_AUD_XTAL_DIV, HDMIRX_P_AUD_XTAL_DIV_XTAL_DIV_XTAL_27M);
	PORT_WR(HDMIRX_P_AUD_TH_NONE, HDMIRX_P_AUD_TH_NONE_AUD_TH_NOAUDIO_WINDOW_2MS);
	PORT_WR(HDMIRX_P_AUD_TH_G1, HDMIRX_P_AUD_TH_G1_AUD_TH_GROUP1_WINDOW_2MS);
	PORT_WR(HDMIRX_P_AUD_TH_G2, HDMIRX_P_AUD_TH_G2_AUD_TH_GROUP2_WINDOW_2MS);
	PORT_WR(HDMIRX_P_AUD_TH_G3, HDMIRX_P_AUD_TH_G3_AUD_TH_GROUP3_WINDOW_2MS);
	PORT_UPD(HDMIRX_P_AUDIO_DET, HDMIRX_P_AUDIO_DET_AUDIO_FREQ_DETECT_MASK,
		 HDMIRX_P_AUDIO_DET_AUDIO_FREQ_DETECT_MASK);
}

/**
 * hdmirx_audio_detect() - hdmirx_audio_det_set() for the debug command in HICODE
 * @on: 0 = off, else on
 *
 * Context: main; BANKED: code bank 7.
 */
void hdmirx_audio_detect(uint8_t on) BANKED
{
	hdmirx_audio_det_set(on);
}

/**
 * hdmirx_audio_read() - one look at the audio stream
 * @out: RXAUD_LOOK_LEN bytes out
 *
 * See spec/seq/rx_audio.tsv. Takes the detector's last count, the last complete N / CTS pair and
 * the last complete channel status into the port registers (they read 0 without it), then reads
 * them; no flag is cleared.
 *
 * Context: main.
 */
void hdmirx_audio_read(uint8_t XDATA *out) BANKED
{
	uint8_t i;

	PORT_UPD(HDMIRX_P_AUD_COUNT_H, HDMIRX_P_AUD_COUNT_H_POP_AFREQ_MEAS_RESULT_MASK,
		 HDMIRX_P_AUD_COUNT_H_POP_AFREQ_MEAS_RESULT_MASK);
	PORT_UPD(HDMIRX_P_CSC_AUTO, HDMIRX_P_CSC_AUTO_PUCNR_MASK | HDMIRX_P_CSC_AUTO_PUCSR_MASK,
		 HDMIRX_P_CSC_AUTO_PUCNR_MASK | HDMIRX_P_CSC_AUTO_PUCSR_MASK);
	*out++ = reg_rd(HDMIRX_STATUS_REG);
	for (i = 0u; i < sizeof(audio_look); i++)
		*out++ = rxaud_port_rd(audio_look[i]);
	PORT_UPD(HDMIRX_P_CSC_AUTO, HDMIRX_P_CSC_AUTO_PUCNR_MASK | HDMIRX_P_CSC_AUTO_PUCSR_MASK,
		 REG_FIELDS_OFF);
}

/**
 * hdmirx_audio_store() - read bytes of the packet store
 * @out: RXAUD_STORE_LEN bytes out
 * @at: first store address
 *
 * See spec/seq/rx_audio.tsv. The store holds the last packets as received (OF-AUD-STORE).
 *
 * Context: main.
 */
void hdmirx_audio_store(uint8_t XDATA *out, uint8_t at) BANKED
{
	uint8_t i;

	for (i = 0u; i < RXAUD_STORE_LEN; i++) {
		reg_wr(HDMIRX_PKT_ADDR_REG, at + i);
		*out++ = reg_rd(HDMIRX_PKT_DATA_REG);
	}
}
