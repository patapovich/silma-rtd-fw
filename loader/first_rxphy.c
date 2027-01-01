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
#include "chip_rxphy.h"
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

/* 200 MHz, the highest count of the CMU's way; above it the analog one */
#define RP_CMU_TOP     7409u
#define RP_IS_ANALOG() (rp_b->top > RP_CMU_TOP)

/* the other bands, the highest count (26.984 kHz each) of a row */
#define RP_TOP_37M5 1390u
#define RP_TOP_70M  2594u
#define RP_TOP_75M  2779u
#define RP_TOP_100M 3705u
#define RP_TOP_150M 5555u
#define RP_TOP_250M 9261u

/* a row: its highest count, then the values of spec/chip/rl6432/rxphy_rows.tsv by their names */
#define RP_BAND(top, row)           \
	{ top,                      \
	  RXPHY_##row##_REF_DIV,    \
	  RXPHY_##row##_CDR_DIV,    \
	  RXPHY_##row##_PREDIV,     \
	  RXPHY_##row##_DIVN,       \
	  RXPHY_##row##_RATE_DIV,   \
	  RXPHY_##row##_KP,         \
	  RXPHY_##row##_ADAPT,      \
	  RXPHY_##row##_LE_INIT,    \
	  RXPHY_##row##_TAP1_INIT,  \
	  RXPHY_##row##_MODE,       \
	  RXPHY_##row##_TAP1_LIMIT, \
	  RXPHY_##row##_DELAY,      \
	  RXPHY_##row##_LOAD }

/* spec/first.md "The bands", to 37.5, 70, 75, 100, 150, 200, 250 and 290 MHz */
static const struct rp_band CODE rp_bands[] = {
	RP_BAND(RP_TOP_37M5, FROM240),  RP_BAND(RP_TOP_70M, FROM376),
	RP_BAND(RP_TOP_75M, FROM701),   RP_BAND(RP_TOP_100M, FROM751),
	RP_BAND(RP_TOP_150M, FROM1001), RP_BAND(RP_CMU_TOP, FROM1500),
	RP_BAND(RP_TOP_250M, FROM2000), RP_BAND(FIRST_RXPHY_TOP, FROM2500),
};

static const struct rp_band CODE *XDATA rp_b; /* the row of the lock under way */

/* of rp_band.adapt, what goes on after the lock: not the slicer threshold */
#define RP_ADAPT_RUN_M 0xBFu

/* lane control: timer and gain step on, run length check off; clock edge and limit as found */
#define RP_CTRL_M                                                             \
	(RXPHY_DFE_L0_CTRL_TIMER_EN_MASK | RXPHY_DFE_L0_CTRL_GAIN_STEP_MASK | \
	 RXPHY_DFE_L0_CTRL_RUN_EN_MASK | RXPHY_DFE_L0_CTRL_RUN_BLANK_MASK)

/*
 * start values and limits of the adaptation, in steps of each quantity, and the
 * symbol clocks of a step of its loops: those of spec/chip/rl6432/field_inputs.tsv
 */
#define RP_TAP0_START 15u
#define RP_VTH_START  4u
#define RP_TAP0_MAX   21u
#define RP_TAP0_LOW   10u /* tap 0 below this lets the threshold go up */
#define RP_TAP2_MAX   10u
#define RP_TAP2_MIN   6u /* the negative side, as the next two */
#define RP_TAP3_MIN   3u
#define RP_TAP4_MIN   3u
#define RP_VTH_MAX    6u
#define RP_SERVO_DIV  40u
#define RP_TAP_DIV    10u
#define RP_VTH_DIV    15u /* tap steps for a step of the threshold */
#define RP_SPLIT_BITS 2u  /* bits of a value that a second register holds */
#define RP_SPLIT_M    3u
#define RP_ADAPT_TIME 2u /* until the equaliser adapts, unit not known */

/* start value of the servo; another one for an offset far from the middle */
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
 * seq/rx_mac_verify.tsv step 13: a count takes 1024 clocks of the lane, 43 us at the lowest
 * clock; looked at every 5 us, the last time after 60 us
 */
#define RP_COUNT_US    5u
#define RP_COUNT_TRIES 13u
#define RP_COUNT_BAD   0xFFFFu /* no result: more than a count can be */
/* a free-running lane is hundreds of counts off */
#define RP_COUNT_SLACK 2u

/* one register of each of the three data lanes, which have the same fields */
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
	reg_fwr_name(RXPHY_OFS_RANGE_RANGE, RXPHY_OFS_RANGE_RANGE_UA75);
	reg_fwr(RXPHY_CMU_WDG_EN, 0u);
	reg_fwr(RXPHY_FLD_CTRL1_ADAPT_TIME, RP_ADAPT_TIME);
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
		reg_fwr_name(RXPHY_OFS_L3_ANALOG_CDR_L10, RXPHY_OFS_L3_ANALOG_CDR_L10_LANES0_1);
		reg_upd(RXPHY_CMU_CTRL_REG,
			RXPHY_CMU_CTRL_ON_MASK | RXPHY_CMU_CTRL_SPARE6_MASK |
				RXPHY_CMU_CTRL_REF_SEL_MASK | RXPHY_CMU_CTRL_LANE2_REF_MASK,
			RXPHY_CMU_CTRL_REF_SEL_MASK);
	} else {
		reg_fwr(RXPHY_OFS_L2_ANALOG_CDR_L32, 0u);
		reg_fwr_name(RXPHY_OFS_L3_ANALOG_CDR_L10, RXPHY_OFS_L3_ANALOG_CDR_L10_NONE);
		reg_fwr(RXPHY_CMU_CTRL_LANE2_REF, 1u);
		reg_upd(RXPHY_CMU_CTRL_REG,
			RXPHY_CMU_CTRL_SPARE6_MASK | RXPHY_CMU_CTRL_REF_SEL_MASK, REG_FIELDS_OFF);
		reg_fwr(RXPHY_CMU_CTRL_ON, 0u);
	}
}

