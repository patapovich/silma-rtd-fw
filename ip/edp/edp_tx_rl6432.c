// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * eDP transmitter of the RL6432: the verbs that ip/edp/edp_clk.c, edp_phy.c and edp_lt.c hold for
 * the RL6492 (their kernel-doc says what a verb does and who calls it). The values and the order
 * are those of the first images, which trained this board's panel (loader/first_link.c,
 *); step tables are used where the values are the same (seq/tables.tsv).
 * Values of the panel come from the panel profile. Main context only.
 *
 * Not on this chip, or never written on it: a function select for the main link pins, the ADC
 * bandgap as a source for the transmitter, the select bits of the internal clock (P00.22) and the
 * eFuse with a drive byte, whose page has no rows on purpose.
 */
#include "chip_fields.h"
#include "chip_seq.h"
#include "board.h"
#include "hal/reg.h"
#include "ip/edp/edp.h"
#include "ip/edp/edp_int.h"
#include "lib/panel.h"

/* the pad power bits of edptx_phy_check(): bias, port A, port B, CMU */
#define PAD_PWR_ALL_MASK                                             \
	(EDPTX_PAD_PWR_BIAS_EN_MASK | EDPTX_PAD_PWR_PORTA_PWR_MASK | \
	 EDPTX_PAD_PWR_PORTB_PWR_MASK | EDPTX_PAD_PWR_CMU_PWR_MASK)
#define PAD_PWR_ALL_ON                                                                        \
	(EDPTX_PAD_PWR_BIAS_EN_ON | EDPTX_PAD_PWR_PORTA_PWR_ON | EDPTX_PAD_PWR_PORTB_PWR_ON | \
	 EDPTX_PAD_PWR_CMU_PWR_ON)
#define CMU_MODE_ON_MASK (EDPTX_CMU_MODE_LDO_EN_MASK | EDPTX_CMU_MODE_DP_MODE_MASK)
#define CMU_MODE_ON      (EDPTX_CMU_MODE_LDO_EN_ON | EDPTX_CMU_MODE_DP_MODE_ON)
#define EDPCLK_MASK      (CLK_DCLK_GATE2_EDPCLK_MASK | CLK_DCLK_GATE2_EDPCLK2_MASK)

/* the profile's bytes lie in register order, cmu from the last register down */
#define WR_CMU(r) reg_wr(r##_REG, panel.cmu[(uint8_t)(EDPTX_CMU_F_REG - r##_REG)])
#define WR_SSC(r) reg_wr(r##_REG, panel.ssc_set[(uint8_t)(r##_REG - EDPTX_SSC_PERIOD_HI_REG)])

struct seq_ctx XDATA edptx_seq_ctx;

/* ---- clocks and pins */
uint8_t edp_gdiclk_xtal(void)
{
	uint8_t v = reg_rd(CLK_GDI_REG);

	reg_upd(CLK_GDI_REG, CLK_GDI_SEL_MASK, CLK_GDI_SEL_XTAL);
	return v;
}

/* the AUX channel counts its times with M2PLL / 13 */
void edp_gdiclk_select(void)
{
	reg_upd(CLK_GDI_REG, CLK_GDI_SEL_MASK | CLK_GDI_DIV_MASK,
		CLK_GDI_SEL_M2PLL | CLK_GDI_DIV_DIV_13);
}

/* both enables, as in the first images; edptx_clk_off() clears the first one */
void edptx_clk_on(void)
{
	reg_upd(CLK_DCLK_GATE2_REG, EDPCLK_MASK,
		CLK_DCLK_GATE2_EDPCLK_ON | CLK_DCLK_GATE2_EDPCLK2_ON);
}

/* no image has written the select bits of the internal clock: they stay as the reset leaves them */
void edp_sysclk_select(void)
{
}

void edp_sysclk_xtal(void)
{
}

void edp_adc_bandgap(void)
{
}

void edptx_pins_init(void)
{
	reg_wr(SYS_PIN83_FN_REG, SYS_PIN83_FN_FN_EDP_AUX_P);
	reg_wr(SYS_PINFN_PORT52_REG, SYS_PINFN_PORT52_FN_EDP_AUX_N);
	reg_wr(SYS_PINFN_PORT53_REG, SYS_PINFN_PORT53_FN_EDP_HPD);
}

