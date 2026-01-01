// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The MAC and the measure of the input look (spec/first.md "The MAC and the measure"): the decoder
 * of receiver page 71 set up as seq/rx_mac_init.tsv has it, its outputs opened as in
 * seq/rx_mac_verify.tsv, and the off-line measure of seq/rx_measure.tsv left running on
 * them. It gives the size of the picture and keeps a list of the different ones it saw; no
 * interrupt, no key register, nothing captured.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "loader/first_core.h"
#include "loader/first_input.h"

/* record numbers after those of loader/first_input.c */
#define RM_T_SIZE 0x49u /* the size of the picture: goes on changing in the log */
#define RM_T_SYNC 0x4Au /* syncs, packets, starts: goes on changing too */
#define RM_T_LIST 0x4Du /* and 4E: the different pictures since the start, oldest first */

/* bytes of the record 49, high byte first; counters of one byte stop at 255 */
#define SZ_STATE    0u /* RM_* bits */
#define SZ_ERRORS   1u /* MEAS_OFFLINE_ERRORS at this look */
#define SZ_POLARITY 2u /* MEAS_OFFLINE_POLARITY of the last result */
#define SZ_MOVED    3u /* results with another size than the one before */
#define SZ_SIZE     4u /* 8: H total, V total, H active, V active */
#define SZ_V_TOTAL  6u
#define SZ_H_ACTIVE 8u
#define SZ_V_ACTIVE 10u
#define SZ_H_CLOCKS 12u /* 2: measure clocks of a line */
#define SZ_RESULTS  14u /* 2: results read, wraps */
#define SZ_N        16u
#define SZ_SIZE_N   8u

/* bits of SZ_STATE */
#define RM_NOW     0x01u /* the last result is of this look or the one before */
#define RM_EVER    0x02u
#define RM_RUNNING 0x04u /* the measure runs */

/* bytes of the record 4A */
#define SY_H_WIDTH  0u  /* 2: H sync, one phase, in measure clocks */
#define SY_V_WIDTH  2u  /* 2: V sync, one phase, in lines */
#define SY_DEPTH    4u  /* HDMIRX_GCP_DEPTH */
#define SY_PACKETS  5u  /* HDMIRX_PKT_SEEN, since the look before */
#define SY_ERRORS   6u  /* looks with an error flag of the measure */
#define SY_STARTS   7u  /* times the MAC and the measure were set up */
#define SY_PICTURES 8u  /* different pictures since the start, stops at LS_ROOM + 1 */
#define SY_FLAGS    9u  /* every error flag since the start */
#define SY_MISFIT   10u /* measures begun again since the capture found another size */
#define SY_ANEW     11u /* set-ups of the MAC since that alone did not help */
#define SY_ROW      12u /* the most looks with an error flag between two results */
#define SY_RELOCK   13u /* locks of the PHY asked for since that did not help either */
#define SY_N        14u

/* one row of the records 4D and 4E, high byte first; all 0 = none */
#define LS_CLOCK 0u  /* 2: count of the TMDS clock */
#define LS_SIZE  2u  /* 8: as SZ_SIZE */
#define LS_LINE  10u /* 2: as SZ_H_CLOCKS */
#define LS_ROW_N 12u
#define LS_ROOM  8u  /* rows */
#define LS_HALF  48u /* one record holds half of the rows (CORE_TEST_SIZE) */
#define LS_N     (2u * LS_HALF)
#define LS_SAME  8u /* counts of 27 kHz that make no other clock */
#define LS_TWICE 2u /* a size counts after so many equal results in a row */

/* phases, one look each */
#define RM_PH_IDLE 0u
#define RM_PH_STOP 1u /* the measure is set up and stopped, long enough at the next look */
#define RM_PH_RUN  2u

/* looks without a result until the last one counts as old; a frame of 20 Hz takes one */
#define RM_OLD_LOOKS 4u

/* how often in a row the measure is begun again before more is done; powers of 2 */
#define RM_ANEW   4u  /* the MAC set up as well */
#define RM_RELOCK 16u /* and the PHY locked anew */

/* packet types of the two slots, AVI InfoFrame and General Control */
#define RM_SLOT_AVI 0x82u
#define RM_SLOT_GCP 0x03u