/*
 * charge pump and resistor of the CMU, and those of the clock recovery: the
 * CMU's way, the analog one, the same with twice the current for the locking range
 */
#define RP_CP_M (RXPHY_CMU_CP_CP_SEL_MASK | RXPHY_CMU_CP_LARGE_R_MASK | RXPHY_CMU_CP_RS_SEL_MASK)

static void rp_loop(void)
{
	if (RP_IS_ANALOG()) {
		reg_upd(RXPHY_CMU_CP_REG, RP_CP_M,
			RXPHY_CMU_CP_CP_SEL_PF0 | RXPHY_CMU_CP_RS_SEL_KOHM12);
		reg_wr(RXPHY_CDR_LOOP_REG,
		       RXPHY_CDR_LOOP_LOOP_R_KOHM6 | RXPHY_CDR_LOOP_CP_CURRENT_UA16_5);
	} else {
		reg_upd(RXPHY_CMU_CP_REG, RP_CP_M,
			RXPHY_CMU_CP_CP_SEL_PF2 | RXPHY_CMU_CP_LARGE_R_MASK |
				RXPHY_CMU_CP_RS_SEL_KOHM16);
		reg_wr(RXPHY_CDR_LOOP_REG,
		       RXPHY_CDR_LOOP_LOOP_R_KOHM4 | RXPHY_CDR_LOOP_CP_CURRENT_UA37_5);
	}
}

