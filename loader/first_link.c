// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The link look (spec/first.md "The link look"): link clock, transmitter, link training with the
 * panel, its status and its symbol error counts, transmitter off. The steps are those of
 * spec/edp/link_training.md and spec/edp/edp_phy.md with the values of this board. Every value
 * is written as a constant, so that the write gate sees it (spec/first/writes_link.tsv).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "loader/first_core.h"
#include "loader/first_look.h"
#include "lib/dpcd.h"
#include "loader/first_link.h"
#include "loader/first_colour.h"
#include "loader/first_show.h"

/* record numbers after those of loader/first_look.c; a = the setting, LK_**/
#define LK_T_FOUND 0x38u /* the transmitter as the reset left it, a = 0 */
#define LK_T_CLOCK 0x39u /* the link clock */
#define LK_T_TRAIN 0x3Au /* the training */
#define LK_T_HOLD  0x3Bu /* status after it, symbol errors over LK_HOLD_MS */
#define LK_T_CFG   0x3Cu /* DPCD 100-10F as the panel has it */
#define LK_T_OFF   0x3Du /* the transmitter off, and what the panel says then */

/* the settings, tried in this order */
#define LK_RBR_SSC 0u /* 1.62 Gb/s with down-spread, as the factory */
#define LK_RBR     1u /* 1.62 Gb/s, no spread */
#define LK_HBR     2u /* 2.7 Gb/s, no spread, as the other board drives such a panel */
#define LK_N       3u
/*
 * the first setting: a colour look and a show look need one trained link, the last one's
 */
#if FIRST_COLOUR_IMAGE || FIRST_SHOW_IMAGE
#define LK_FIRST LK_HBR
#else
#define LK_FIRST LK_RBR_SSC
#endif

/* details of a record 3A next to FL_**/
#define LK_NO_CR 5u /* no clock recovery */
#define LK_NO_EQ 6u /* no equalisation, symbol lock or alignment */

/* requests: reads, then native writes */
#define RQ_CFG       0x10u /* DPCD 100-10F */
#define RQ_ERRORS    0x11u /* DPCD 210-21F; a read clears the counts */
#define RQ_LINKSTAT  0x12u /* DPCD 200-20F */
#define RQ_W_D0      0x18u
#define RQ_W_RBR     0x19u
#define RQ_W_HBR     0x1Au
#define RQ_W_LANES   0x1Bu
#define RQ_W_FRAMING 0x1Cu
#define RQ_W_SPREAD  0x1Du
#define RQ_W_NOSPR   0x1Eu
#define RQ_W_TPS1    0x1Fu
#define RQ_W_TPS2    0x20u
#define RQ_W_LEVELS  0x21u
#define RQ_W_NOTPS   0x22u
#define RQ_W_ASSR    0x23u

/* times and loop counts (spec/edp/link_training.md) */
#define LK_HPD_MS    50u /* T3 >= 50 ms: hot plug to training */
#define LK_D0_MS     10u /* spec/edp/link_training.md step 1 */
#define LK_PHY_MS    10u
#define LK_CMU_MS    2u   /* spec/edp/edp_phy.md: the link clock settles */
#define LK_CLOCK_MS  20u  /* the link clock has this long */
#define LK_STEP_MS   1u   /* spec/edp/link_training.md steps 4, 5: >= 400 us */
#define LK_CR_READS  10u  /* spec/edp/link_training.md step 4 */
#define LK_EQ_READS  6u   /* spec/edp/link_training.md step 5 */
#define LK_SETTLE_MS 5u   /* spec/edp/link_training.md step 7 */
#define LK_HOLD_MS   200u /* idle pattern, errors counted over 1.3e8 symbols */

/*
 * bits a second = crystal x (N.F + 4) x 2, N.F with 12 bits behind the point (spec/edp/edp_phy.md):
 * 1.62 Gb/s, 52.572; 2.7 Gb/s, seq/dptx_cmu.tsv steps 14-16, 90.287
 */
#define CMU_RBR     0x034927UL
#define CMU_HBR     0x05A497UL
#define CMU_N_FIXED 0x80u /* the top bit of the register of N beside its bits 8:4 */
#define CMU_N_V(nf) (CMU_N_FIXED | HI8_24(nf))
/*
 * the spread the factory firmware sets for 1.62 Gb/s and the lane currents and pre-emphasis it
 * takes for this panel
 */
#define SSC_PERIOD   448u
#define SSC_STEP     10u
#define CURRENT      2u /* of a lane; a register has those of two lanes */
#define PREEMPH      0u
#define CURRENT_V(c) ((c) << 4 | (c))