/*
 * seq/rx_measure.tsv step 23: the half timeout flag is no error. The two overflows of the
 * data enable's counters are: with one of them the size is wrong and stays so
 */
#define RM_ERRORS                                                                          \
	(MEAS_OFFLINE_ERRORS_VS_TIME_OUT_MASK | MEAS_OFFLINE_ERRORS_V_OVER_FLOW_A_MASK |   \
	 MEAS_OFFLINE_ERRORS_H_OVER_FLOW_A_MASK | MEAS_OFFLINE_ERRORS_V_OVER_FLOW_D_MASK | \
	 MEAS_OFFLINE_ERRORS_H_OVER_FLOW_D_MASK)

/* the signs of the syncs in MEAS_OFFLINE_POLARITY, those of the capture's side */
#define RM_POLARITY \
	(MEAS_OFFLINE_POLARITY_VS_POLARITY_A_MASK | MEAS_OFFLINE_POLARITY_HS_POLARITY_A_MASK)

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
static uint16_t XDATA rm_ls_at; /* the same of the record 4D */
static uint16_t XDATA rm_l2_at; /* the same of the record 4E */
static uint8_t XDATA rm_list[LS_N];
static uint8_t XDATA rm_equal; /* results with the same size in a row */
static uint8_t XDATA rm_row;   /* looks with an error flag since the last result */
static bool XDATA rm_relock;   /* the PHY has to be locked anew */

static void rm_count(uint8_t at)
{
	if (rm_sync[at] != U8_MAX)
		rm_sync[at]++;
}

/* the decoder: error handling, packet slots, HDMI or DVI by what comes, no watchdog on video */
static void rm_mac_init(void)
{
	reg_upd(HDMIRX_OUT_EN_REG, HDMIRX_OUT_EN_AOE_MASK | RM_OUT_ALL, REG_FIELDS_OFF);
	reg_upd(HDMIRX_AUDIO_SYNC_SEL_REG,
		HDMIRX_AUDIO_SYNC_SEL_HS_WIDTH_SEL_MASK | HDMIRX_AUDIO_SYNC_SEL_HDCP_VS_SEL_MASK,
		REG_FIELDS_OFF);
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
		REG_FIELDS_OFF);
	reg_wr(HDMIRX_H20_CTRL_REG, REG_FIELDS_OFF);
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

/* data, syncs and clock out of the decoder (seq/rx_mac_verify.tsv, verb video out) */
static void rm_out_on(void)
{
	reg_wr(HDMIRX_PORCH_CTRL_REG, REG_FIELDS_OFF);
	reg_fwr(HDMIRX_DEEP_CTRL_DPC_BYPASS_DIS, 0u);
	RM_PORT(HDMIRX_P_AVMUTE_CTRL, HDMIRX_P_AVMUTE_CTRL_VE_MASK, HDMIRX_P_AVMUTE_CTRL_VE_MASK);
	RM_PORT(HDMIRX_P_DEEP_SET0, HDMIRX_P_DEEP_SET0_DPC_EN_MASK, HDMIRX_P_DEEP_SET0_DPC_EN_MASK);
	reg_upd(HDMIRX_OUT_EN_REG, RM_OUT_ALL, REG_FIELDS_ON);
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
		MEAS_OFFLINE_CTRL1_CONTINUOUS_MASK | MEAS_OFFLINE_CTRL1_START_MASK, REG_FIELDS_OFF);
}