/* lanes on one after the other, loop and dividers of the band */
static void rp_rate(void)
{
	rp_way();
	reg_wr(RXPHY_LANE_EN_REG, RXPHY_LANE_EN_RX_EN_ALL_ON | RXPHY_LANE_EN_CDR_EN_NONE);
	reg_wr(RXPHY_LANE_EN_REG, RXPHY_LANE_EN_RX_EN_ALL_ON | RXPHY_LANE_EN_CDR_EN_LANE0);
	reg_wr(RXPHY_LANE_EN_REG, RXPHY_LANE_EN_RX_EN_ALL_ON | RXPHY_LANE_EN_CDR_EN_LANES0_1);
	reg_wr(RXPHY_LANE_EN_REG, RXPHY_LANE_EN_RX_EN_ALL_ON | RXPHY_LANE_EN_CDR_EN_LANES0_2);
	reg_fwr(RXPHY_FLD_VCO_KVCO, 1u);
	reg_fwr(RXPHY_FLD_CTRL1_PULSE_DIV3, 1u);
	reg_fwr(RXPHY_ANALOG_SPARE_FLD_REF_ALT, 0u);
	rp_loop();
	/* gains of the digital clock recovery */
	reg_upd(RXPHY_KD_KI_L3_REG,
		RXPHY_KD_KI_L3_KD_L0_MASK | RXPHY_KD_KI_L3_KD_L1_MASK | RXPHY_KD_KI_L3_KD_L2_MASK |
			RXPHY_KD_KI_L3_KD_L3_MASK,
		REG_FIELDS_OFF);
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
	reg_wr(RXPHY_RESET_REG, REG_FIELDS_OFF);
	reg_wr(RXPHY_RESET_REG, RXPHY_RESET_RST_N_L0_MASK | RXPHY_RESET_RST_N_L1_MASK |
					RXPHY_RESET_RST_N_L2_MASK | RXPHY_RESET_RST_N_L3_MASK);
}

#define RP_DFE_RST_N                                                     \
	(RXPHY_DFE_RESET_RST_N_L0_MASK | RXPHY_DFE_RESET_RST_N_L1_MASK | \
	 RXPHY_DFE_RESET_RST_N_L2_MASK | RXPHY_DFE_RESET_RST_N_L3_MASK)

