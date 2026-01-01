// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The PHY lock of the input look (spec/first.md "The input look"): receiver PHY of page 7A set up
 * for the TMDS clock that was counted, up to 290 MHz, in the order of the board's factory firmware
 *, then the clock of every lane counted against the clock lane. No
 * interrupt, no picture path. Up to 200 MHz the CMU makes the clock and a digital clock recovery
 * follows the data; above it every data lane has its own VCO (analog clock recovery).
 */
#include "board.h"
#include "chip_fields.h"
#include "hal/delay.h"
#include "hal/reg.h"
#include "loader/first_input.h"

/* what depends on the clock */
struct rp_band {
	uint16_t top; /* highest count of the clock, 26.984 kHz each */
	uint8_t ref_div;
	uint8_t cdr_div;
	uint8_t prediv_sel;
	uint8_t divn;
	uint8_t rate;    /* output divider and rate of the digital clock recovery */
	uint8_t kp;      /* gain, two fraction bits */
	uint8_t adapt;   /* loops of a lane that adapt while the lock is made */
	uint8_t le_init; /* start values of a lane: equaliser, tap 1 */
	uint8_t tap1_init;
	uint8_t mode;
	uint8_t tap1_limit;
	uint8_t delay; /* delay and boost of the equaliser */
	uint8_t load;  /* its load and current */
};

/* 200 MHz, the highest count of the CMU's way; the rows above it are the analog one's */
#define RP_CMU_TOP     7409u
#define RP_IS_ANALOG() (rp_b->top > RP_CMU_TOP)

/* spec/first.md "The bands", up to 37.5, 70, 75, 100, 150, 200, 250 and 290 MHz */
static const struct rp_band CODE rp_bands[] = {
	{ 1390u, 0x1Du, 0xDFu, 0u, 0x4Cu, 4u, 0x20u, 0x00u, 0x84u, 0x00u, 0xB2u, 0x1Fu, 0xEEu,
	  0x60u },
	{ 2594u, 0x31u, 0x8Fu, 0u, 0x24u, 3u, 0x20u, 0x43u, 0x86u, 0x00u, 0xB2u, 0x1Fu, 0xEEu,
	  0x60u },
	{ 2779u, 0x31u, 0x8Fu, 0u, 0x24u, 3u, 0x20u, 0x43u, 0x8Au, 0x00u, 0xB2u, 0x1Fu, 0xEEu,
	  0x60u },
	{ 3705u, 0x7Cu, 0xF3u, 0u, 0x10u, 2u, 0x20u, 0x43u, 0x8Au, 0x00u, 0xB2u, 0x1Fu, 0xEEu,
	  0x60u },
	{ 5555u, 0x7Cu, 0xF3u, 0u, 0x10u, 2u, 0x20u, 0xC3u, 0x8Cu, 0x0Cu, 0xF2u, 0x37u, 0xEEu,
	  0x60u },
	{ RP_CMU_TOP, 0xF9u, 0xF3u, 1u, 0x10u, 1u, 0x0Fu, 0xC3u, 0x8Cu, 0x0Cu, 0xF2u, 0x37u, 0xEEu,
	  0x60u },
	{ 9261u, 0xF9u, 0xF3u, 1u, 0x10u, 1u, 0x0Fu, 0xDFu, 0x5Cu, 0x0Fu, 0xF2u, 0x37u, 0x6Eu,
	  0x60u },
	{ FIRST_RXPHY_TOP, 0xF9u, 0xF3u, 1u, 0x10u, 1u, 0x0Fu, 0xDFu, 0x5Cu, 0x0Fu, 0xF2u, 0x37u,
	  0x68u, 0x28u },
};

static const struct rp_band CODE *XDATA rp_b; /* the row of the lock under way */

/* of rp_band.adapt: what goes on after the lock */
#define RP_ADAPT_RUN_M 0xBFu