/* places in first_look_buf after a read from DPCD 200 */
#define AT_L01   DPCD_IDX(DPCD_LANE0_1_STATUS, DPCD_SINK_COUNT)
#define AT_L23   DPCD_IDX(DPCD_LANE23_STATUS, DPCD_SINK_COUNT)
#define AT_ALIGN (AT_L23 + 1u)
#define AT_ADJ   DPCD_IDX(DPCD_ADJUST_REQUEST_LANE0_1, DPCD_SINK_COUNT)

/* places in first_link_seen after the status: the training, or the errors */
#define SEEN_LEVELS (DPCD_STATUS_LEN + 2u) /* behind the two counts of reads */
#define CLOCK_REC_N 10u                    /* bytes of a record 39 */

uint8_t XDATA first_link_seen[FIRST_LOOK_LEN];
static uint8_t XDATA lk_level[DPCD_LANES_MAX]; /* DPCD 103-106 as last sent */
static uint8_t XDATA lk_cr;
static uint8_t XDATA lk_eq;
static uint8_t XDATA lk_last; /* the last request */

/* ---- requests */
static void lk_levels(void)
{
	reg_wr(EDPTX_AUX_WDATA_REG, lk_level[0]);
	reg_wr(EDPTX_AUX_WDATA_REG, lk_level[1]);
	reg_wr(EDPTX_AUX_WDATA_REG, lk_level[2]);
	reg_wr(EDPTX_AUX_WDATA_REG, lk_level[3]);
}

static void lk_read_request(uint8_t rq)
{
	reg_wr(EDPTX_AUX_CMD_REG, EDPTX_AUX_CMD_CMD_NATIVE_RD);
	if (rq == RQ_CFG)
		reg_wr(EDPTX_AUX_ADDR_M_REG, DPCD_ADDR_MID(DPCD_LINK_BW_SET));
	else
		reg_wr(EDPTX_AUX_ADDR_M_REG, DPCD_ADDR_MID(DPCD_SINK_COUNT)); /* of DPCD_ERRORS too
									       */
	if (rq == RQ_ERRORS)
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_ERRORS));
	else /* DPCD_LINK_BW_SET has the same low byte */
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_SINK_COUNT));
	reg_wr(EDPTX_AUX_LEN_REG, FL_AUX_LEN(FIRST_LOOK_LEN));
}

/* the only DPCD bytes this image can write are 100-107, 10A and 600 */
void first_link_request(uint8_t rq)
{
	if (rq < FIRST_LINK_RQ_WRITE) {
		lk_read_request(rq);
		return;
	}
	reg_wr(EDPTX_AUX_CMD_REG, EDPTX_AUX_CMD_CMD_NATIVE_WR);
	if (rq == RQ_W_D0) {
		reg_wr(EDPTX_AUX_ADDR_M_REG, DPCD_ADDR_MID(DPCD_SET_POWER));
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_SET_POWER));
		reg_wr(EDPTX_AUX_LEN_REG, FL_AUX_LEN(1u));
		reg_wr(EDPTX_AUX_WDATA_REG, DPCD_POWER_D0);
		return;
	}
	reg_wr(EDPTX_AUX_ADDR_M_REG, DPCD_ADDR_MID(DPCD_LINK_BW_SET)); /* of all that follow */
	if (rq == RQ_W_TPS1 || rq == RQ_W_TPS2) {
		/* and the levels */
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_TRAINING_PATTERN_SET));
		reg_wr(EDPTX_AUX_LEN_REG, FL_AUX_LEN(1u + DPCD_LANES_MAX));
		if (rq == RQ_W_TPS1)
			reg_wr(EDPTX_AUX_WDATA_REG, DPCD_TPS1);
		else
			reg_wr(EDPTX_AUX_WDATA_REG, DPCD_TPS2);
		lk_levels();
		return;
	}
	if (rq == RQ_W_LEVELS) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_TRAINING_LANE0_SET));
		reg_wr(EDPTX_AUX_LEN_REG, FL_AUX_LEN(DPCD_LANES_MAX));
		lk_levels();
		return;
	}
	reg_wr(EDPTX_AUX_LEN_REG, FL_AUX_LEN(1u));
	if (rq == RQ_W_RBR || rq == RQ_W_HBR) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_LINK_BW_SET));
		if (rq == RQ_W_RBR)
			reg_wr(EDPTX_AUX_WDATA_REG, DPCD_LINK_BW_1_62);
		else
			reg_wr(EDPTX_AUX_WDATA_REG, DPCD_LINK_BW_2_7);
	} else if (rq == RQ_W_LANES) {
		/* framing comes from 10A */
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_LANE_COUNT_SET));
		reg_wr(EDPTX_AUX_WDATA_REG, DPCD_LANES_MAX);
	} else if (rq == RQ_W_SPREAD || rq == RQ_W_NOSPR) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_DOWNSPREAD_CTRL));
		if (rq == RQ_W_SPREAD)
			reg_wr(EDPTX_AUX_WDATA_REG, DPCD_SPREAD_AMP);
		else
			reg_wr(EDPTX_AUX_WDATA_REG, REG_FIELDS_OFF);
	} else if (rq == RQ_W_NOTPS) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_TRAINING_PATTERN_SET));
		reg_wr(EDPTX_AUX_WDATA_REG, DPCD_TP_OFF);
	} else {
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_EDP_CONFIGURATION_SET));
		if (rq == RQ_W_FRAMING)
			reg_wr(EDPTX_AUX_WDATA_REG, DPCD_EDP_FRAMING_CHANGE_EN);
		else
			reg_wr(EDPTX_AUX_WDATA_REG, DPCD_EDP_ASSR_FRAMING);
	}
}