/* the adaptation of the equaliser: modes, gains, limits, start values */
static void rp_adapt(void)
{
	reg_upd(RXPHY_DFE_L0_CTRL_REG, RP_CTRL_M,
		RXPHY_DFE_L0_CTRL_TIMER_EN_MASK | RXPHY_DFE_L0_CTRL_GAIN_STEP_QUARTER);
	reg_upd(RXPHY_DFE_L1_CTRL_REG, RP_CTRL_M,
		RXPHY_DFE_L0_CTRL_TIMER_EN_MASK | RXPHY_DFE_L0_CTRL_GAIN_STEP_QUARTER);
	reg_upd(RXPHY_DFE_L2_CTRL_REG, RP_CTRL_M,
		RXPHY_DFE_L0_CTRL_TIMER_EN_MASK | RXPHY_DFE_L0_CTRL_GAIN_STEP_QUARTER);
	reg_wr(RXPHY_DFE_MODE_REG, rp_b->mode);
	reg_wr(RXPHY_DFE_DELAYS_REG, reg_fval(RXPHY_DFE_DELAYS_SERVO_DELAY, 1u));
	reg_wr(RXPHY_DFE_GAIN0_REG,
	       RXPHY_DFE_GAIN0_TAP0_DIV256 | reg_fval(RXPHY_DFE_GAIN0_TAP1, 1u));
	reg_wr(RXPHY_DFE_GAIN1_REG, reg_fval(RXPHY_DFE_GAIN1_TAP2, 1u) |
					    reg_fval(RXPHY_DFE_GAIN1_TAP3, 1u) |
					    reg_fval(RXPHY_DFE_GAIN1_TAP1_TRANS, 1u));
	reg_wr(RXPHY_DFE_GAIN2_REG,
	       reg_fval(RXPHY_DFE_GAIN2_TAP4, 1u) | RXPHY_DFE_GAIN2_SERVO_DIV256);
	reg_wr(RXPHY_DFE_GAIN3_REG, RXPHY_DFE_GAIN3_LE1_DIV256 | RXPHY_DFE_GAIN3_LE2_OFF);
	reg_wr_byte(RXPHY_DFE_LE_PRE, RXPHY_DFE_LE_PRE_LE_GAIN_OFF);
	reg_wr(RXPHY_DFE_LIMIT0_REG, reg_fval(RXPHY_DFE_LIMIT0_VTH_LOW, 1u) |
					     reg_fval(RXPHY_DFE_LIMIT0_TAP0_MAX, RP_TAP0_MAX));
	reg_wr(RXPHY_DFE_LIMIT1_REG, rp_b->tap1_limit);
	reg_wr(RXPHY_DFE_LIMIT2_REG,
	       reg_fval(RXPHY_DFE_LIMIT2_TAP2_MAX, RP_TAP2_MAX) |
		       reg_fval(RXPHY_DFE_LIMIT2_TAP2_MIN_HI, RP_TAP2_MIN >> RP_SPLIT_BITS));
	reg_wr(RXPHY_DFE_LIMIT3_REG,
	       reg_fval(RXPHY_DFE_LIMIT3_TAP2_MIN_LO, RP_TAP2_MIN & RP_SPLIT_M));
	reg_wr(RXPHY_DFE_LIMIT4_REG, reg_fval(RXPHY_DFE_LIMIT4_TAP3_MIN, RP_TAP3_MIN));
	reg_wr(RXPHY_DFE_LIMIT5_REG, reg_fval(RXPHY_DFE_LIMIT5_TAP4_MIN, RP_TAP4_MIN));
	reg_fwr(RXPHY_DFE_RESET_TAP0_LOW, RP_TAP0_LOW);
	reg_wr_byte(RXPHY_DFE_VTH_LIMIT, reg_fval(RXPHY_DFE_VTH_LIMIT_VTH_MAX, RP_VTH_MAX));
	reg_wr(RXPHY_DFE_DIV0_REG,
	       reg_fval(RXPHY_DFE_DIV0_SERVO, RP_SERVO_DIV) |
		       reg_fval(RXPHY_DFE_DIV0_VTH_HI, RP_VTH_DIV >> RP_SPLIT_BITS));
	reg_wr(RXPHY_DFE_DIV1_REG, reg_fval(RXPHY_DFE_DIV1_VTH_LO, RP_VTH_DIV & RP_SPLIT_M) |
					   reg_fval(RXPHY_DFE_DIV1_TAP, RP_TAP_DIV));
	reg_wr_byte(RXPHY_DFE_TRANS,
		    RXPHY_DFE_TRANS_SERVO_NOTRANS_MASK | RXPHY_DFE_TRANS_TAP0_NOTRANS_MASK);
	reg_wr_byte(RXPHY_DFE_L0_BLANK, REG_FIELDS_OFF);
	reg_wr_byte(RXPHY_DFE_L1_BLANK, REG_FIELDS_OFF);
	reg_wr_byte(RXPHY_DFE_L2_BLANK, REG_FIELDS_OFF);
	RP_LANES(LE_INIT_REG, rp_b->le_init);
	RP_LANES(INIT3_REG, rp_b->tap1_init);
	RP_LANES(INIT1_REG, RP_SERVO);
	RP_LANES(INIT2_REG, reg_fval(RXPHY_DFE_L0_INIT2_TAP0_INIT, RP_TAP0_START));
	RP_LANES(INIT4_REG, 0u);
	RP_LANES(INIT5_REG, 0u);
	RP_LANES(INIT6_REG, 0u);
	RP_LANES(INIT7_REG, reg_fval(RXPHY_DFE_L0_INIT7_VTH_INIT, RP_VTH_START));
	RP_LANES(LOAD_REG, RXPHY_DFE_L0_LOAD_LOAD_ALL);
	RP_LANES(LOAD_REG, RXPHY_DFE_L0_LOAD_LOAD_NONE);
	reg_upd(RXPHY_DFE_RESET_REG, RP_DFE_RST_N, REG_FIELDS_OFF);
	reg_upd(RXPHY_DFE_RESET_REG, RP_DFE_RST_N, REG_FIELDS_ON);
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
	reg_fwr_name(RXPHY_TAP_RATE_TAP_EN, RXPHY_TAP_RATE_TAP_EN_ALL_ON);
	reg_wr(RXPHY_DFE_DELAY_REG, rp_b->delay);
	reg_wr(RXPHY_LE_LOAD_REG, rp_b->load);
	reg_fwr(RXPHY_BIAS_BOOST_SUM_HIGH_GAIN, 0u);
	rp_ofscal();
}

