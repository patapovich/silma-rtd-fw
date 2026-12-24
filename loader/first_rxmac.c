// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The MAC and the measure of the input look (spec/first.md "The MAC and the measure"): the decoder
 * of receiver page 71 set up as spec/seq/rx_mac_init.tsv has it, its outputs opened as in
 * spec/seq/rx_mac_verify.tsv, and the off-line measure of spec/seq/rx_measure.tsv left running on
 * them. It gives the size of the picture; no interrupt, no key register, nothing captured.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "loader/first_core.h"
#include "loader/first_input.h"

/* record numbers after those of loader/first_input.c */
#define RM_T_SIZE 0x49u /* the size of the picture: goes on changing in the log */
#define RM_T_SYNC 0x4Au /* syncs, packets, starts: goes on changing too */

/* bytes of the record 49, high byte first; counters of one byte stop at 255 */
#define SZ_STATE    0u  /* RM_* bits */
#define SZ_ERRORS   1u  /* MEAS_OFFLINE_ERRORS at this look */
#define SZ_POLARITY 2u  /* MEAS_OFFLINE_POLARITY of the last result */
#define SZ_MOVED    3u  /* results with another size than the one before */
#define SZ_SIZE     4u  /* 8: H total, V total, H active, V active */
#define SZ_H_CLOCKS 12u /* 2: measure clocks of a line */
#define SZ_RESULTS  14u /* 2: results read, wraps */
#define SZ_N        16u
#define SZ_SIZE_N   8u

#define RM_NOW     0x01u /* the last result is of this look or the one before */
#define RM_EVER    0x02u
#define RM_RUNNING 0x04u /* the measure runs */

/* bytes of the record 4A */
#define SY_H_WIDTH 0u /* 2: H sync, one phase, in measure clocks */
#define SY_V_WIDTH 2u /* 2: V sync, one phase, in lines */
#define SY_DEPTH   4u /* HDMIRX_GCP_DEPTH */
#define SY_PACKETS 5u /* HDMIRX_PKT_SEEN, since the look before */
#define SY_ERRORS  6u /* looks with an error flag of the measure */
#define SY_STARTS  7u /* times the MAC and the measure were set up */
#define SY_N       8u

/* phases, one look each */
#define RM_PH_IDLE 0u
#define RM_PH_STOP 1u /* the measure is set up and stopped, long enough at the next look */
#define RM_PH_RUN  2u

/* looks without a result until the last one counts as old; a frame of 20 Hz takes one */
#define RM_OLD_LOOKS 4u

/* packet types of the two slots, AVI InfoFrame and General Control */
#define RM_SLOT_AVI 0x82u
#define RM_SLOT_GCP 0x03u

/* spec/seq/rx_measure.tsv step 23: the half timeout flag is no error */
#define RM_ERRORS                                                                        \
	(MEAS_OFFLINE_ERRORS_VS_TIME_OUT_MASK | MEAS_OFFLINE_ERRORS_V_OVER_FLOW_A_MASK | \
	 MEAS_OFFLINE_ERRORS_H_OVER_FLOW_A_MASK)

#define RM_OUT_ALL                                                                        \
	(HDMIRX_OUT_EN_R_OUT_MASK | HDMIRX_OUT_EN_G_OUT_MASK | HDMIRX_OUT_EN_B_OUT_MASK | \
	 HDMIRX_OUT_EN_CLK_OUT_MASK)