/* lane control: timer and gain step on, run length check off; clock edge and limit as found */
#define RP_CTRL_M (0xFFu ^ (RXPHY_DFE_L0_CTRL_CLK_INV_MASK | RXPHY_DFE_L0_CTRL_RUN_LIMIT_MASK))
#define RP_CTRL_V 0x60u

#define RP_LOAD_ALL   0xFFu
#define RP_LOAD_SERVO 0x20u /* the start value of the servo alone */

/*
 * charge pump and resistor of the clock recovery: the CMU's way, the analog one, the
 * same with twice the current for the locking range
 */
#define RP_LOOP_CMU  0x4Cu
#define RP_LOOP      0x55u
#define RP_LOOP_WIDE 0x5Au

/* start value of the servo; another one for a lane whose offset is far from the middle */
#define RP_SERVO      0x90u
#define RP_SERVO_LOW  0x88u
#define RP_SERVO_HIGH 0x98u
#define RP_OFS_M      0x1Fu
#define RP_OFS_LOW    0x08u
#define RP_OFS_HIGH   0x18u
#define RP_SWAPS                                                   \
	(reg_fval(HDMIRX_INPUT_CTRL_SWAP_BR, BOARD_HDMI_SWAP_BR) | \
	 reg_fval(HDMIRX_INPUT_CTRL_SWAP_PN, BOARD_HDMI_SWAP_PN))

/* waits less; whole ticks */
#define RP_OFSCAL_MS 2u
#define RP_VCO_MS    3u
#define RP_CMU_MS    2u
#define RP_ADAPT_MS  3u
#define RP_LOOP_MS   1u  /* 20 and 70 us, the steps of the analog loop */
#define RP_SETTLE_MS 20u /* from the last write to the first look */

/*
 * spec/seq/rx_mac_verify.tsv step 13: a count takes 1024 clocks of the lane, 43 us at the lowest
 * clock; looked at every 5 us, the last time after 60 us
 */
#define RP_COUNT_US    5u
#define RP_COUNT_TRIES 13u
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

/* what recovers the clock: the data lanes' own VCOs or the CMU; the CMU off */
static void rp_way(void)
{
	if (RP_IS_ANALOG()) {
		reg_fwr(RXPHY_OFS_L2_ANALOG_CDR_L32, 1u); /* lane 2, not the clock lane */
		reg_fwr(RXPHY_OFS_L3_ANALOG_CDR_L10, 3u);
		reg_upd(RXPHY_CMU_CTRL_REG,
			RXPHY_CMU_CTRL_ON_MASK | RXPHY_CMU_CTRL_SPARE6_MASK |
				RXPHY_CMU_CTRL_REF_SEL_MASK | RXPHY_CMU_CTRL_LANE2_REF_MASK,
			RXPHY_CMU_CTRL_REF_SEL_MASK);
	} else {
		reg_fwr(RXPHY_OFS_L2_ANALOG_CDR_L32, 0u);
		reg_fwr(RXPHY_OFS_L3_ANALOG_CDR_L10, 0u);
		reg_fwr(RXPHY_CMU_CTRL_LANE2_REF, 1u);
		reg_upd(RXPHY_CMU_CTRL_REG,
			RXPHY_CMU_CTRL_SPARE6_MASK | RXPHY_CMU_CTRL_REF_SEL_MASK, 0u);
		reg_fwr(RXPHY_CMU_CTRL_ON, 0u);
	}
}

/* charge pump and resistor of the CMU, loop of the clock recovery */
#define RP_CP_M (RXPHY_CMU_CP_CP_SEL_MASK | RXPHY_CMU_CP_LARGE_R_MASK | RXPHY_CMU_CP_RS_SEL_MASK)
#define RP_CP_CMU                                                                 \
	(reg_fval(RXPHY_CMU_CP_CP_SEL, 2u) | reg_fval(RXPHY_CMU_CP_LARGE_R, 1u) | \
	 reg_fval(RXPHY_CMU_CP_RS_SEL, 6u))