/* ---- off */
void edptx_send_idle(void)
{
	reg_upd(EDPTX_ML_PAT_REG, EDPTX_ML_PAT_PAT_MASK | EDPTX_ML_PAT_CHG_MASK,
		EDPTX_ML_PAT_PAT_IDLE | EDPTX_ML_PAT_CHG_VSYNC);
}

void edptx_training_off(void)
{
	edptx_send_idle();
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_BIST_MODE_MASK, EDPTX_BIST1_BIST_MODE_OFF);
	reg_upd(EDPTX_BIST0_REG, EDPTX_BIST0_BIST_REPEAT_MASK, EDPTX_BIST0_BIST_REPEAT_OFF);
}

/* the order of the first images' off: pattern, clock spread, supplies, pull-downs, lanes */
void edptx_safe_off(void)
{
	edptx_training_off();
	(void)seq_play(seq_tx_off, &edptx_seq_ctx);
	reg_wr(EDPTX_LANES_REG, EDPTX_LANES_LANES_NONE);
	reg_upd(EDPTX_PHYRST_REG, EDPTX_PHYRST_RSTN_MASK, EDPTX_PHYRST_RSTN_RESET);
}

/* ---- link clock (CMU) */
void edptx_cmu_off(void)
{
	reg_upd(EDPTX_PAD_PWR_REG, EDPTX_PAD_PWR_CMU_PWR_MASK, EDPTX_PAD_PWR_CMU_PWR_OFF);
}

void edptx_cmu_start(void)
{
	/* never reuse a running CMU: off first */
	if ((reg_rd(EDPTX_PAD_PWR_REG) & EDPTX_PAD_PWR_CMU_PWR_MASK) != 0u)
		edptx_cmu_off();
	(void)seq_play(seq_tx_cmu_cfg, &edptx_seq_ctx);
	reg_upd(EDPTX_CMU_CTRL_REG, EDPTX_CMU_CTRL_WDOG_MASK, EDPTX_CMU_CTRL_WDOG_OFF);
	WR_CMU(EDPTX_CMU_F);
	WR_CMU(EDPTX_CMU_NF);
	WR_CMU(EDPTX_CMU_N);
	reg_upd(EDPTX_PAD_PWR_REG, EDPTX_PAD_PWR_CMU_PWR_MASK, EDPTX_PAD_PWR_CMU_PWR_ON);
}

/*
 * the watchdog stays off, as in the first images: the ready bit of edptx_cmu_status was
 * read without it
 */
void edp_cmu_wdt(uint8_t on)
{
	(void)on;
}

uint8_t edptx_cmu_status(void)
{
	return reg_rd(EDPTX_CMU_WDOG_REG);
}

/* ---- AUX and HPD */
void edptx_aux_hpd_init(void)
{
	/* eDP type before the first AUX request, as the first images of this board had it */
	reg_upd(EDPTX_OUT_TYPE_REG, EDPTX_OUT_TYPE_TYPE_MASK, EDPTX_OUT_TYPE_TYPE_EDP);
	reg_upd(EDPTX_AUX_EN_REG, EDPTX_AUX_EN_EN_MASK, EDPTX_AUX_EN_EN_OFF);
	/* the AUX PHY of this board: differential, no large termination */
	reg_wr(EDPTX_AUX_SWING_REG, EDPTX_AUX_SWING_BYTE_BOARD);
	reg_wr(EDPTX_AUX_RX_MODE_REG, EDPTX_AUX_RX_MODE_BYTE_BOARD);
	reg_wr(EDPTX_AUX_RX_TERM_N_REG, EDPTX_AUX_RX_TERM_N_BYTE_BOARD);
	reg_wr(EDPTX_AUX_TX_TERM_REG, EDPTX_AUX_TX_TERM_BYTE_BOARD);
	reg_wr(EDPTX_AUX_TIMEOUT_REG, EDPTX_AUX_TIMEOUT_TO_REPLY);
	reg_upd(EDPTX_AUX_RETRY_N_REG, EDPTX_AUX_RETRY_N_NUM_MASK, EDPTX_AUX_RETRY_N_NUM_RETRY_10);
	reg_upd(EDPTX_AUX_RX_ERR_CTRL_REG, EDPTX_AUX_RX_ERR_CTRL_SYNCEND_MASK,
		EDPTX_AUX_RX_ERR_CTRL_SYNCEND_MASK);
	/* the firmware makes each request; the start bit stays as it is */
	reg_upd(EDPTX_AUX_TRAN_REG,
		EDPTX_AUX_TRAN_ADDRONLY_MASK | EDPTX_AUX_TRAN_ALPM_MASK |
			EDPTX_AUX_TRAN_FWMODE_MASK,
		EDPTX_AUX_TRAN_ADDRONLY_OFF | EDPTX_AUX_TRAN_ALPM_OFF | EDPTX_AUX_TRAN_FWMODE_ON);
	(void)seq_play(seq_aux_hpd, &edptx_seq_ctx); /* AUX and HPD detection on */
	reg_wr(EDPTX_HPD_EVENT_REG, EDPTX_HPD_EVENT_IRQ_CLEAR_ALL);
	(void)seq_play(seq_hpd_on, &edptx_seq_ctx); /* no HPD interrupt, FIFO, arbiter */
}