/* the bits @m of a register behind the port become @v; the index stays on it */
#define RM_PORT(R, m, v)                                 \
	do {                                             \
		reg_wr(HDMIRX_PORT_ADDR_REG, R##_INDEX); \
		reg_upd(R##_PORT_ADDR, m, v);            \
	} while (0)
/* the whole register */
#define RM_PORT_WR(R, v)                                 \
	do {                                             \
		reg_wr(HDMIRX_PORT_ADDR_REG, R##_INDEX); \
		reg_wr(R##_PORT_ADDR, v);                \
	} while (0)

static uint8_t XDATA rm_size[SZ_N];
static uint8_t XDATA rm_sync[SY_N];
static uint8_t XDATA rm_phase;
static uint8_t XDATA rm_old;    /* looks since the last result */
static uint16_t XDATA rm_at;    /* place of the record 49's bytes in the log */
static uint16_t XDATA rm_sy_at; /* the same of the record 4A */

/* the decoder: error handling, packet slots, HDMI or DVI by what comes, no watchdog on video */
static void rm_mac_init(void)
{
	reg_upd(HDMIRX_OUT_EN_REG, HDMIRX_OUT_EN_AOE_MASK | RM_OUT_ALL, 0u);
	reg_upd(HDMIRX_AUDIO_SYNC_SEL_REG,
		HDMIRX_AUDIO_SYNC_SEL_HS_WIDTH_SEL_MASK | HDMIRX_AUDIO_SYNC_SEL_HDCP_VS_SEL_MASK,
		0u);
	RM_PORT(HDMIRX_P_PKT_WDG, HDMIRX_P_PKT_WDG_VWDPVSB_MASK, 0u);
	RM_PORT(HDMIRX_P_WDG0, HDMIRX_P_WDG0_ASMFE_MASK, 0u);
	reg_upd(HDMIRX_DEEP_PHASE_REG,
		HDMIRX_DEEP_PHASE_DPC_CLK_SOURCE_MASK | HDMIRX_DEEP_PHASE_DPC_AUTO_MASK,
		HDMIRX_DEEP_PHASE_DPC_AUTO_MASK);
	RM_PORT(HDMIRX_P_BCH,
		HDMIRX_P_BCH_BCH_FLAG_CLR_DVI_MASK | HDMIRX_P_BCH_BCHE_MASK |
			HDMIRX_P_BCH_BCHES_MASK | HDMIRX_P_BCH_BCHES2_MASK,
		HDMIRX_P_BCH_BCH_FLAG_CLR_DVI_MASK | HDMIRX_P_BCH_BCHE_MASK |
			HDMIRX_P_BCH_BCHES_MASK | HDMIRX_P_BCH_BCHES2_MASK);
	RM_PORT(HDMIRX_P_WDG1, HDMIRX_P_WDG1_VWDMOD_MASK, HDMIRX_P_WDG1_VWDMOD_MASK);
	RM_PORT_WR(HDMIRX_P_SLOT0_TYPE, RM_SLOT_AVI);
	RM_PORT_WR(HDMIRX_P_SLOT1_TYPE, RM_SLOT_GCP);
	RM_PORT_WR(HDMIRX_P_PKT_VAR0, 0u);
	RM_PORT_WR(HDMIRX_P_PKT_VAR1, 0u);
	RM_PORT(HDMIRX_P_PKT_VAR2,
		HDMIRX_P_PKT_VAR2_PVSEF22_MASK | HDMIRX_P_PKT_VAR2_PVSEF21_MASK |
			HDMIRX_P_PKT_VAR2_PVSEF20_MASK | HDMIRX_P_PKT_VAR2_PVSEF19_MASK,
		0u);
	/* nothing of HDMI 2.0: the band ends far below 340 MHz */
	reg_upd(HDMIRX_SCRAMBLE_DET_REG,
		HDMIRX_SCRAMBLE_DET_HDMI_FMT_RST_MASK | HDMIRX_SCRAMBLE_DET_SCRAM_AUTODET_EN_MASK |
			HDMIRX_SCRAMBLE_DET_SCRAM_DET_IE_MASK,
		0u);
	reg_wr(HDMIRX_H20_CTRL_REG, 0u);
	reg_fwr(HDMIRX_DDC_FILTER_DDCDBNC, 1u);
	reg_fwr(HDMIRX_DDC_FILTER_DBNC_LEVEL, 1u);
	reg_fwr(HDMIRX_CLKMEAS_CTRL_AUTO_MODE, 1u);
	reg_fwr_name(HDMIRX_ERR_CORR_NL, HDMIRX_ERR_CORR_NL_DEBOUNCE_SYNC_MASK);
	/* the flags of its bits 7:6 are cleared by a 1: written 0 */
	RM_PORT(HDMIRX_P_DETECT,
		HDMIRX_P_DETECT_PIS2_MASK | HDMIRX_P_DETECT_PIS3_MASK |
			HDMIRX_P_DETECT_DVI_ACLK_MODE_MASK | HDMIRX_P_DETECT_PACKET_IGNORE_MASK |
			HDMIRX_P_DETECT_MODE_MASK | HDMIRX_P_DETECT_CABS_MASK,
		HDMIRX_P_DETECT_DVI_ACLK_MODE_MASK | HDMIRX_P_DETECT_CABS_MASK);
}

/* data, syncs and clock out of the decoder (spec/seq/rx_mac_verify.tsv, verb video out) */
static void rm_out_on(void)
{
	reg_wr(HDMIRX_PORCH_CTRL_REG, 0u);
	reg_fwr(HDMIRX_DEEP_CTRL_DPC_BYPASS_DIS, 0u);
	RM_PORT(HDMIRX_P_AVMUTE_CTRL, HDMIRX_P_AVMUTE_CTRL_VE_MASK, HDMIRX_P_AVMUTE_CTRL_VE_MASK);
	RM_PORT(HDMIRX_P_DEEP_SET0, HDMIRX_P_DEEP_SET0_DPC_EN_MASK, HDMIRX_P_DEEP_SET0_DPC_EN_MASK);
	reg_upd(HDMIRX_OUT_EN_REG, RM_OUT_ALL, RM_OUT_ALL);
}

/*
 * the measure on the receiver of this connector, stopped. Its time base stays the crystal, which
 * is what CLK_MEAS_DIV comes up with
 */
static void rm_measure_set(void)
{
	reg_fwr(MEAS_OFFLINE_SOURCE_CLK_PATH_DIV2, 0u);
	reg_fwr_name(MEAS_OFFLINE_SOURCE_SOURCE, MEAS_OFFLINE_SOURCE_SOURCE_HDMI_D2);
	reg_upd(MEAS_OFFLINE_CTRL0_REG,
		MEAS_OFFLINE_CTRL0_TIME_CLK_SEL_MASK | MEAS_OFFLINE_CTRL0_MEAS_HS_DEN_SWAP_MASK |
			MEAS_OFFLINE_CTRL0_VSMS_INV_MASK | MEAS_OFFLINE_CTRL0_POWER_MASK,
		MEAS_OFFLINE_CTRL0_TIME_CLK_SEL_MASK);
	reg_upd(MEAS_OFFLINE_CTRL1_REG,
		MEAS_OFFLINE_CTRL1_CONTINUOUS_MASK | MEAS_OFFLINE_CTRL1_START_MASK, 0u);
}

static void rm_put(uint8_t XDATA *to, uint8_t hi, uint8_t lo)
{
	uint16_t v = U16(hi, lo) + 1u; /* every count is one less than it says */

	to[0] = HI8(v);
	to[1] = LO8(v);
}

/* a result is there: into the read registers and the records */
static void rm_read(void)
{
	uint8_t old[SZ_SIZE_N];
	uint8_t i;

	for (i = 0u; i < SZ_SIZE_N; i++)
		old[i] = rm_size[SZ_SIZE + i];
	reg_fwr(MEAS_OFFLINE_CTRL1_POP, 1u);
	rm_size[SZ_POLARITY] = reg_rd(MEAS_OFFLINE_POLARITY_REG);
	rm_put(&rm_size[SZ_SIZE], reg_frd(MEAS_OFFLINE_HTOTAL_D_M_HS_PERIOD_D),
	       reg_rd(MEAS_OFFLINE_HTOTAL_D_L_REG));
	rm_put(&rm_size[SZ_SIZE + 2u], reg_frd(MEAS_OFFLINE_VPERIOD_M_VS_PERIOD_A),
	       reg_rd(MEAS_OFFLINE_VPERIOD_L_REG));
	rm_put(&rm_size[SZ_SIZE + 4u], reg_frd(MEAS_OFFLINE_HACTIVE_D_M_HS_PULSE_D),
	       reg_rd(MEAS_OFFLINE_HACTIVE_D_L_REG));
	rm_put(&rm_size[SZ_SIZE + 6u], reg_frd(MEAS_OFFLINE_VACTIVE_D_M_VS_PERIOD_D),
	       reg_rd(MEAS_OFFLINE_VACTIVE_D_L_REG));
	rm_put(&rm_size[SZ_H_CLOCKS], reg_frd(MEAS_OFFLINE_HPERIOD_M_HS_PERIOD_A),
	       reg_rd(MEAS_OFFLINE_HPERIOD_L_REG));
	rm_put(&rm_sync[SY_H_WIDTH], reg_frd(MEAS_OFFLINE_HSWIDTH_M_HS_PULSE_A),
	       reg_rd(MEAS_OFFLINE_HSWIDTH_L_REG));
	rm_put(&rm_sync[SY_V_WIDTH], reg_frd(MEAS_OFFLINE_VSWIDTH_M_VS_PULSE_A),
	       reg_rd(MEAS_OFFLINE_VSWIDTH_L_REG));
	if ((rm_size[SZ_STATE] & RM_EVER) != 0u) {
		for (i = 0u; i < SZ_SIZE_N && old[i] == rm_size[SZ_SIZE + i]; i++)
			;
		if (i != SZ_SIZE_N && rm_size[SZ_MOVED] != U8_MAX)
			rm_size[SZ_MOVED]++;
	}
	rm_size[SZ_STATE] |= RM_NOW | RM_EVER;
	if (++rm_size[SZ_RESULTS + 1u] == 0u)
		rm_size[SZ_RESULTS]++;
	rm_old = 0u;
}

/* one look at the running measure */
static void rm_look(void)
{
	rm_size[SZ_ERRORS] = reg_rd(MEAS_OFFLINE_ERRORS_REG);
	if (rm_old != RM_OLD_LOOKS)
		rm_old++;
	if ((rm_size[SZ_ERRORS] & RM_ERRORS) != 0u) {
		if (rm_sync[SY_ERRORS] != U8_MAX)
			rm_sync[SY_ERRORS]++;
		/* belief: it may stand still after an error, so from the start again */
		rm_size[SZ_STATE] &= RM_EVER | RM_NOW;
		rm_measure_set();
		rm_phase = RM_PH_STOP;
	} else if (reg_frd(MEAS_OFFLINE_CTRL1_DONE) == 0u) { /* 0: a result is ready */
		rm_read();
	}
	if (rm_old == RM_OLD_LOOKS)
		rm_size[SZ_STATE] &= RM_EVER | RM_RUNNING;
	rm_sync[SY_DEPTH] = reg_rd(HDMIRX_GCP_DEPTH_REG);
	rm_sync[SY_PACKETS] = reg_rd(HDMIRX_PKT_SEEN_REG);
	reg_wr(HDMIRX_PKT_SEEN_REG, HDMIRX_PKT_SEEN_PIS_MASK);
}

void first_rxmac_start(void)
{
	uint8_t i;

	for (i = 0u; i < SZ_N; i++)
		rm_size[i] = 0u;
	for (i = 0u; i < SY_N; i++)
		rm_sync[i] = 0u;
	rm_phase = RM_PH_IDLE;
	rm_at = first_input_rec(RM_T_SIZE, rm_size, SZ_N);
	rm_sy_at = first_input_rec(RM_T_SYNC, rm_sync, SY_N);
}

void first_rxmac_pass(bool locked)
{
	uint8_t i;

	if (!locked) {
		if (rm_phase != RM_PH_IDLE) {
			reg_upd(HDMIRX_OUT_EN_REG, RM_OUT_ALL, 0u);
			reg_upd(MEAS_OFFLINE_CTRL1_REG,
				MEAS_OFFLINE_CTRL1_CONTINUOUS_MASK | MEAS_OFFLINE_CTRL1_START_MASK,
				0u);
		}
		rm_phase = RM_PH_IDLE;
		rm_size[SZ_STATE] &= RM_EVER;
	} else if (rm_phase == RM_PH_IDLE) {
		rm_mac_init();
		rm_out_on();
		rm_measure_set();
		rm_old = 0u;
		rm_phase = RM_PH_STOP;
		if (rm_sync[SY_STARTS] != U8_MAX)
			rm_sync[SY_STARTS]++;
	} else if (rm_phase == RM_PH_STOP) {
		reg_upd(MEAS_OFFLINE_CTRL1_REG,
			MEAS_OFFLINE_CTRL1_CONTINUOUS_MASK | MEAS_OFFLINE_CTRL1_START_MASK,
			MEAS_OFFLINE_CTRL1_CONTINUOUS_MASK | MEAS_OFFLINE_CTRL1_START_MASK);
		rm_size[SZ_STATE] |= RM_RUNNING;
		rm_phase = RM_PH_RUN;
	} else {
		rm_look();
	}
	for (i = 0u; i < SZ_N; i++)
		first_core_log[rm_at + i] = rm_size[i];
	for (i = 0u; i < SY_N; i++)
		first_core_log[rm_sy_at + i] = rm_sync[i];
}
