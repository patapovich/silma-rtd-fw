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

/* details of a record 3A next to FL_* */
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
#define LK_CLOCK_MS  20u  /* the link clock has this long */
#define LK_STEP_MS   1u   /* spec/edp/link_training.md steps 4, 5: >= 400 us */
#define LK_CR_READS  10u  /* spec/edp/link_training.md step 4 */
#define LK_EQ_READS  6u   /* spec/edp/link_training.md step 5 */
#define LK_SETTLE_MS 5u   /* spec/edp/link_training.md step 7 */
#define LK_HOLD_MS   200u /* idle pattern, errors counted over 1.3e8 symbols */

/* link clock: N.F of 1.62 and 2.7 Gb/s from the crystal (spec/edp/edp_phy.md) */
#define CMU_RBR_F  0x27u
#define CMU_RBR_NF 0x49u
#define CMU_RBR_N  0x83u
#define CMU_HBR_F  0x97u /* seq/dptx_cmu.tsv steps 14-16 */
#define CMU_HBR_NF 0xA4u /* seq/dptx_cmu.tsv steps 14-16 */
#define CMU_HBR_N  0x85u /* seq/dptx_cmu.tsv steps 14-16 */
/* the spread the factory firmware sets for 1.62 Gb/s: period 448, step 10 */
#define SSC_TBASE_HI_V 0x01u
#define SSC_TBASE_LO_V 0xC0u
#define SSC_STEP_HI_V  0x00u
#define SSC_STEP_LO_V  0x0Au
/* transmitter (seq/panel_on.tsv steps 6-22 where the value is the same) */
#define VCM_V        0x02u /* common mode 1.0 V */
#define ISEL_V       0x0Fu
#define CURRENT_V    0x22u /* lane currents, both lanes of a port */
#define PRE_V        0x00u /* no pre-emphasis */
#define Z0_SEL_V     0x0Fu
#define SKEW1_V      0x02u /* lane 1 */
#define SKEW23_V     0x98u /* lanes 2 and 3 */
#define PDB_WEAK_V   0x80u /* spec/chip/rl6432/regs.tsv P55.36: reset value, weak */
#define BIST_TRAIN_V 0x04u /* seq/link_training.tsv step 21 */
#define KVCO_V       0x04u /* seq/dptx_cmu.tsv step 8 */
#define PI_V         0x03u /* seq/dptx_cmu.tsv step 11 */
#define LOOP_V       0xFEu /* seq/dptx_cmu.tsv steps 9, 13 */
/* wiring of this board: lanes 3 / 2 from 2 / 3, 1 / 0 from 0 / 1, P / N as is
 */
#define LANES32_V 0x23u
#define LANES10_V 0x01u

/* bits of DPCD 202-204 */
#define DP_CR_BOTH 0x11u /* clock recovery of the two lanes of a byte */
#define DP_EQ_BOTH 0x77u /* with equalisation and symbol lock */
#define DP_ALIGN   0x01u
#define DP_LANES   4u
#define DP_LEVEL   3u /* a level has two bits, 3 is the highest */

/* places in first_look_buf after a read from DPCD 200 */
#define AT_L01   2u
#define AT_L23   3u
#define AT_ALIGN 4u
#define AT_ADJ   6u