/* the measure from its set-up again for the @row-th time in a row, now and then with more */
static void rm_again(uint8_t row)
{
	rm_size[SZ_STATE] &= RM_EVER | RM_NOW;
	rm_measure_set();
	rm_phase = RM_PH_STOP;
	if ((row & (RM_ANEW - 1u)) == 0u) {
		rm_count(SY_ANEW);
		reg_upd(HDMIRX_OUT_EN_REG, RM_OUT_ALL, REG_FIELDS_OFF);
		rm_equal = 0u;
		rm_phase = RM_PH_IDLE;
	}
	if ((row & (RM_RELOCK - 1u)) == 0u) {
		rm_count(SY_RELOCK);
		rm_relock = true;
	}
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
	i = rm_size[SZ_POLARITY];
	rm_size[SZ_POLARITY] = reg_rd(MEAS_OFFLINE_POLARITY_REG);
	/*
	 * the capture counts from the leading edge of the syncs: with another polarity its window
	 * lies elsewhere, though the size is the same
	 */
	if (((i ^ rm_size[SZ_POLARITY]) & RM_POLARITY) != 0u)
		rm_equal = 0u;
	rm_put(&rm_size[SZ_SIZE], reg_frd(MEAS_OFFLINE_HTOTAL_D_M_HS_PERIOD_D),
	       reg_rd(MEAS_OFFLINE_HTOTAL_D_L_REG));
	rm_put(&rm_size[SZ_V_TOTAL], reg_frd(MEAS_OFFLINE_VPERIOD_M_VS_PERIOD_A),
	       reg_rd(MEAS_OFFLINE_VPERIOD_L_REG));
	rm_put(&rm_size[SZ_H_ACTIVE], reg_frd(MEAS_OFFLINE_HACTIVE_D_M_HS_PULSE_D),
	       reg_rd(MEAS_OFFLINE_HACTIVE_D_L_REG));
	rm_put(&rm_size[SZ_V_ACTIVE], reg_frd(MEAS_OFFLINE_VACTIVE_D_M_VS_PERIOD_D),
	       reg_rd(MEAS_OFFLINE_VACTIVE_D_L_REG));
	rm_put(&rm_size[SZ_H_CLOCKS], reg_frd(MEAS_OFFLINE_HPERIOD_M_HS_PERIOD_A),
	       reg_rd(MEAS_OFFLINE_HPERIOD_L_REG));
	rm_put(&rm_sync[SY_H_WIDTH], reg_frd(MEAS_OFFLINE_HSWIDTH_M_HS_PULSE_A),
	       reg_rd(MEAS_OFFLINE_HSWIDTH_L_REG));
	rm_put(&rm_sync[SY_V_WIDTH], reg_frd(MEAS_OFFLINE_VSWIDTH_M_VS_PULSE_A),
	       reg_rd(MEAS_OFFLINE_VSWIDTH_L_REG));
	for (i = 0u; i < SZ_SIZE_N && old[i] == rm_size[SZ_SIZE + i]; i++)
		;
	if (i != SZ_SIZE_N) {
		rm_equal = 0u;
		if ((rm_size[SZ_STATE] & RM_EVER) != 0u && rm_size[SZ_MOVED] != U8_MAX)
			rm_size[SZ_MOVED]++;
	}
	if (rm_equal != LS_TWICE)
		rm_equal++;
	rm_size[SZ_STATE] |= RM_NOW | RM_EVER;
	if (++rm_size[SZ_RESULTS + 1u] == 0u)
		rm_size[SZ_RESULTS]++;
	rm_old = 0u;
	rm_row = 0u;
}

/* a row of the list: the clock, the size and the line of the last result */
static void rm_list_put(uint8_t at, uint16_t clock)
{
	uint8_t i;

	rm_list[at + LS_CLOCK] = HI8(clock);
	rm_list[at + LS_CLOCK + 1u] = LO8(clock);
	for (i = 0u; i < SZ_SIZE_N; i++)
		rm_list[at + LS_SIZE + i] = rm_size[SZ_SIZE + i];
	rm_list[at + LS_LINE] = rm_size[SZ_H_CLOCKS];
	rm_list[at + LS_LINE + 1u] = rm_size[SZ_H_CLOCKS + 1u];
}

/* the picture into the list when it is another one than the last there */
static void rm_list_add(uint16_t clock)
{
	uint8_t n = rm_sync[SY_PICTURES];
	uint8_t at;
	uint8_t i;

	if (n > LS_ROOM)
		return;
	if (n != 0u) {
		at = (n - 1u) * LS_ROW_N;
		for (i = 0u; i < SZ_SIZE_N && rm_list[at + LS_SIZE + i] == rm_size[SZ_SIZE + i];
		     i++)
			;
		if (i == SZ_SIZE_N && (uint16_t)(U16(rm_list[at], rm_list[at + 1u]) + LS_SAME -
						 clock) <= LS_SAME + LS_SAME)
			return;
	}
	if (n < LS_ROOM)
		rm_list_put(n * LS_ROW_N, clock);
	rm_sync[SY_PICTURES]++;
	for (i = 0u; i < LS_HALF; i++) {
		first_core_log[rm_ls_at + i] = rm_list[i];
		first_core_log[rm_l2_at + i] = rm_list[LS_HALF + i];
	}
}