static uint8_t lk_aux(uint8_t rq)
{
	lk_last = rq;
	return first_look_aux(rq);
}

/* ---- the transmitter */
void first_link_off(void)
{
	reg_upd(EDPTX_ML_PAT_REG, EDPTX_ML_PAT_PAT_MASK | EDPTX_ML_PAT_CHG_MASK,
		EDPTX_ML_PAT_PAT_IDLE | EDPTX_ML_PAT_CHG_VSYNC);
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_BIST_MODE_MASK, EDPTX_BIST1_BIST_MODE_OFF);
	reg_upd(EDPTX_BIST0_REG, EDPTX_BIST0_BIST_REPEAT_MASK, EDPTX_BIST0_BIST_REPEAT_OFF);
	reg_upd(EDPTX_CMU_CTRL_REG, EDPTX_CMU_CTRL_SSC_EN_MASK, EDPTX_CMU_CTRL_SSC_EN_OFF);
	reg_upd(EDPTX_CMU_MODE_REG, EDPTX_CMU_MODE_LDO_EN_MASK, REG_FIELDS_OFF);
	reg_upd(EDPTX_PAD_PWR_REG,
		EDPTX_PAD_PWR_BIAS_EN_MASK | EDPTX_PAD_PWR_PORTA_PWR_MASK |
			EDPTX_PAD_PWR_PORTB_PWR_MASK,
		EDPTX_PAD_PWR_BIAS_EN_OFF | EDPTX_PAD_PWR_PORTA_PWR_OFF |
			EDPTX_PAD_PWR_PORTB_PWR_OFF);
	/* the panel's data sheet wants the main link pulled down while it is not valid */
	reg_upd(EDPTX_PAD_PDA_REG, EDPTX_PAD_PDA_PD_WEAK_MASK, EDPTX_PAD_PDA_PD_WEAK_ON);
	reg_upd(EDPTX_PAD_PDB_REG, EDPTX_PAD_PDB_PD_MASK, EDPTX_PAD_PDB_PD_WEAK);
	reg_upd(EDPTX_PAD_PWR_REG, EDPTX_PAD_PWR_CMU_PWR_MASK, EDPTX_PAD_PWR_CMU_PWR_OFF);
	reg_wr(EDPTX_LANES_REG, EDPTX_LANES_LANES_NONE);
	reg_upd(EDPTX_PHYRST_REG, EDPTX_PHYRST_RSTN_MASK, EDPTX_PHYRST_RSTN_RESET);
}