uint8_t XDATA first_link_seen[FIRST_LOOK_LEN];
static uint8_t XDATA lk_level[DP_LANES]; /* DPCD 103-106 as last sent */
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
		reg_wr(EDPTX_AUX_ADDR_M_REG, 0x01u); /* 0x100 */
	else
		reg_wr(EDPTX_AUX_ADDR_M_REG, 0x02u); /* 0x200, 0x210 */
	if (rq == RQ_ERRORS)
		reg_wr(EDPTX_AUX_ADDR_L_REG, 0x10u);
	else
		reg_wr(EDPTX_AUX_ADDR_L_REG, 0x00u);
	reg_wr(EDPTX_AUX_LEN_REG, FIRST_LOOK_LEN - 1u);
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
		reg_wr(EDPTX_AUX_ADDR_M_REG, 0x06u); /* DPCD 600: D0 */
		reg_wr(EDPTX_AUX_ADDR_L_REG, 0x00u);
		reg_wr(EDPTX_AUX_LEN_REG, 0u);
		reg_wr(EDPTX_AUX_WDATA_REG, 0x01u);
		return;
	}
	reg_wr(EDPTX_AUX_ADDR_M_REG, 0x01u);
	if (rq == RQ_W_TPS1 || rq == RQ_W_TPS2) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, 0x02u); /* DPCD 102-106: pattern, levels */
		reg_wr(EDPTX_AUX_LEN_REG, DP_LANES);
		if (rq == RQ_W_TPS1)
			reg_wr(EDPTX_AUX_WDATA_REG, 0x21u); /* pattern 1, no scrambling */
		else
			reg_wr(EDPTX_AUX_WDATA_REG, 0x22u); /* pattern 2, no scrambling */
		lk_levels();
		return;
	}
	if (rq == RQ_W_LEVELS) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, 0x03u); /* DPCD 103-106 */
		reg_wr(EDPTX_AUX_LEN_REG, DP_LANES - 1u);
		lk_levels();
		return;
	}
	reg_wr(EDPTX_AUX_LEN_REG, 0u);
	if (rq == RQ_W_RBR || rq == RQ_W_HBR) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, 0x00u); /* DPCD 100: link rate */
		if (rq == RQ_W_RBR)
			reg_wr(EDPTX_AUX_WDATA_REG, 0x06u);
		else
			reg_wr(EDPTX_AUX_WDATA_REG, 0x0Au);
	} else if (rq == RQ_W_LANES) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, 0x01u); /* DPCD 101: lanes; framing comes from 10A */
		reg_wr(EDPTX_AUX_WDATA_REG, DP_LANES);
	} else if (rq == RQ_W_SPREAD || rq == RQ_W_NOSPR) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, 0x07u); /* DPCD 107: down-spread */
		if (rq == RQ_W_SPREAD)
			reg_wr(EDPTX_AUX_WDATA_REG, 0x10u);
		else
			reg_wr(EDPTX_AUX_WDATA_REG, 0x00u);
	} else if (rq == RQ_W_NOTPS) {
		reg_wr(EDPTX_AUX_ADDR_L_REG, 0x02u); /* DPCD 102: no pattern */
		reg_wr(EDPTX_AUX_WDATA_REG, 0x00u);
	} else {
		reg_wr(EDPTX_AUX_ADDR_L_REG, 0x0Au); /* DPCD 10A: framing change, seed */
		if (rq == RQ_W_FRAMING)
			reg_wr(EDPTX_AUX_WDATA_REG, 0x02u);
		else
			reg_wr(EDPTX_AUX_WDATA_REG, 0x03u);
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
	reg_upd(EDPTX_PAD_PDB_REG, EDPTX_PAD_PDB_PD_MASK, PDB_WEAK_V);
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
	reg_upd(EDPTX_CMU_VCO_REG, EDPTX_CMU_VCO_KVCO_MASK, KVCO_V);
	reg_upd(EDPTX_CMU_BAND_REG, EDPTX_CMU_BAND_R2_MASK, REG_FIELDS_ON);
	reg_upd(EDPTX_CMU_PI_REG, EDPTX_CMU_PI_PI_MASK, PI_V);
	reg_upd(EDPTX_CMU_DUTY_REG, EDPTX_CMU_DUTY_OUT_RANGE_MASK, REG_FIELDS_OFF);
	reg_wr(EDPTX_CMU_LPF_REG, LOOP_V);
	if (a == LK_HBR) {
		reg_wr(EDPTX_CMU_F_REG, CMU_HBR_F);
		reg_wr(EDPTX_CMU_NF_REG, CMU_HBR_NF);
		reg_wr(EDPTX_CMU_N_REG, CMU_HBR_N);
	} else {
		reg_wr(EDPTX_CMU_F_REG, CMU_RBR_F);
		reg_wr(EDPTX_CMU_NF_REG, CMU_RBR_NF);
		reg_wr(EDPTX_CMU_N_REG, CMU_RBR_N);
	}
	reg_upd(EDPTX_PAD_PWR_REG, EDPTX_PAD_PWR_CMU_PWR_MASK, EDPTX_PAD_PWR_CMU_PWR_ON);
	first_look_wait(2u);
}

