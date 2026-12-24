// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The PHY lock of the input look (spec/first.md "The input look"): receiver PHY of page 7A set up
 * for a TMDS clock of 37.5 to 75 MHz in the order of the board's factory firmware, then
 * the clock of every lane counted against the clock lane. One bit rate band, no interrupt, no
 * picture path.
 */
#include "board.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "loader/first_input.h"

/* spec/first.md "The input look", the band 37.5 to 75 MHz */
#define RP_FLD_REF_DIV 0x31u
#define RP_FLD_CDR_DIV 0x8Fu
#define RP_CMU_DIVN    0x24u
#define RP_RATE_DIV    3u
#define RP_RATE_SEL    3u
#define RP_KP          0x20u /* the gain 8, two fraction bits */

/* the loops of a lane that adapt while the lock is made, and after it */
#define RP_ADAPT_LOCK 0x43u
#define RP_ADAPT_RUN  0x03u

/* lane control: timer and gain step on, run length check off; clock edge and limit as found */
#define RP_CTRL_M (0xFFu ^ (RXPHY_DFE_L0_CTRL_CLK_INV_MASK | RXPHY_DFE_L0_CTRL_RUN_LIMIT_MASK))
#define RP_CTRL_V 0x60u

#define RP_LOAD_ALL 0xFFu
#define RP_SWAPS                                                   \
	(reg_fval(HDMIRX_INPUT_CTRL_SWAP_BR, BOARD_HDMI_SWAP_BR) | \
	 reg_fval(HDMIRX_INPUT_CTRL_SWAP_PN, BOARD_HDMI_SWAP_PN))

/* waits less; whole ticks */
#define RP_OFSCAL_MS 2u
#define RP_VCO_MS    3u
#define RP_CMU_MS    2u
#define RP_ADAPT_MS  3u
#define RP_SETTLE_MS 20u /* from the last write to the first look */

/* spec/seq/rx_mac_verify.tsv: tries of the lane counter; one takes some 14 us */
#define RP_COUNT_TRIES 20u
#define RP_COUNT_BAD   0xFFFFu
/* a free-running lane is hundreds of counts off */
#define RP_COUNT_SLACK 2u