void edptx_aux_opts(void)
{
	(void)seq_play(seq_aux_end, &edptx_seq_ctx);
}

/* no drive byte: an empty one makes the panel service take the level of the profile */
uint8_t edptx_efuse_read(void)
{
	return E_OK;
}

uint8_t edptx_efuse_byte(void)
{
	return 0u;
}

uint8_t edptx_hpd(void)
{
	return ((reg_rd(EDPTX_HPD_CTRL_REG) & EDPTX_HPD_CTRL_LEVEL_MASK) != 0u) ? 1u : 0u;
}

uint8_t edptx_hpd_ctrl(void)
{
	return reg_rd(EDPTX_HPD_CTRL_REG);
}

void edptx_hpd_record_clear(void)
{
	reg_wr(EDPTX_HPD_EVENT_REG, EDPTX_HPD_EVENT_IRQ_CLEAR_ALL);
	reg_wr(EDPTX_AUX_PHYINT_REG, EDPTX_AUX_PHYINT_EN_OFF | EDPTX_AUX_PHYINT_TOGGLE_CLEAR);
	reg_wr(EDPTX_AUX_RXERR_REG, EDPTX_AUX_RXERR_SE_OFF | EDPTX_AUX_RXERR_FLAGS_CLEAR_ALL);
}

void edptx_hpd_record_read(uint8_t XDATA *out4)
{
	out4[0] = reg_rd(EDPTX_HPD_EVENT_REG);
	out4[1] = reg_rd(EDPTX_HPD_LONG_HI_REG);
	out4[2] = reg_rd(EDPTX_HPD_LONG_LO_REG);
	out4[3] = reg_rd(EDPTX_AUX_PHYINT_REG);
}