/* the transmitter on, in the factory firmware's order (seq/panel_on.tsv) */
static void lk_phy(void)
{
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_SEED_MASK | EDPTX_BIST1_IF8_MASK, REG_FIELDS_ON);
	reg_upd(EDPTX_SCR_REG,
		EDPTX_SCR_SCR_MODE_MASK | EDPTX_SCR_EDP_MODE_MASK | EDPTX_SCR_CLK_INV_MASK,
		EDPTX_SCR_SCR_MODE_DP | EDPTX_SCR_EDP_MODE_ON | EDPTX_SCR_CLK_INV_OFF);
	reg_upd(EDPTX_VCM_REG, EDPTX_VCM_VCM_MASK, VCM_V);
	reg_upd(EDPTX_BIAS_REG, EDPTX_BIAS_ISEL_MASK, ISEL_V);
	reg_upd(EDPTX_PAD_PDA_REG, EDPTX_PAD_PDA_PD_WEAK_MASK, EDPTX_PAD_PDA_PD_WEAK_OFF);
	reg_upd(EDPTX_PAD_PDB_REG, EDPTX_PAD_PDB_PD_MASK, EDPTX_PAD_PDB_PD_OFF);
	reg_upd(EDPTX_PAD_PWR_REG,
		EDPTX_PAD_PWR_BIAS_EN_MASK | EDPTX_PAD_PWR_PORTA_PWR_MASK |
			EDPTX_PAD_PWR_PORTB_PWR_MASK,
		EDPTX_PAD_PWR_BIAS_EN_ON | EDPTX_PAD_PWR_PORTA_PWR_ON | EDPTX_PAD_PWR_PORTB_PWR_ON);
	reg_upd(EDPTX_CMU_MODE_REG, EDPTX_CMU_MODE_LDO_EN_MASK, EDPTX_CMU_MODE_LDO_EN_ON);
	reg_upd(EDPTX_PHYRST_REG, EDPTX_PHYRST_RSTN_MASK, EDPTX_PHYRST_RSTN_RUN);
	reg_wr(EDPTX_LANES_REG, EDPTX_LANES_LANES_ALL);
	reg_upd(EDPTX_Z0_TOP_REG, EDPTX_Z0_TOP_Z0_MASK, Z0_SEL_V);
	reg_wr(EDPTX_Z0A_REG, EDPTX_Z0A_Z0_TERM_NOMINAL);
	reg_wr(EDPTX_Z0B_REG, EDPTX_Z0B_Z0_TERM_NOMINAL);
	reg_upd(EDPTX_BIST0_REG, EDPTX_BIST0_LANE0_SKEW_MASK | EDPTX_BIST0_LANE1_SKEW_MASK,
		SKEW1_V);
	reg_upd(EDPTX_SKEW32_REG, EDPTX_SKEW32_LANE2_SKEW_MASK | EDPTX_SKEW32_LANE3_SKEW_MASK,
		SKEW23_V);
	first_look_wait(LK_PHY_MS);
}