/* the frequency lock detector finds the band of a VCO by itself; its reset comes after this */
static void rp_fld(void)
{
	reg_upd(RXPHY_FLD_CTRL0_REG,
		RXPHY_FLD_CTRL0_AUTO_MASK | RXPHY_FLD_CTRL0_ADAPT_MANUAL_MASK |
			RXPHY_FLD_CTRL0_CP_MANUAL_MASK | RXPHY_FLD_CTRL0_ADAPT_EQ_OFF_MASK |
			RXPHY_FLD_CTRL0_XTAL_EN_MASK | RXPHY_FLD_CTRL0_CP_ADJ_EN_MASK,
		RXPHY_FLD_CTRL0_AUTO_MASK | RXPHY_FLD_CTRL0_CP_ADJ_EN_MASK);
	reg_fwr(RXPHY_VCO_BAND_L3_WIDE_TEMP, 1u);
	reg_fwr_name(RXPHY_FLD_VCO_VCM, RXPHY_FLD_VCO_VCM_HALF_VDD);
}

/* frequency lock detector, CMU, clock out, equaliser, data */
static void rp_run(void)
{
	rp_fld();
	reg_fwr(RXPHY_FLD_CTRL1_RST_N, 0u);
	reg_fwr(RXPHY_FLD_CTRL1_RST_N, 1u);
	first_input_wait(RP_VCO_MS);
	reg_fwr(RXPHY_CMU_CTRL_ON, 1u);
	reg_wr(RXPHY_RESET_REG, REG_FIELDS_ON);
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
#define RP_TAKE_BAND(lane)                                                      \
	reg_upd(RXPHY_VCO_BAND_##lane##_REG, RXPHY_VCO_BAND_##lane##_BAND_MASK, \
		reg_rd(RXPHY_VCO_FOUND_##lane##_REG) & RXPHY_VCO_FOUND_##lane##_BAND_MASK)

/*
 * the analog way: equaliser adapted while the frequency lock detector runs, its
 * loops off again, offsets calibrated anew, then the loop of every VCO closed on the data by hand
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
	RP_LANES(LOAD_REG, RXPHY_DFE_L0_LOAD_LOAD_SERVO);
	RP_LANES(LOAD_REG, RXPHY_DFE_L0_LOAD_LOAD_NONE);
	rp_ofscal();
	RP_TAKE_BAND(L0);
	RP_TAKE_BAND(L1);
	RP_TAKE_BAND(L2);
	reg_fwr(RXPHY_FLD_CTRL0_AUTO, 0u);
	reg_wr(RXPHY_CDR_LOOP_REG, RXPHY_CDR_LOOP_LOOP_R_KOHM6 | RXPHY_CDR_LOOP_CP_CURRENT_UA31_5);
	first_input_wait(RP_LOOP_MS);
	reg_upd(RXPHY_FLD_CTRL0_REG,
		RXPHY_FLD_CTRL0_ADAPT_MANUAL_MASK | RXPHY_FLD_CTRL0_CP_MANUAL_MASK,
		RXPHY_FLD_CTRL0_ADAPT_MANUAL_MASK | RXPHY_FLD_CTRL0_CP_MANUAL_MASK);
	first_input_wait(RP_LOOP_MS);
	reg_wr(RXPHY_CDR_LOOP_REG, RXPHY_CDR_LOOP_LOOP_R_KOHM6 | RXPHY_CDR_LOOP_CP_CURRENT_UA16_5);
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
	reg_wr(HDMIRX_P_CLKMEAS_CTRL_PORT_ADDR, HDMIRX_P_CLKMEAS_CTRL_RM_MASK);
	i = RP_COUNT_TRIES;
	for (;;) {
		v = reg_rd(HDMIRX_P_CLKMEAS_CTRL_PORT_ADDR);
		if ((v & HDMIRX_P_CLKMEAS_CTRL_RM_MASK) == 0u || --i == 0u)
			break;
		hal_delay_us(RP_COUNT_US);
	}
	reg_wr(HDMIRX_PORT_ADDR_REG, HDMIRX_P_CLKMEAS_L_INDEX);
	if (i == 0u)
		return RP_COUNT_BAD;
	return U16(v & HDMIRX_P_CLKMEAS_CTRL_NT_MASK, reg_rd(HDMIRX_P_CLKMEAS_L_PORT_ADDR));
}

bool first_rxphy_same(uint16_t clock, uint16_t lane)
{
	return clock != 0u && clock != RP_COUNT_BAD && lane != RP_COUNT_BAD &&
	       (uint16_t)(lane + RP_COUNT_SLACK - clock) <= RP_COUNT_SLACK + RP_COUNT_SLACK;
}