/* the link clock from off (seq/dptx_cmu.tsv steps 2-17) */
static void lk_clock(uint8_t a)
{
	reg_upd(EDPTX_CMU_MODE_REG, EDPTX_CMU_MODE_REF_SEL_MASK | EDPTX_CMU_MODE_DP_MODE_MASK,
		EDPTX_CMU_MODE_REF_SEL_XTAL | EDPTX_CMU_MODE_DP_MODE_ON);
	reg_upd(EDPTX_CMU_MAN_REG, EDPTX_CMU_MAN_MAN_MASK, REG_FIELDS_OFF);
	reg_upd(EDPTX_CMU_CTRL_REG,
		EDPTX_CMU_CTRL_WDOG_MASK | EDPTX_CMU_CTRL_SPREAD_MASK | EDPTX_CMU_CTRL_SSC_EN_MASK,
		EDPTX_CMU_CTRL_WDOG_OFF | EDPTX_CMU_CTRL_SPREAD_DOWN | EDPTX_CMU_CTRL_SSC_EN_OFF);
	reg_upd(EDPTX_CMU_DIV_REG, EDPTX_CMU_DIV_DIV_MASK, REG_FIELDS_OFF);
	reg_upd(EDPTX_CMU_LDO_REG, EDPTX_CMU_LDO_LDO_VCO_MASK | EDPTX_CMU_LDO_LDO_PFD_MASK,
		REG_FIELDS_ON);
	reg_upd(EDPTX_CMU_DUTY_REG, EDPTX_CMU_DUTY_DUTY_MASK, REG_FIELDS_ON);
	reg_upd(EDPTX_CMU_VCO_REG, EDPTX_CMU_VCO_KVCO_MASK, EDPTX_CMU_VCO_KVCO_LARGE_CCO);
	reg_upd(EDPTX_CMU_BAND_REG, EDPTX_CMU_BAND_R2_MASK, REG_FIELDS_ON);
	reg_upd(EDPTX_CMU_PI_REG, EDPTX_CMU_PI_PI_MASK, EDPTX_CMU_PI_PI_UA12);
	reg_upd(EDPTX_CMU_DUTY_REG, EDPTX_CMU_DUTY_OUT_RANGE_MASK, REG_FIELDS_OFF);
	reg_wr(EDPTX_CMU_LPF_REG,
	       EDPTX_CMU_LPF_LPF_R_KOHM17 | EDPTX_CMU_LPF_LPF_C_MASK | EDPTX_CMU_LPF_CP_UA19);
	if (a == LK_HBR) {
		reg_wr(EDPTX_CMU_F_REG, LO8(CMU_HBR));
		reg_wr(EDPTX_CMU_NF_REG, HI8((uint16_t)CMU_HBR));
		reg_wr(EDPTX_CMU_N_REG, CMU_N_V(CMU_HBR));
	} else {
		reg_wr(EDPTX_CMU_F_REG, LO8(CMU_RBR));
		reg_wr(EDPTX_CMU_NF_REG, HI8((uint16_t)CMU_RBR));
		reg_wr(EDPTX_CMU_N_REG, CMU_N_V(CMU_RBR));
	}
	reg_upd(EDPTX_PAD_PWR_REG, EDPTX_PAD_PWR_CMU_PWR_MASK, EDPTX_PAD_PWR_CMU_PWR_ON);
	first_look_wait(LK_CMU_MS);
}

/* the transmitter on, in the factory firmware's order (seq/panel_on.tsv) */
static void lk_phy(void)
{
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_SEED_MASK | EDPTX_BIST1_IF8_MASK, REG_FIELDS_ON);
	reg_upd(EDPTX_SCR_REG,
		EDPTX_SCR_SCR_MODE_MASK | EDPTX_SCR_EDP_MODE_MASK | EDPTX_SCR_CLK_INV_MASK,
		EDPTX_SCR_SCR_MODE_DP | EDPTX_SCR_EDP_MODE_ON | EDPTX_SCR_CLK_INV_OFF);
	reg_upd(EDPTX_VCM_REG, EDPTX_VCM_VCM_MASK, EDPTX_VCM_VCM_V_1V0);
	reg_upd(EDPTX_BIAS_REG, EDPTX_BIAS_ISEL_MASK, EDPTX_BIAS_ISEL_BOARD);
	reg_upd(EDPTX_PAD_PDA_REG, EDPTX_PAD_PDA_PD_WEAK_MASK, EDPTX_PAD_PDA_PD_WEAK_OFF);
	reg_upd(EDPTX_PAD_PDB_REG, EDPTX_PAD_PDB_PD_MASK, EDPTX_PAD_PDB_PD_OFF);
	reg_upd(EDPTX_PAD_PWR_REG,
		EDPTX_PAD_PWR_BIAS_EN_MASK | EDPTX_PAD_PWR_PORTA_PWR_MASK |
			EDPTX_PAD_PWR_PORTB_PWR_MASK,
		EDPTX_PAD_PWR_BIAS_EN_ON | EDPTX_PAD_PWR_PORTA_PWR_ON | EDPTX_PAD_PWR_PORTB_PWR_ON);
	reg_upd(EDPTX_CMU_MODE_REG, EDPTX_CMU_MODE_LDO_EN_MASK, EDPTX_CMU_MODE_LDO_EN_ON);
	reg_upd(EDPTX_PHYRST_REG, EDPTX_PHYRST_RSTN_MASK, EDPTX_PHYRST_RSTN_RUN);
	reg_wr(EDPTX_LANES_REG, EDPTX_LANES_LANES_ALL);
	reg_upd(EDPTX_Z0_TOP_REG, EDPTX_Z0_TOP_Z0_MASK, EDPTX_Z0_TOP_Z0_ALL);
	reg_wr(EDPTX_Z0A_REG, EDPTX_Z0A_Z0_TERM_NOMINAL);
	reg_wr(EDPTX_Z0B_REG, EDPTX_Z0B_Z0_TERM_NOMINAL);
	reg_upd(EDPTX_BIST0_REG, EDPTX_BIST0_LANE0_SKEW_MASK | EDPTX_BIST0_LANE1_SKEW_MASK,
		EDPTX_BIST0_LANE0_SKEW_NONE | EDPTX_BIST0_LANE1_SKEW_BOARD);
	reg_upd(EDPTX_SKEW32_REG, EDPTX_SKEW32_LANE2_SKEW_MASK | EDPTX_SKEW32_LANE3_SKEW_MASK,
		EDPTX_SKEW32_LANE2_SKEW_STAGES4 | EDPTX_SKEW32_LANE3_SKEW_STAGES6);
	first_look_wait(LK_PHY_MS);
}