/* ---- PHY on, in the order of the first images */
void edptx_phy_on(void)
{
	reg_upd(EDPTX_OUT_TYPE_REG, EDPTX_OUT_TYPE_TYPE_MASK, EDPTX_OUT_TYPE_TYPE_EDP);
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_SEED_MASK | EDPTX_BIST1_IF8_MASK,
		EDPTX_BIST1_SEED_MASK | EDPTX_BIST1_IF8_MASK);
	reg_upd(EDPTX_SCR_REG,
		EDPTX_SCR_SCR_MODE_MASK | EDPTX_SCR_EDP_MODE_MASK | EDPTX_SCR_CLK_INV_MASK,
		EDPTX_SCR_SCR_MODE_DP | EDPTX_SCR_EDP_MODE_ON | EDPTX_SCR_CLK_INV_OFF);
	reg_upd(EDPTX_VCM_REG, EDPTX_VCM_VCM_MASK, EDPTX_VCM_VCM_V_1V0);
	reg_upd(EDPTX_BIAS_REG, EDPTX_BIAS_ISEL_MASK, EDPTX_BIAS_ISEL_BOARD);
	reg_upd(EDPTX_PAD_PDA_REG, EDPTX_PAD_PDA_PD_WEAK_MASK, EDPTX_PAD_PDA_PD_WEAK_OFF);
	reg_upd(EDPTX_PAD_PDB_REG, EDPTX_PAD_PDB_PD_MASK, EDPTX_PAD_PDB_PD_OFF);
	/* the CMU is on already */
	reg_upd(EDPTX_PAD_PWR_REG,
		EDPTX_PAD_PWR_BIAS_EN_MASK | EDPTX_PAD_PWR_PORTA_PWR_MASK |
			EDPTX_PAD_PWR_PORTB_PWR_MASK,
		EDPTX_PAD_PWR_BIAS_EN_ON | EDPTX_PAD_PWR_PORTA_PWR_ON | EDPTX_PAD_PWR_PORTB_PWR_ON);
	reg_upd(EDPTX_CMU_MODE_REG, EDPTX_CMU_MODE_LDO_EN_MASK, EDPTX_CMU_MODE_LDO_EN_ON);
	edptx_clk_on();
	reg_upd(EDPTX_PHYRST_REG, EDPTX_PHYRST_RSTN_MASK, EDPTX_PHYRST_RSTN_RUN);
	reg_wr(EDPTX_LANES_REG, EDPTX_LANES_LANES_ALL);
	reg_upd(EDPTX_Z0_TOP_REG, EDPTX_Z0_TOP_Z0_MASK, EDPTX_Z0_TOP_Z0_ALL);
	reg_wr(EDPTX_Z0A_REG, EDPTX_Z0A_Z0_TERM_NOMINAL);
	reg_wr(EDPTX_Z0B_REG, EDPTX_Z0B_Z0_TERM_NOMINAL);
	reg_wr(EDPTX_DBLCUR_REG, EDPTX_DBLCUR_BYTE_ALL_2X);
	reg_upd(EDPTX_BIST0_REG, EDPTX_BIST0_LANE0_SKEW_MASK | EDPTX_BIST0_LANE1_SKEW_MASK,
		EDPTX_BIST0_LANE0_SKEW_NONE | EDPTX_BIST0_LANE1_SKEW_BOARD);
	reg_upd(EDPTX_SKEW32_REG, EDPTX_SKEW32_LANE2_SKEW_MASK | EDPTX_SKEW32_LANE3_SKEW_MASK,
		EDPTX_SKEW32_LANE2_SKEW_STAGES4 | EDPTX_SKEW32_LANE3_SKEW_STAGES6);
}

uint8_t edptx_phy_check(void)
{
	uint8_t bad = 0u;

	if ((reg_rd(EDPTX_OUT_TYPE_REG) & EDPTX_OUT_TYPE_TYPE_MASK) != EDPTX_OUT_TYPE_TYPE_EDP)
		bad |= EDPTX_PHY_BAD_TYPE;
	if ((reg_rd(EDPTX_PAD_PWR_REG) & PAD_PWR_ALL_MASK) != PAD_PWR_ALL_ON)
		bad |= EDPTX_PHY_BAD_PWR;
	if ((reg_rd(EDPTX_CMU_MODE_REG) & CMU_MODE_ON_MASK) != CMU_MODE_ON)
		bad |= EDPTX_PHY_BAD_CMU;
	if ((reg_rd(CLK_DCLK_GATE2_REG) & EDPCLK_MASK) != EDPCLK_MASK)
		bad |= EDPTX_PHY_BAD_CLK;
	if ((reg_rd(EDPTX_PHYRST_REG) & EDPTX_PHYRST_RSTN_MASK) == 0u)
		bad |= EDPTX_PHY_BAD_RST;
	if ((reg_rd(EDPTX_LANES_REG) & EDPTX_LANES_LANES_MASK) != EDPTX_LANES_LANES_ALL)
		bad |= EDPTX_PHY_BAD_LANES;
	if (reg_rd(EDPTX_DBLCUR_REG) != EDPTX_DBLCUR_BYTE_ALL_2X)
		bad |= EDPTX_PHY_BAD_DBLCUR;
	if (reg_rd(EDPTX_Z0A_REG) != EDPTX_Z0A_Z0_TERM_NOMINAL ||
	    reg_rd(EDPTX_Z0B_REG) != EDPTX_Z0B_Z0_TERM_NOMINAL)
		bad |= EDPTX_PHY_BAD_Z0;
	return bad;
}