/* lanes, levels, patterns (seq/link_training.tsv steps 10-26) */
static void lk_setup(void)
{
	reg_upd(EDPTX_SCR_REG, EDPTX_SCR_ENH_MODE_MASK, EDPTX_SCR_ENH_MODE_OFF);
	reg_upd(EDPTX_PNSWAP_REG, EDPTX_PNSWAP_SWAP_MASK, REG_FIELDS_OFF);
	reg_wr(EDPTX_LANESEL32_REG, LANES32_V);
	reg_wr(EDPTX_LANESEL10_REG, LANES10_V);
	reg_wr(EDPTX_SFIFO_ORDER_REG, EDPTX_SFIFO_ORDER_ORDER_BOARD);
	reg_upd(EDPTX_PRE_L3_REG, EDPTX_PRE_L3_PRE_MASK, PRE_V);
	reg_upd(EDPTX_PRE_L2_REG, EDPTX_PRE_L2_PRE_MASK, PRE_V);
	reg_upd(EDPTX_PRE_L1_REG, EDPTX_PRE_L1_PRE_MASK, PRE_V);
	reg_upd(EDPTX_PRE_L0_REG, EDPTX_PRE_L0_PRE_MASK, PRE_V);
	reg_wr(EDPTX_LANE_CUR0_REG, CURRENT_V);
	reg_wr(EDPTX_LANE_CUR1_REG, CURRENT_V);
	reg_wr(EDPTX_DBLCUR_REG, EDPTX_DBLCUR_BYTE_ALL_2X);
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_BIST_MODE_MASK, BIST_TRAIN_V);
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
	reg_wr(EDPTX_SSC_PERIOD_HI_REG, SSC_TBASE_HI_V);
	reg_wr(EDPTX_SSC_PERIOD_LO_REG, SSC_TBASE_LO_V);
	reg_wr(EDPTX_SSC_STEP_HI_REG, SSC_STEP_HI_V);
	reg_wr(EDPTX_SSC_STEP_LO_REG, SSC_STEP_LO_V);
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

	for (i = 0u; i < DP_LANES; i++) {
		v = first_look_buf[AT_ADJ + (i >> 1)];
		if ((i & 1u) != 0u)
			v >>= 4;
		swing = v & DP_LEVEL;
		pre = (uint8_t)(v >> 2) & DP_LEVEL;
		if ((uint8_t)(swing + pre) > DP_LEVEL) /* 3 together at most */
			swing = DP_LEVEL - pre;
		v = swing | (uint8_t)(pre << 3);
		if (swing == DP_LEVEL)
			v |= 0x04u; /* the highest swing */
		if (pre == DP_LEVEL)
			v |= 0x20u; /* the highest pre-emphasis */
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
		for (i = 0u; i < 8u; i++) /* 200-207 */
			first_link_seen[i] = first_look_buf[i];
	}
	return r;
}

static uint8_t lk_has_cr(void)
{
	return (first_look_buf[AT_L01] & first_look_buf[AT_L23] & DP_CR_BOTH) == DP_CR_BOTH;
}

static uint8_t lk_has_eq(void)
{
	return first_look_buf[AT_L01] == DP_EQ_BOTH && first_look_buf[AT_L23] == DP_EQ_BOTH &&
	       (first_look_buf[AT_ALIGN] & DP_ALIGN) != 0u;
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
	first_core_rec(LK_T_FOUND, 0u, FL_OK, first_look_buf, 16u);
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
		       first_look_buf, 10u);
}

static void lk_train_rec(uint8_t a, uint8_t r)
{
	uint8_t i;

	first_link_seen[8] = lk_cr;
	first_link_seen[9] = lk_eq;
	for (i = 0u; i < DP_LANES; i++)
		first_link_seen[10u + i] = lk_level[i];
	first_link_seen[14] = lk_last;
	first_link_seen[15] = first_look_reply;
	first_core_rec(LK_T_TRAIN, a, r, first_link_seen, 16u);
}

uint8_t first_link_state(void)
{
	uint8_t i;
	uint8_t r = lk_status();

	if (r == FL_OK)
		r = lk_aux(RQ_ERRORS);
	for (i = 0u; i < 8u; i++) /* 210-217 */
		first_link_seen[8u + i] = first_look_buf[i];
	return r;
}

/* status, then the symbol errors of LK_HOLD_MS on the idle pattern */
static void lk_hold(uint8_t a)
{
	uint8_t r;

	(void)first_link_state(); /* the counts since the training started: cleared */
	first_look_wait(LK_HOLD_MS);
	r = first_link_state();
	first_core_rec(LK_T_HOLD, a, r, first_link_seen, 16u);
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
	first_core_rec(LK_T_OFF, a, r, first_link_seen, 16u);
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
		for (i = 0u; i < DP_LANES; i++)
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