/* lanes, levels, patterns (seq/link_training.tsv steps 10-26) */
static void lk_setup(void)
{
	reg_upd(EDPTX_SCR_REG, EDPTX_SCR_ENH_MODE_MASK, EDPTX_SCR_ENH_MODE_OFF);
	reg_upd(EDPTX_PNSWAP_REG, EDPTX_PNSWAP_SWAP_MASK, REG_FIELDS_OFF);
	/* the wiring of this board; P and N as they are */
	reg_wr(EDPTX_LANESEL32_REG, EDPTX_LANESEL32_SEL_LANE2 | EDPTX_LANESEL32_SEL_L2_LANE3);
	reg_wr(EDPTX_LANESEL10_REG, EDPTX_LANESEL10_SEL_LANE0 | EDPTX_LANESEL10_SEL_L0_LANE1);
	reg_wr(EDPTX_SFIFO_ORDER_REG, EDPTX_SFIFO_ORDER_ORDER_BOARD);
	reg_upd(EDPTX_PRE_L3_REG, EDPTX_PRE_L3_PRE_MASK, reg_fval(EDPTX_PRE_L3_PRE, PREEMPH));
	reg_upd(EDPTX_PRE_L2_REG, EDPTX_PRE_L2_PRE_MASK, reg_fval(EDPTX_PRE_L2_PRE, PREEMPH));
	reg_upd(EDPTX_PRE_L1_REG, EDPTX_PRE_L1_PRE_MASK, reg_fval(EDPTX_PRE_L1_PRE, PREEMPH));
	reg_upd(EDPTX_PRE_L0_REG, EDPTX_PRE_L0_PRE_MASK, reg_fval(EDPTX_PRE_L0_PRE, PREEMPH));
	reg_wr(EDPTX_LANE_CUR0_REG, CURRENT_V(CURRENT));
	reg_wr(EDPTX_LANE_CUR1_REG, CURRENT_V(CURRENT));
	reg_wr(EDPTX_DBLCUR_REG, EDPTX_DBLCUR_BYTE_ALL_2X);
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_BIST_MODE_MASK, reg_fval(EDPTX_BIST1_BIST_MODE, 1u));
	reg_upd(EDPTX_SCR_REG, EDPTX_SCR_SCR_DIS_MASK, EDPTX_SCR_SCR_DIS_YES);
	reg_upd(EDPTX_PHYCTL_REG, EDPTX_PHYCTL_SRBS_MASK, EDPTX_PHYCTL_SRBS_OFF);
	reg_upd(EDPTX_MAC_CTRL_REG, EDPTX_MAC_CTRL_ENH_FRAME_MASK | EDPTX_MAC_CTRL_LANES_MASK,
		EDPTX_MAC_CTRL_ENH_FRAME_ON | EDPTX_MAC_CTRL_LANES_LANES_4);
	reg_upd(EDPTX_DPHY_REG, EDPTX_DPHY_LANES_MASK, REG_FIELDS_ON);
	reg_upd(EDPTX_SFIFO_CTRL_REG, EDPTX_SFIFO_CTRL_RUN_MASK, REG_FIELDS_OFF);
	reg_upd(EDPTX_SFIFO_CTRL_REG, EDPTX_SFIFO_CTRL_RUN_MASK, REG_FIELDS_ON);
}