/* ---- link training, transmitter side */
void edptx_set_link(bool enhanced_framing)
{
	reg_upd(EDPTX_SCR_REG, EDPTX_SCR_ENH_MODE_MASK, EDPTX_SCR_ENH_MODE_OFF);
	/* no SR in place of BS while training patterns run; a retraining finds it on */
	reg_upd(EDPTX_PHYCTL_REG, EDPTX_PHYCTL_SRBS_MASK, EDPTX_PHYCTL_SRBS_OFF);
	reg_upd(EDPTX_MAC_CTRL_REG, EDPTX_MAC_CTRL_ENH_FRAME_MASK,
		enhanced_framing ? EDPTX_MAC_CTRL_ENH_FRAME_ON : EDPTX_MAC_CTRL_ENH_FRAME_OFF);
	/* wiring of the board: P/N swap, the chip's lane behind each lane of the panel */
	reg_upd(EDPTX_PNSWAP_REG, EDPTX_PNSWAP_SWAP_MASK, BOARD_EDP_PNSWAP);
	reg_wr(EDPTX_LANESEL32_REG, BOARD_EDP_LANESEL32);
	reg_wr(EDPTX_LANESEL10_REG, BOARD_EDP_LANESEL10);
	reg_wr(EDPTX_SFIFO_ORDER_REG, EDPTX_SFIFO_ORDER_ORDER_BOARD);
}

/* @drive: lane currents, the same byte for both ports; no register is shared by the lanes here */
void edptx_set_drive(uint8_t drive, uint8_t preemph)
{
	reg_upd(EDPTX_PRE_L3_REG, EDPTX_PRE_L3_PRE_MASK, preemph);
	reg_upd(EDPTX_PRE_L2_REG, EDPTX_PRE_L2_PRE_MASK, preemph);
	reg_upd(EDPTX_PRE_L1_REG, EDPTX_PRE_L1_PRE_MASK, preemph);
	reg_upd(EDPTX_PRE_L0_REG, EDPTX_PRE_L0_PRE_MASK, preemph);
	reg_wr(EDPTX_LANE_CUR0_REG, drive);
	reg_wr(EDPTX_LANE_CUR1_REG, drive);
}

void edptx_training_begin(void) BANKED
{
	(void)seq_play(seq_lt_bist, &edptx_seq_ctx);
}

static void tx_bist_train(void)
{
	reg_upd(EDPTX_BIST0_REG, EDPTX_BIST0_BIST_REPEAT_MASK | EDPTX_BIST0_TRAIN_PAT_MASK,
		EDPTX_BIST0_BIST_REPEAT_ON | EDPTX_BIST0_TRAIN_PAT_TRAIN);
}

void edptx_send_tps1(bool ssc)
{
	if (!ssc) {
		reg_upd(EDPTX_CMU_CTRL_REG, EDPTX_CMU_CTRL_SSC_EN_MASK, EDPTX_CMU_CTRL_SSC_EN_OFF);
	} else if ((reg_rd(EDPTX_CMU_CTRL_REG) & EDPTX_CMU_CTRL_SSC_EN_MASK) == 0u) {
		/* period and step while the spread is off; a retraining keeps the spread */
		WR_SSC(EDPTX_SSC_PERIOD_HI);
		WR_SSC(EDPTX_SSC_PERIOD_LO);
		WR_SSC(EDPTX_SSC_STEP_HI);
		WR_SSC(EDPTX_SSC_STEP_LO);
		reg_upd(EDPTX_CMU_CTRL_REG, EDPTX_CMU_CTRL_SPREAD_MASK | EDPTX_CMU_CTRL_SSC_EN_MASK,
			EDPTX_CMU_CTRL_SPREAD_DOWN | EDPTX_CMU_CTRL_SSC_EN_ON);
	}
	tx_bist_train();
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_TP_SEL_MASK, EDPTX_BIST1_TP_SEL_TP1);
}

void edptx_send_tps2(void)
{
	tx_bist_train();
	reg_upd(EDPTX_SCR_REG, EDPTX_SCR_SCR_DIS_MASK, EDPTX_SCR_SCR_DIS_YES);
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_TP_SEL_MASK, EDPTX_BIST1_TP_SEL_TP2);
}

void edptx_scrambler_on(bool assr)
{
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_SEED_MASK,
		assr ? EDPTX_BIST1_SEED_SEED_FFFE : EDPTX_BIST1_SEED_SEED_FFFF);
	reg_upd(EDPTX_SCR_REG, EDPTX_SCR_SCR_DIS_MASK, EDPTX_SCR_SCR_DIS_NO);
	reg_upd(EDPTX_PHYCTL_REG, EDPTX_PHYCTL_SRBS_MASK, EDPTX_PHYCTL_SRBS_ON);
}