/* one look at the running measure */
static void rm_look(uint16_t clock)
{
	rm_size[SZ_ERRORS] = reg_rd(MEAS_OFFLINE_ERRORS_REG);
	if (rm_old != RM_OLD_LOOKS)
		rm_old++;
	rm_sync[SY_FLAGS] |= rm_size[SZ_ERRORS];
	if ((rm_size[SZ_ERRORS] & RM_ERRORS) != 0u) {
		rm_count(SY_ERRORS);
		rm_row++; /* wraps, all the steps come again */
		if (rm_row > rm_sync[SY_ROW])
			rm_sync[SY_ROW] = rm_row;
		/* it stays wrong until it is started anew */
		rm_again(rm_row);
	} else if (reg_frd(MEAS_OFFLINE_CTRL1_DONE) == 0u) { /* 0: a result is ready */
		rm_read();
		if (rm_equal == LS_TWICE)
			rm_list_add(clock);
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
	for (i = 0u; i < LS_N; i++)
		rm_list[i] = 0u;
	rm_phase = RM_PH_IDLE;
	rm_equal = 0u;
	rm_row = 0u;
	rm_relock = false;
	rm_at = first_input_rec(RM_T_SIZE, rm_size, SZ_N);
	rm_sy_at = first_input_rec(RM_T_SYNC, rm_sync, SY_N);
	rm_ls_at = first_input_rec(RM_T_LIST, rm_list, LS_HALF);
	rm_l2_at = first_input_rec(RM_T_LIST + 1u, &rm_list[LS_HALF], LS_HALF);
}

bool first_rxmac_picture(void)
{
	return (rm_size[SZ_STATE] & RM_NOW) != 0u;
}

const uint8_t XDATA *first_rxmac_size(void)
{
	if ((rm_size[SZ_STATE] & RM_NOW) == 0u || rm_equal != LS_TWICE)
		return 0;
	return &rm_size[SZ_H_ACTIVE];
}

void first_rxmac_misfit(uint8_t row)
{
	if (rm_phase != RM_PH_RUN)
		return;
	rm_count(SY_MISFIT);
	rm_equal = 0u;
	rm_again(row);
}

bool first_rxmac_relock(void)
{
	bool now = rm_relock;

	rm_relock = false;
	return now;
}

void first_rxmac_pass(bool locked, uint16_t clock)
{
	uint8_t i;

	if (!locked) {
		if (rm_phase != RM_PH_IDLE) {
			reg_upd(HDMIRX_OUT_EN_REG, RM_OUT_ALL, REG_FIELDS_OFF);
			reg_upd(MEAS_OFFLINE_CTRL1_REG,
				MEAS_OFFLINE_CTRL1_CONTINUOUS_MASK | MEAS_OFFLINE_CTRL1_START_MASK,
				REG_FIELDS_OFF);
		}
		rm_phase = RM_PH_IDLE;
		rm_equal = 0u;
		rm_relock = false; /* a lock comes anyway */
		rm_size[SZ_STATE] &= RM_EVER;
	} else if (rm_phase == RM_PH_IDLE) {
		rm_mac_init();
		rm_out_on();
		rm_measure_set();
		rm_old = 0u;
		rm_phase = RM_PH_STOP;
		rm_count(SY_STARTS);
	} else if (rm_phase == RM_PH_STOP) {
		reg_upd(MEAS_OFFLINE_CTRL1_REG,
			MEAS_OFFLINE_CTRL1_CONTINUOUS_MASK | MEAS_OFFLINE_CTRL1_START_MASK,
			MEAS_OFFLINE_CTRL1_CONTINUOUS_MASK | MEAS_OFFLINE_CTRL1_START_MASK);
		rm_size[SZ_STATE] |= RM_RUNNING;
		rm_phase = RM_PH_RUN;
	} else {
		rm_look(clock);
	}
	for (i = 0u; i < SZ_N; i++)
		first_core_log[rm_at + i] = rm_size[i];
	for (i = 0u; i < SY_N; i++)
		first_core_log[rm_sy_at + i] = rm_sync[i];
}