static void lk_spread(void)
{
	reg_wr(EDPTX_SSC_PERIOD_HI_REG, HI8(SSC_PERIOD));
	reg_wr(EDPTX_SSC_PERIOD_LO_REG, LO8(SSC_PERIOD));
	reg_wr(EDPTX_SSC_STEP_HI_REG, HI8(SSC_STEP));
	reg_wr(EDPTX_SSC_STEP_LO_REG, LO8(SSC_STEP));
	reg_upd(EDPTX_CMU_CTRL_REG,
		EDPTX_CMU_CTRL_SSC_EN_MASK | EDPTX_CMU_CTRL_SDM_ORDER_MASK |
			EDPTX_CMU_CTRL_SSC_WAVE_MASK,
		EDPTX_CMU_CTRL_SSC_EN_ON);
}

static void lk_pattern(uint8_t tp1)
{
	reg_upd(EDPTX_BIST0_REG, EDPTX_BIST0_BIST_REPEAT_MASK | EDPTX_BIST0_TRAIN_PAT_MASK,
		EDPTX_BIST0_BIST_REPEAT_ON | EDPTX_BIST0_TRAIN_PAT_TRAIN);
	if (tp1 != 0u)
		reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_TP_SEL_MASK, EDPTX_BIST1_TP_SEL_TP1);
	else
		reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_TP_SEL_MASK, EDPTX_BIST1_TP_SEL_TP2);
}

/* the idle pattern of a trained link: alternate seed, scrambling (steps 45-48) */
static void lk_idle(void)
{
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_SEED_MASK, EDPTX_BIST1_SEED_SEED_FFFE);
	reg_upd(EDPTX_SCR_REG, EDPTX_SCR_SCR_DIS_MASK, EDPTX_SCR_SCR_DIS_NO);
	reg_upd(EDPTX_PHYCTL_REG, EDPTX_PHYCTL_SRBS_MASK, EDPTX_PHYCTL_SRBS_ON);
	reg_upd(EDPTX_ML_PAT_REG, EDPTX_ML_PAT_PAT_MASK | EDPTX_ML_PAT_CHG_MASK,
		EDPTX_ML_PAT_PAT_IDLE | EDPTX_ML_PAT_CHG_VSYNC);
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_BIST_MODE_MASK, EDPTX_BIST1_BIST_MODE_OFF);
	reg_upd(EDPTX_BIST0_REG, EDPTX_BIST0_BIST_REPEAT_MASK, EDPTX_BIST0_BIST_REPEAT_OFF);
}

/* ---- the training */
/* the levels the panel asks for, for the next request; the transmitter keeps its own */
static void lk_adjust(void)
{
	uint8_t i;
	uint8_t v;
	uint8_t swing;
	uint8_t pre;

	for (i = 0u; i < DPCD_LANES_MAX; i++) {
		v = first_look_buf[AT_ADJ + (i >> DPCD_ADJ_BYTE_SHIFT)];
		if ((i & 1u) != 0u)
			v = v >> DPCD_ADJ_HI_NIBBLE_SHIFT;
		swing = v & DPCD_LEVEL_MAX;
		pre = (uint8_t)(v >> DPCD_ADJ_PRE_SHIFT) & DPCD_LEVEL_MAX;
		if ((uint8_t)(swing + pre) > DPCD_LEVEL_MAX) /* 3 together at most */
			swing = DPCD_LEVEL_MAX - pre;
		v = swing | (uint8_t)(pre << DPCD_LANE_SET_PRE_SHIFT);
		if (swing == DPCD_LEVEL_MAX)
			v |= DPCD_MAX_SWING_REACHED;
		if (pre == DPCD_LEVEL_MAX)
			v |= DPCD_MAX_PREEMPH_REACHED;
		lk_level[i] = v;
	}
}

/* one status read into first_look_buf, kept for the record */
static uint8_t lk_status(void)
{
	uint8_t i;
	uint8_t r;

	first_look_wait(LK_STEP_MS);
	r = lk_aux(RQ_LINKSTAT);
	if (r == FL_OK) {
		for (i = 0u; i < DPCD_STATUS_LEN; i++)
			first_link_seen[i] = first_look_buf[i];
	}
	return r;
}