/* one register of each of the three data lanes */
#define RP_LANES(R, v)                       \
	do {                                 \
		reg_wr(RXPHY_DFE_L0_##R, v); \
		reg_wr(RXPHY_DFE_L1_##R, v); \
		reg_wr(RXPHY_DFE_L2_##R, v); \
	} while (0)

/* what does not depend on the bit rate */
static void rp_common(void)
{
	reg_fwr(RXPHY_CMU_TEST_TEST_HIZ, 0u);
	reg_fwr(RXPHY_OFS_RANGE_RANGE, 3u);
	reg_fwr(RXPHY_CMU_WDG_EN, 0u);
	reg_fwr(RXPHY_FLD_CTRL1_ADAPT_TIME, 2u);
	reg_fwr(RXPHY_OFS_L3_ADJ_HYBRID, 0u);
	reg_fwr(RXPHY_CMU_CTRL_CK_BUF_SEL, 0u);
	reg_upd(RXPHY_OFSCAL_REG,
		RXPHY_OFSCAL_BACK_EN_MASK | RXPHY_OFSCAL_EN_MASK | RXPHY_OFSCAL_AUTO_MASK,
		RXPHY_OFSCAL_BACK_EN_MASK);
	reg_fwr_name(RXPHY_LANE_RESET_RST_N, RXPHY_LANE_RESET_RST_N_ALL_ON);
	reg_fwr(RXPHY_READY_CLK_CLK_READY_MANUAL, 1u);
	reg_fwr(RXPHY_READY_EQ_MANUAL, 1u);
	reg_fwr(RXPHY_READY_DATA_MANUAL, 1u);
}

/* CMU off, lanes on one after the other, loop and dividers of the band */
static void rp_rate(void)
{
	reg_fwr(RXPHY_OFS_L2_ANALOG_CDR_L32, 0u);
	reg_fwr(RXPHY_CMU_CTRL_LANE2_REF, 1u);
	reg_upd(RXPHY_CMU_CTRL_REG, RXPHY_CMU_CTRL_SPARE6_MASK | RXPHY_CMU_CTRL_REF_SEL_MASK, 0u);
	reg_fwr(RXPHY_CMU_CTRL_ON, 0u);
	reg_wr(RXPHY_LANE_EN_REG, 0xF0u);
	reg_wr(RXPHY_LANE_EN_REG, 0xF1u);
	reg_wr(RXPHY_LANE_EN_REG, 0xF3u);
	reg_wr(RXPHY_LANE_EN_REG, 0xF7u);
	reg_fwr(RXPHY_FLD_VCO_KVCO, 1u);
	reg_fwr(RXPHY_FLD_CTRL1_PULSE_DIV3, 1u);
	reg_fwr(RXPHY_ANALOG_SPARE_FLD_REF_ALT, 0u);
	reg_upd(RXPHY_CMU_CP_REG,
		RXPHY_CMU_CP_CP_SEL_MASK | RXPHY_CMU_CP_LARGE_R_MASK | RXPHY_CMU_CP_RS_SEL_MASK,
		reg_fval(RXPHY_CMU_CP_CP_SEL, 2u) | reg_fval(RXPHY_CMU_CP_LARGE_R, 1u) |
			reg_fval(RXPHY_CMU_CP_RS_SEL, 6u));
	reg_fwr(RXPHY_CDR_LOOP_CP_CURRENT, 0x0Cu);
	/* gains of the digital clock recovery */
	reg_upd(RXPHY_KD_KI_L3_REG,
		RXPHY_KD_KI_L3_KD_L0_MASK | RXPHY_KD_KI_L3_KD_L1_MASK | RXPHY_KD_KI_L3_KD_L2_MASK |
			RXPHY_KD_KI_L3_KD_L3_MASK,
		0u);
	reg_fwr(RXPHY_KI_L0_KI, 0u);
	reg_fwr(RXPHY_KI_L1_KI, 0u);
	reg_fwr(RXPHY_KI_L2_KI, 0u);
	reg_wr(RXPHY_KP_L0_REG, RP_KP);
	reg_wr(RXPHY_KP_L1_REG, RP_KP);
	reg_wr(RXPHY_KP_L2_REG, RP_KP);
	/* the band */
	reg_upd(RXPHY_FLD_CTRL1_REG,
		RXPHY_FLD_CTRL1_REF_DIV_HI_MASK | RXPHY_FLD_CTRL1_CDR_DIV_HI_MASK,
		RXPHY_FLD_CTRL1_CDR_DIV_HI_MASK);
	reg_wr(RXPHY_FLD_REF_DIV_REG, RP_FLD_REF_DIV);
	reg_wr(RXPHY_FLD_CDR_DIV_REG, RP_FLD_CDR_DIV);
	reg_fwr(RXPHY_CMU_PREDIV_PREDIV_SEL, 0u);
	reg_wr(RXPHY_CMU_DIVN_REG, RP_CMU_DIVN);
	reg_fwr(RXPHY_TAP_RATE_RATE_DIV, RP_RATE_DIV);
	reg_fwr(RXPHY_RATE_SEL_RATE, RP_RATE_SEL);
	/* ready signals low, lane 0 by hand, lanes through a reset */
	reg_fwr(RXPHY_READY_CLK_CLK_OUT_MANUAL, 0u);
	reg_fwr(RXPHY_READY_EQ_MANUAL_EN, 0u);
	reg_fwr(RXPHY_READY_DATA_MANUAL_EN, 0u);
	reg_wr_byte(RXPHY_CDR_PATH,
		    RXPHY_CDR_PATH_DATA_MANUAL_L0_MASK | RXPHY_CDR_PATH_EQ_MANUAL_L0_MASK);
	reg_wr(RXPHY_RESET_REG, 0u);
	reg_wr(RXPHY_RESET_REG, 0xF0u);
}

/* the adaptation of the equaliser: modes, gains, limits, start values */
static void rp_adapt(void)
{
	reg_upd(RXPHY_DFE_L0_CTRL_REG, RP_CTRL_M, RP_CTRL_V);
	reg_upd(RXPHY_DFE_L1_CTRL_REG, RP_CTRL_M, RP_CTRL_V);
	reg_upd(RXPHY_DFE_L2_CTRL_REG, RP_CTRL_M, RP_CTRL_V);
	reg_wr(RXPHY_DFE_MODE_REG, 0xB2u);
	reg_wr(RXPHY_DFE_DELAYS_REG, 0x01u);
	reg_wr(RXPHY_DFE_GAIN0_REG, 0x44u);
	reg_wr(RXPHY_DFE_GAIN1_REG, 0x26u);
	reg_wr(RXPHY_DFE_GAIN2_REG, 0x28u);
	reg_wr(RXPHY_DFE_GAIN3_REG, 0x58u);
	reg_wr_byte(RXPHY_DFE_LE_PRE, 0x06u);
	reg_wr(RXPHY_DFE_LIMIT0_REG, 0x35u);
	reg_wr(RXPHY_DFE_LIMIT1_REG, 0x1Fu);
	reg_wr(RXPHY_DFE_LIMIT2_REG, 0x51u);
	reg_wr(RXPHY_DFE_LIMIT3_REG, 0x80u);
	reg_wr(RXPHY_DFE_LIMIT4_REG, 0x18u);
	reg_wr(RXPHY_DFE_LIMIT5_REG, 0x03u);
	reg_fwr(RXPHY_DFE_RESET_TAP0_LOW, 0x0Au);
	reg_wr_byte(RXPHY_DFE_VTH_LIMIT, 0x60u);
	reg_wr(RXPHY_DFE_DIV0_REG, 0xA3u);
	reg_wr(RXPHY_DFE_DIV1_REG, 0xCAu);
	reg_wr_byte(RXPHY_DFE_TRANS, 0x30u);
	reg_wr_byte(RXPHY_DFE_L0_BLANK, 0u);
	reg_wr_byte(RXPHY_DFE_L1_BLANK, 0u);
	reg_wr_byte(RXPHY_DFE_L2_BLANK, 0u);
	RP_LANES(LE_INIT_REG, 0x86u);
	RP_LANES(INIT3_REG, 0u);
	RP_LANES(INIT1_REG, 0x90u);
	RP_LANES(INIT2_REG, 0x0Fu);
	RP_LANES(INIT4_REG, 0u);
	RP_LANES(INIT5_REG, 0u);
	RP_LANES(INIT6_REG, 0u);
	RP_LANES(INIT7_REG, 0x04u);
	RP_LANES(LOAD_REG, RP_LOAD_ALL);
	RP_LANES(LOAD_REG, 0u);
	reg_upd(RXPHY_DFE_RESET_REG, 0x0Fu, 0u);
	reg_upd(RXPHY_DFE_RESET_REG, 0x0Fu, 0x0Fu);
	RP_LANES(ADAPT_REG, 0u);
}

/* linear equaliser of a low rate, then the offset calibration once */
static void rp_offset(void)
{
	reg_fwr(RXPHY_TAP_RATE_TAP_EN, 0x1Fu);
	reg_upd(RXPHY_DFE_DELAY_REG, RXPHY_DFE_DELAY_DFE_DELAY_MASK | RXPHY_DFE_DELAY_LE_BOOST_MASK,
		RXPHY_DFE_DELAY_DFE_DELAY_MASK | RXPHY_DFE_DELAY_LE_BOOST_MASK);
	reg_upd(RXPHY_LE_LOAD_REG, RXPHY_LE_LOAD_LE_LOAD_MASK | RXPHY_LE_LOAD_LE_CURRENT_MASK,
		reg_fval(RXPHY_LE_LOAD_LE_LOAD, 3u));
	reg_fwr(RXPHY_BIAS_BOOST_SUM_HIGH_GAIN, 0u);
	reg_fwr(RXPHY_OFSCAL_AUTO, 1u);
	reg_fwr(RXPHY_OFSCAL_EN, 1u);
	reg_fwr(RXPHY_OFSCAL_EN, 0u);
	reg_fwr(RXPHY_OFSCAL_EN, 1u);
	first_input_wait(RP_OFSCAL_MS);
}

/* frequency lock detector, CMU, clock out, equaliser, data */
static void rp_run(void)
{
	reg_upd(RXPHY_FLD_CTRL0_REG,
		0xFFu ^ (RXPHY_FLD_CTRL0_XTAL_SEL_MASK | RXPHY_FLD_CTRL0_BAND_RST_MASK),
		RXPHY_FLD_CTRL0_AUTO_MASK | RXPHY_FLD_CTRL0_CP_ADJ_EN_MASK);
	reg_fwr(RXPHY_VCO_BAND_L3_WIDE_TEMP, 1u);
	reg_fwr(RXPHY_FLD_VCO_VCM, 3u);
	reg_fwr(RXPHY_FLD_CTRL1_RST_N, 0u);
	reg_fwr(RXPHY_FLD_CTRL1_RST_N, 1u);
	first_input_wait(RP_VCO_MS);
	reg_fwr(RXPHY_CMU_CTRL_ON, 1u);
	reg_wr(RXPHY_RESET_REG, 0xFFu);
	first_input_wait(RP_CMU_MS);
	reg_fwr(RXPHY_READY_CLK_CLK_OUT_MANUAL, 1u);
	reg_fwr(RXPHY_READY_EQ_MANUAL_EN, 1u);
	RP_LANES(ADAPT_REG, RP_ADAPT_LOCK);
	first_input_wait(RP_ADAPT_MS);
	RP_LANES(ADAPT_REG, RP_ADAPT_RUN);
	reg_fwr(RXPHY_CDR_PATH_DATA_OUT_L0, 1u);
	reg_fwr(RXPHY_READY_DATA_MANUAL_EN, 1u);
}

void first_rxphy_lock(void)
{
	rp_common();
	rp_rate();
	rp_adapt();
	rp_offset();
	rp_run();
	/* the lanes into the decoder again, swapped as the board wires them, and their FIFO */
	reg_wr_byte(HDMIRX_INPUT_CTRL, RP_SWAPS);
	reg_wr_byte(HDMIRX_INPUT_CTRL, RP_SWAPS | HDMIRX_INPUT_CTRL_LANES_ALL_ON);
	reg_fwr(HDMIRX_LANE_FIFO_RESET, 1u);
	reg_fwr(HDMIRX_LANE_FIFO_RESET, 0u);
	first_input_wait(RP_SETTLE_MS);
}

uint16_t first_rxphy_count(uint8_t lane)
{
	uint8_t i;
	uint8_t v;

	reg_upd(HDMIRX_CLKMEAS_CTRL_REG,
		HDMIRX_CLKMEAS_CTRL_CLKV_MEAS_SEL_MASK | HDMIRX_CLKMEAS_CTRL_CLKC_MEAS_SEL_MASK,
		REG_VPUT(HDMIRX_CLKMEAS_CTRL_CLKV_MEAS_SEL, lane) |
			HDMIRX_CLKMEAS_CTRL_CLKC_MEAS_SEL_MASK);
	reg_wr(HDMIRX_PORT_ADDR_REG, HDMIRX_P_CLKMEAS_CTRL_INDEX);
	reg_wr(HDMIRX_P_CLKMEAS_CTRL_PORT_ADDR, HDMIRX_P_CLKMEAS_CTRL_RUN_MASK);
	i = RP_COUNT_TRIES;
	do {
		v = reg_rd(HDMIRX_P_CLKMEAS_CTRL_PORT_ADDR);
	} while ((v & HDMIRX_P_CLKMEAS_CTRL_RUN_MASK) != 0u && --i != 0u);
	reg_wr(HDMIRX_PORT_ADDR_REG, HDMIRX_P_CLKMEAS_L_INDEX);
	if (i == 0u)
		return RP_COUNT_BAD;
	return U16(v & HDMIRX_P_CLKMEAS_CTRL_COUNT_MASK, reg_rd(HDMIRX_P_CLKMEAS_L_PORT_ADDR));
}

bool first_rxphy_same(uint16_t clock, uint16_t lane)
{
	return clock != 0u && clock != RP_COUNT_BAD && lane != RP_COUNT_BAD &&
	       (uint16_t)(lane + RP_COUNT_SLACK - clock) <= 2u * RP_COUNT_SLACK;
}