static void rp_loop(void)
{
	if (RP_IS_ANALOG()) {
		reg_upd(RXPHY_CMU_CP_REG, RP_CP_M, reg_fval(RXPHY_CMU_CP_RS_SEL, 3u));
		reg_wr(RXPHY_CDR_LOOP_REG, RP_LOOP);
	} else {
		reg_upd(RXPHY_CMU_CP_REG, RP_CP_M, RP_CP_CMU);
		reg_wr(RXPHY_CDR_LOOP_REG, RP_LOOP_CMU);
	}
}

/* lanes on one after the other, loop and dividers of the band */
static void rp_rate(void)
{
	rp_way();
	reg_wr(RXPHY_LANE_EN_REG, 0xF0u);
	reg_wr(RXPHY_LANE_EN_REG, 0xF1u);
	reg_wr(RXPHY_LANE_EN_REG, 0xF3u);
	reg_wr(RXPHY_LANE_EN_REG, 0xF7u);
	reg_fwr(RXPHY_FLD_VCO_KVCO, 1u);
	reg_fwr(RXPHY_FLD_CTRL1_PULSE_DIV3, 1u);
	reg_fwr(RXPHY_ANALOG_SPARE_FLD_REF_ALT, 0u);
	rp_loop();
	/* gains of the digital clock recovery */
	reg_upd(RXPHY_KD_KI_L3_REG,
		RXPHY_KD_KI_L3_KD_L0_MASK | RXPHY_KD_KI_L3_KD_L1_MASK | RXPHY_KD_KI_L3_KD_L2_MASK |
			RXPHY_KD_KI_L3_KD_L3_MASK,
		0u);
	reg_fwr(RXPHY_KI_L0_KI, 0u);
	reg_fwr(RXPHY_KI_L1_KI, 0u);
	reg_fwr(RXPHY_KI_L2_KI, 0u);
	reg_wr(RXPHY_KP_L0_REG, rp_b->kp);
	reg_wr(RXPHY_KP_L1_REG, rp_b->kp);
	reg_wr(RXPHY_KP_L2_REG, rp_b->kp);
	/* the band */
	reg_upd(RXPHY_FLD_CTRL1_REG,
		RXPHY_FLD_CTRL1_REF_DIV_HI_MASK | RXPHY_FLD_CTRL1_CDR_DIV_HI_MASK,
		RXPHY_FLD_CTRL1_CDR_DIV_HI_MASK);
	reg_wr(RXPHY_FLD_REF_DIV_REG, rp_b->ref_div);
	reg_wr(RXPHY_FLD_CDR_DIV_REG, rp_b->cdr_div);
	reg_upd(RXPHY_CMU_PREDIV_REG, RXPHY_CMU_PREDIV_PREDIV_SEL_MASK,
		REG_VPUT(RXPHY_CMU_PREDIV_PREDIV_SEL, rp_b->prediv_sel));
	reg_wr(RXPHY_CMU_DIVN_REG, rp_b->divn);
	reg_upd(RXPHY_TAP_RATE_REG, RXPHY_TAP_RATE_RATE_DIV_MASK,
		REG_VPUT(RXPHY_TAP_RATE_RATE_DIV, rp_b->rate));
	reg_upd(RXPHY_RATE_SEL_REG, RXPHY_RATE_SEL_RATE_MASK,
		REG_VPUT(RXPHY_RATE_SEL_RATE, rp_b->rate));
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
	reg_wr(RXPHY_DFE_MODE_REG, rp_b->mode);
	reg_wr(RXPHY_DFE_DELAYS_REG, 0x01u);
	reg_wr(RXPHY_DFE_GAIN0_REG, 0x44u);
	reg_wr(RXPHY_DFE_GAIN1_REG, 0x26u);
	reg_wr(RXPHY_DFE_GAIN2_REG, 0x28u);
	reg_wr(RXPHY_DFE_GAIN3_REG, 0x58u);
	reg_wr_byte(RXPHY_DFE_LE_PRE, 0x06u);
	reg_wr(RXPHY_DFE_LIMIT0_REG, 0x35u);
	reg_wr(RXPHY_DFE_LIMIT1_REG, rp_b->tap1_limit);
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
	RP_LANES(LE_INIT_REG, rp_b->le_init);
	RP_LANES(INIT3_REG, rp_b->tap1_init);
	RP_LANES(INIT1_REG, RP_SERVO);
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

/* the offset calibration once */
static void rp_ofscal(void)
{
	reg_fwr(RXPHY_OFSCAL_AUTO, 1u);
	reg_fwr(RXPHY_OFSCAL_EN, 1u);
	reg_fwr(RXPHY_OFSCAL_EN, 0u);
	reg_fwr(RXPHY_OFSCAL_EN, 1u);
	first_input_wait(RP_OFSCAL_MS);
}

/* linear equaliser of the band, then its offsets */
static void rp_offset(void)
{
	reg_fwr(RXPHY_TAP_RATE_TAP_EN, 0x1Fu);
	reg_wr(RXPHY_DFE_DELAY_REG, rp_b->delay);
	reg_wr(RXPHY_LE_LOAD_REG, rp_b->load);
	reg_fwr(RXPHY_BIAS_BOOST_SUM_HIGH_GAIN, 0u);
	rp_ofscal();
}

/* the frequency lock detector finds the band of a VCO by itself; its reset comes after this */
static void rp_fld(void)
{
	reg_upd(RXPHY_FLD_CTRL0_REG,
		0xFFu ^ (RXPHY_FLD_CTRL0_XTAL_SEL_MASK | RXPHY_FLD_CTRL0_BAND_RST_MASK),
		RXPHY_FLD_CTRL0_AUTO_MASK | RXPHY_FLD_CTRL0_CP_ADJ_EN_MASK);
	reg_fwr(RXPHY_VCO_BAND_L3_WIDE_TEMP, 1u);
	reg_fwr(RXPHY_FLD_VCO_VCM, 3u);
}

/* frequency lock detector, CMU, clock out, equaliser, data */
static void rp_run(void)
{
	rp_fld();
	reg_fwr(RXPHY_FLD_CTRL1_RST_N, 0u);
	reg_fwr(RXPHY_FLD_CTRL1_RST_N, 1u);
	first_input_wait(RP_VCO_MS);
	reg_fwr(RXPHY_CMU_CTRL_ON, 1u);
	reg_wr(RXPHY_RESET_REG, 0xFFu);
	first_input_wait(RP_CMU_MS);
	reg_fwr(RXPHY_READY_CLK_CLK_OUT_MANUAL, 1u);
	reg_fwr(RXPHY_READY_EQ_MANUAL_EN, 1u);
	RP_LANES(ADAPT_REG, rp_b->adapt);
	first_input_wait(RP_ADAPT_MS);
	RP_LANES(ADAPT_REG, rp_b->adapt & RP_ADAPT_RUN_M);
	reg_fwr(RXPHY_CDR_PATH_DATA_OUT_L0, 1u);
	reg_fwr(RXPHY_READY_DATA_MANUAL_EN, 1u);
}

/* start value of the servo for the offset a lane was calibrated to */
static uint8_t rp_servo(uint8_t ofs)
{
	ofs &= RP_OFS_M;
	if (ofs < RP_OFS_LOW)
		return RP_SERVO_LOW;
	return ofs > RP_OFS_HIGH ? RP_SERVO_HIGH : RP_SERVO;
}

/* the VCO band a data lane was found, now by hand */
#define RP_TAKE_BAND(n)                                                     \
	reg_upd(RXPHY_VCO_BAND_L##n##_REG, RXPHY_VCO_BAND_L##n##_BAND_MASK, \
		reg_rd(RXPHY_VCO_FOUND_L##n##_REG) & RXPHY_VCO_FOUND_L##n##_BAND_MASK)

/*
 * the analog way: equaliser adapted while the frequency lock detector runs, its loops
 * off again, offsets calibrated anew, then the loop of every VCO closed on the data by hand
 */
static void rp_run_analog(void)
{
	rp_fld();
	reg_fwr(RXPHY_CMU_CTRL_ON, 1u);
	reg_upd(RXPHY_CDR_PATH_REG, RXPHY_CDR_PATH_LANE_WDG_MASK | RXPHY_CDR_PATH_EQ_OUT_L0_MASK,
		RXPHY_CDR_PATH_LANE_WDG_MASK | RXPHY_CDR_PATH_EQ_OUT_L0_MASK);
	reg_fwr(RXPHY_FLD_CTRL1_RST_N, 0u);
	reg_fwr(RXPHY_FLD_CTRL1_RST_N, 1u);
	RP_LANES(ADAPT_REG, rp_b->adapt);
	first_input_wait(RP_ADAPT_MS);
	RP_LANES(ADAPT_REG, 0u);
	reg_fwr(RXPHY_FLD_CTRL0_ADAPT_EQ_OFF, 1u);
	reg_fwr(RXPHY_CDR_PATH_EQ_OUT_L0, 0u);
	reg_fwr(RXPHY_BIAS_BOOST_SUM_HIGH_GAIN, 1u);
	reg_wr(RXPHY_DFE_L0_INIT1_REG, rp_servo(reg_rd(RXPHY_OFS_L0_REG)));
	reg_wr(RXPHY_DFE_L1_INIT1_REG, rp_servo(reg_rd(RXPHY_OFS_L1_REG)));
	reg_wr(RXPHY_DFE_L2_INIT1_REG, rp_servo(reg_rd(RXPHY_OFS_L2_REG)));
	RP_LANES(LOAD_REG, RP_LOAD_SERVO);
	RP_LANES(LOAD_REG, 0u);
	rp_ofscal();
	RP_TAKE_BAND(0);
	RP_TAKE_BAND(1);
	RP_TAKE_BAND(2);
	reg_fwr(RXPHY_FLD_CTRL0_AUTO, 0u);
	reg_wr(RXPHY_CDR_LOOP_REG, RP_LOOP_WIDE);
	first_input_wait(RP_LOOP_MS);
	reg_upd(RXPHY_FLD_CTRL0_REG,
		RXPHY_FLD_CTRL0_ADAPT_MANUAL_MASK | RXPHY_FLD_CTRL0_CP_MANUAL_MASK,
		RXPHY_FLD_CTRL0_ADAPT_MANUAL_MASK | RXPHY_FLD_CTRL0_CP_MANUAL_MASK);
	first_input_wait(RP_LOOP_MS);
	reg_wr(RXPHY_CDR_LOOP_REG, RP_LOOP);
	first_input_wait(RP_LOOP_MS);
	reg_fwr(RXPHY_CDR_PATH_DATA_OUT_L0, 1u);
	reg_fwr(RXPHY_READY_DATA_MANUAL_EN, 1u);
}

void first_rxphy_lock(uint16_t count)
{
	rp_b = rp_bands;
	while (rp_b->top < count && rp_b->top != FIRST_RXPHY_TOP)
		rp_b++;
	rp_common();
	rp_rate();
	rp_adapt();
	rp_offset();
	if (RP_IS_ANALOG())
		rp_run_analog();
	else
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
	for (;;) {
		v = reg_rd(HDMIRX_P_CLKMEAS_CTRL_PORT_ADDR);
		if ((v & HDMIRX_P_CLKMEAS_CTRL_RUN_MASK) == 0u || --i == 0u)
			break;
		hal_delay_us(RP_COUNT_US);
	}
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