static uint8_t lk_has_cr(void)
{
	return (first_look_buf[AT_L01] & first_look_buf[AT_L23] & DPCD_LANE01_CLK_OK) ==
	       DPCD_LANE01_CLK_OK;
}

static uint8_t lk_has_eq(void)
{
	return first_look_buf[AT_L01] == DPCD_LANE01_DONE &&
	       first_look_buf[AT_L23] == DPCD_LANE23_DONE &&
	       (first_look_buf[AT_ALIGN] & DPCD_LANES_ALIGNED) != 0u;
}

/* one pattern until the panel is content: FL_* or @fail */
static uint8_t lk_loop(uint8_t tp1, uint8_t reads, uint8_t fail)
{
	uint8_t r;

	lk_pattern(tp1);
	r = lk_aux(tp1 != 0u ? RQ_W_TPS1 : RQ_W_TPS2);
	while (r == FL_OK) {
		r = lk_status();
		if (r != FL_OK)
			break;
		if (tp1 != 0u)
			lk_cr++;
		else
			lk_eq++;
		if (tp1 != 0u ? lk_has_cr() : lk_has_eq())
			break;
		if ((tp1 != 0u ? lk_cr : lk_eq) >= reads)
			return fail;
		if (tp1 == 0u && !lk_has_cr())
			return LK_NO_CR;
		lk_adjust();
		r = lk_aux(RQ_W_LEVELS);
	}
	return r;
}

static uint8_t lk_train(uint8_t a)
{
	uint8_t r;

	r = lk_aux(RQ_W_D0);
	first_look_wait(LK_D0_MS);
	if (r == FL_OK)
		r = lk_aux(a == LK_HBR ? RQ_W_HBR : RQ_W_RBR);
	if (r == FL_OK)
		r = lk_aux(RQ_W_LANES);
	if (r == FL_OK)
		r = lk_aux(RQ_W_FRAMING);
	if (r != FL_OK)
		return r;
	lk_setup();
	r = lk_aux(a == LK_RBR_SSC ? RQ_W_SPREAD : RQ_W_NOSPR);
	if (r != FL_OK)
		return r;
	if (a == LK_RBR_SSC)
		lk_spread();
	r = lk_loop(1u, LK_CR_READS, LK_NO_CR);
	if (r == FL_OK)
		r = lk_loop(0u, LK_EQ_READS, LK_NO_EQ);
	if (r == FL_OK) {
		r = lk_aux(RQ_W_NOTPS);
		if (r == FL_OK)
			r = lk_aux(RQ_W_ASSR);
	} else {
		(void)lk_aux(RQ_W_NOTPS);
	}
	return r;
}

/* ---- the records */
static void lk_found(void)
{
	first_look_buf[0] = reg_rd(EDPTX_PNSWAP_REG);
	first_look_buf[1] = reg_rd(EDPTX_LANESEL32_REG);
	first_look_buf[2] = reg_rd(EDPTX_LANESEL10_REG);
	first_look_buf[3] = reg_rd(EDPTX_BIST0_REG);
	first_look_buf[4] = reg_rd(EDPTX_SKEW32_REG);
	first_look_buf[5] = reg_rd(EDPTX_BIST1_REG);
	first_look_buf[6] = reg_rd(EDPTX_SCR_REG);
	first_look_buf[7] = reg_rd(EDPTX_BIAS_REG);
	first_look_buf[8] = reg_rd(EDPTX_CMU_N_REG);
	first_look_buf[9] = reg_rd(EDPTX_CMU_VCO_REG);
	first_look_buf[10] = reg_rd(EDPTX_CMU_LPF_REG);
	first_look_buf[11] = reg_rd(EDPTX_DBLCUR_REG);
	first_look_buf[12] = reg_rd(EDPTX_LANE_CUR0_REG);
	first_look_buf[13] = reg_rd(EDPTX_CMU_MODE_REG);
	first_look_buf[14] = reg_rd(EDPTX_SFIFO_CTRL_REG);
	first_look_buf[15] = reg_rd(EDPTX_MAC_CTRL_REG);
	first_core_rec(LK_T_FOUND, 0u, FL_OK, first_look_buf, FIRST_LOOK_LEN);
}

/* the link clock's ready bit with the watchdog off follows the clock */
static void lk_clock_rec(uint8_t a)
{
	uint16_t t = k_now16();
	uint16_t dt;

	first_look_buf[0] = reg_rd(EDPTX_CMU_WDOG_REG);
	do {
		k_checkin = 1;
		dt = k_now16() - t;
		first_look_buf[2] = reg_rd(EDPTX_CMU_WDOG_REG);
	} while ((first_look_buf[2] & EDPTX_CMU_WDOG_RDY_MASK) == 0u && dt < LK_CLOCK_MS);
	first_look_buf[1] = LO8(dt);
	first_look_buf[3] = reg_rd(EDPTX_CMU_N_REG);
	first_look_buf[4] = reg_rd(EDPTX_CMU_NF_REG);
	first_look_buf[5] = reg_rd(EDPTX_CMU_F_REG);
	first_look_buf[6] = reg_rd(EDPTX_PAD_PWR_REG);
	first_look_buf[7] = reg_rd(EDPTX_CMU_MODE_REG);
	first_look_buf[8] = reg_rd(EDPTX_SCR_REG);
	first_look_buf[9] = reg_rd(EDPTX_LANES_REG);
	first_core_rec(LK_T_CLOCK, a,
		       (first_look_buf[2] & EDPTX_CMU_WDOG_RDY_MASK) != 0u ? FL_OK : FL_SILENT,
		       first_look_buf, CLOCK_REC_N);
}

static void lk_train_rec(uint8_t a, uint8_t r)
{
	uint8_t i;

	first_link_seen[8] = lk_cr;
	first_link_seen[9] = lk_eq;
	for (i = 0u; i < DPCD_LANES_MAX; i++)
		first_link_seen[SEEN_LEVELS + i] = lk_level[i];
	first_link_seen[14] = lk_last;
	first_link_seen[15] = first_look_reply;
	first_core_rec(LK_T_TRAIN, a, r, first_link_seen, FIRST_LOOK_LEN);
}

uint8_t first_link_state(void)
{
	uint8_t i;
	uint8_t r = lk_status();

	if (r == FL_OK)
		r = lk_aux(RQ_ERRORS);
	for (i = 0u; i < DPCD_ERRORS_N; i++)
		first_link_seen[DPCD_STATUS_LEN + i] = first_look_buf[i];
	return r;
}

/* status, then the symbol errors of LK_HOLD_MS on the idle pattern */
static void lk_hold(uint8_t a)
{
	uint8_t r;

	(void)first_link_state(); /* the counts since the training started: cleared */
	first_look_wait(LK_HOLD_MS);
	r = first_link_state();
	first_core_rec(LK_T_HOLD, a, r, first_link_seen, FIRST_LOOK_LEN);
	r = lk_aux(RQ_CFG);
	first_core_rec(LK_T_CFG, a, r, first_look_buf, first_look_n);
}

/* the counter-check: with the lanes off the panel must say so */
static void lk_off_rec(uint8_t a)
{
	uint8_t r = lk_status();

	first_link_seen[8] = reg_rd(EDPTX_PAD_PWR_REG);
	first_link_seen[9] = reg_rd(EDPTX_CMU_MODE_REG);
	first_link_seen[10] = reg_rd(EDPTX_LANES_REG);
	first_link_seen[11] = reg_rd(EDPTX_PHYRST_REG);
	first_link_seen[12] = reg_rd(EDPTX_PAD_PDA_REG);
	first_link_seen[13] = reg_rd(EDPTX_PAD_PDB_REG);
	first_link_seen[14] = reg_rd(EDPTX_CMU_CTRL_REG);
	first_link_seen[15] = reg_rd(EDPTX_CMU_WDOG_REG);
	first_core_rec(LK_T_OFF, a, r, first_link_seen, FIRST_LOOK_LEN);
}

bool first_link(uint16_t hpd)
{
	uint8_t a;
	uint8_t i;
	uint8_t r;

	lk_found();
	while ((uint16_t)(k_now16() - hpd) <= LK_HPD_MS)
		k_checkin = 1;
	for (a = LK_FIRST; a < LK_N; a++) {
		for (i = 0u; i < DPCD_LANES_MAX; i++)
			lk_level[i] = 0u;
		for (i = 0u; i < FIRST_LOOK_LEN; i++)
			first_link_seen[i] = 0u;
		lk_cr = 0u;
		lk_eq = 0u;
		lk_clock(a);
		lk_phy();
		lk_clock_rec(a);
		r = lk_train(a);
		lk_train_rec(a, r);
		if (r == FL_OK) {
			lk_idle();
			first_look_wait(LK_SETTLE_MS);
			lk_hold(a);
#if FIRST_SHOW_IMAGE
			return true; /* the frames of the display side come next */
#else
			first_colour();
#endif
		}
		first_link_off();
		lk_off_rec(a);
	}
	return false;
}
