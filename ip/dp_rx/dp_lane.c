// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Lane receivers of the DP input in a link training: seq/dprx_lanes.tsv (the factory
 * firmware's writes). The values are step tables of the chip; here are the
 * loops over the active lanes, the long waits, the copies of the band each lane found and the band
 * correction. Registers and bits of the lane PHY count physical lanes; the lane map DPRX_LANE_MUX
 * (chip_dp_lanes()) gives the physical lane of each logical one.
 */
#include "ip/dp_rx/dp_lane.h"
#include "chip_fields.h"
#include "seq_tables_dp.h"
#include "hal/delay.h"
#include "hal/reg.h"
#include "lib/dpcd.h"
#include "lib/seq.h"

#define FIELD_OFF 0u
#define FIELD_ON  1u

/*
 * Busy waits while the lanes lock and adapt, as both reference firmwares have them
 *, in us; the two long ones of pattern 1 are halves (wait_long takes at most
 * 1275 us)
 */
#define CR_HBR2_US     835u
#define CR_HBR_HALF_US 835u  /* 1670 in all */
#define CR_RBR_HALF_US 1095u /* 2190 in all */
#define EQ_HALF_US     1095u /* before and after the first tap's change */
#define AGAIN_HALF_US  105u  /* the second adaptation's */
#define SETTLE_US      30u   /* 28 there */
#define CRC_US         140u  /* before the first CRC read: 27 there */
#define DEC_US         10u   /* a dead lane has a bad symbol in it */
/* reads of the pattern CRC that must all be good */
#define CRC_N_HBR2 30u /* 32 there */
#define CRC_N      6u  /* 7 there */
/* polls in steps of 5 us */
#define POLL_US 5u
#define CAL_N   20u /* offset calibration: 100 us; 84 us there */
#define COUNT_N 60u /* clock count: 300 us; 220 us there */
/* alignment flag after its clear: 80 us; an idle link at 1.62 Gbit/s has a control symbol in 51 */
#define ALIGN_N 16u /* see above */

/* clock count windows: pattern 1, and pattern 2 / 3 with the other clock */
#define CYCLE_CR 1u
#define CYCLE_EQ 3u
#define WIN_CR                                             \
	(reg_fval(DPRX_SIGDET_CTRL_LN_CK_SEL, FIELD_OFF) | \
	 reg_fval(DPRX_SIGDET_CTRL_DP_XTAL_CYCLE, CYCLE_CR))
#define WIN_EQ                                            \
	(reg_fval(DPRX_SIGDET_CTRL_LN_CK_SEL, FIELD_ON) | \
	 reg_fval(DPRX_SIGDET_CTRL_DP_XTAL_CYCLE, CYCLE_EQ))
/* the same clock counts four times as much in WIN_EQ as in WIN_CR (belief) */
#define WIN_RATIO_SHIFT 2u /* belief, see above */
/* the try that measures the counts per band: 4 bands up */
#define BAND_TRY 4u
#define BAND_MAX REG_FMAX(DPRX_VCO_BAND_LN0_BAND)

/* DPRX_LANE_MUX: two bits per logical lane, lane 0 lowest */
#define MAP_BITS 2u
#define MAP_M    3u

static struct {
	uint8_t act;                  /* active physical lanes, bit p = physical lane p */
	uint8_t lanes;                /* active logical lanes: 0 to lanes - 1 */
	uint8_t rate;                 /* the link rate code */
	uint8_t n;                    /* loop counts */
	uint8_t fresh;                /* not seen aligned since the deskew was started */
	uint8_t band;                 /* band correction: the band the lane found */
	uint16_t c1;                  /* its count there */
	uint16_t step;                /* counts per band */
	uint16_t aim[DPCD_LANES_MAX]; /* wanted count by physical lane, 0 = not known */
} XDATA ln;

static struct seq_ctx XDATA ln_seq;

/*
 * A busy wait in one spin: hal_delay_us() adds about 2 us to each 5 us step, and the source waits
 * for its answer meanwhile. The loop count fits while a step is at most 257 loops (belief: about
 * 50 at the run clock).
 */
static void wait_steps(uint8_t n)
{
	hal_spin((uint16_t)(hal_loops5 * n));
}

#define STEPS(us)     ((uint8_t)((us) / HAL_DELAY_STEP_US + HAL_DELAY_US_CHECK(us)))
#define wait_long(us) wait_steps(STEPS(us))

/* the physical lanes of logical lanes 0 to lanes - 1 from the lane map */
static void lanes_take(uint8_t rate, uint8_t lanes)
{
	uint8_t map = reg_rd(DPRX_LANE_MUX_REG);

	ln.rate = rate;
	ln.lanes = lanes;
	ln.act = 0u;
	for (; lanes != 0u; lanes--) {
		ln.act |= (uint8_t)(1u << (map & MAP_M));
		map >>= MAP_BITS;
	}
}

/* a mask of physical lanes as a mask of the active logical lanes */
static uint8_t logical(uint8_t phys)
{
	uint8_t map = reg_rd(DPRX_LANE_MUX_REG);
	uint8_t out = 0u;
	uint8_t l;

	for (l = 0u; l < ln.lanes; l++) {
		if ((phys & (uint8_t)(1u << (map & MAP_M))) != 0u)
			out |= (uint8_t)(1u << l);
		map >>= MAP_BITS;
	}
	return out;
}

/* the active lanes' receivers on, then their clock recovery lane by lane */
static void lanes_on(void)
{
	uint8_t v = reg_fval_rt(DPRX_LANE_ON_RX_ON, ln.act);
	uint8_t p;

	reg_wr(DPRX_LANE_ON_REG, v);
	for (p = 1u; p <= REG_FMAX(DPRX_LANE_ON_CDR_ON); p = (uint8_t)(p << 1u)) {
		if ((ln.act & p) != 0u) {
			v |= p;
			reg_wr(DPRX_LANE_ON_REG, v);
		}
	}
}

/* wait for the receive offset calibration of the active lanes; the training goes on without it */
static void offset_wait(void)
{
	uint8_t p;

	for (p = 0u; p < DPCD_LANES_MAX; p++) {
		if ((ln.act & (uint8_t)(1u << p)) == 0u)
			continue;
		ln.n = CAL_N;
		while ((reg_rd(DPRX_OFFSET_STATE_LN0_REG + p) & DPRX_OFFSET_STATE_LN0_DONE_MASK) ==
		       0u) {
			if (--ln.n == 0u)
				break;
			hal_delay_us(POLL_US);
		}
	}
}

/* the adapted values held, the offsets calibrated again, the found bands in use, the search off */
static void adapt_close(void)
{
	(void)seq_play(seq_dp_lane_adapt_off, &ln_seq);
	(void)seq_play(seq_dp_lane_offset, &ln_seq);
	offset_wait();
	reg_wr(DPRX_VCO_BAND_LN0_REG, reg_rd(DPRX_BAND_FOUND_LN0_REG));
	reg_wr(DPRX_VCO_BAND_LN1_REG, reg_rd(DPRX_BAND_FOUND_LN1_REG));
	reg_wr(DPRX_VCO_BAND_LN2_REG, reg_rd(DPRX_BAND_FOUND_LN2_REG));
	reg_wr(DPRX_VCO_BAND_LN3_REG, reg_rd(DPRX_BAND_FOUND_LN3_REG));
	(void)seq_play(seq_dp_lane_close, &ln_seq);
}

/* the clock count of physical lane p in the window win, 0 = no count */
static uint16_t clock_count(uint8_t p, uint8_t win)
{
	uint16_t c = 0u;

	reg_fwr_rt(DPRX_SIGDET_CFG_FREQDET_LANE_SEL, p);
	reg_wr(DPRX_SIGDET_CTRL_REG, win); /* the window, the count stopped */
	reg_fwr(DPRX_SIGDET_COUNT_HI_LANE_COUNT_CLEAR, FIELD_OFF);
	reg_fwr(DPRX_SIGDET_CTRL_DP_SIG_DET_EN, FIELD_ON);
	for (ln.n = COUNT_N; ln.n != 0u; ln.n--) {
		if (reg_ftest(DPRX_SIGDET_CTRL_DP_SIG_DET_DONE) != 0u) {
			c = U16(reg_rd(DPRX_SIGDET_COUNT_MID_REG),
				reg_rd(DPRX_SIGDET_COUNT_LO_REG));
			break;
		}
		hal_delay_us(POLL_US);
	}
	reg_fwr(DPRX_SIGDET_CTRL_DP_SIG_DET_EN, FIELD_OFF);
	return c;
}

/* the oscillator band of physical lane p */
static void band_set(uint8_t p, uint8_t band)
{
	if (p == 0u)
		reg_wr(DPRX_VCO_BAND_LN0_REG, band);
	else if (p == 1u)
		reg_wr(DPRX_VCO_BAND_LN1_REG, band);
	else if (p == DPCD_LANES_MAX - 1u)
		reg_wr(DPRX_VCO_BAND_LN3_REG, band);
	else
		reg_wr(DPRX_VCO_BAND_LN2_REG, band);
}

/*
 * Band correction of physical lane p: the counts per band from a try 4 bands up, then the band
 * whose count is the one of pattern 1. No usable count, no change with the band or a result
 * outside the byte: the found band stays.
 */
static void band_fit(uint8_t p)
{
	uint16_t aim = ln.aim[p];

	ln.band = reg_rd(DPRX_VCO_BAND_LN0_REG + p);
	ln.c1 = clock_count(p, WIN_EQ);
	if (ln.c1 == 0u || aim == 0u || ln.band > BAND_MAX - BAND_TRY)
		return;
	band_set(p, (uint8_t)(ln.band + BAND_TRY));
	hal_delay_us(SETTLE_US);
	ln.step = clock_count(p, WIN_EQ);
	ln.step = (ln.step > ln.c1) ? (uint16_t)((uint16_t)(ln.step - ln.c1) / BAND_TRY) : 0u;
	if (ln.step != 0u) {
		if (ln.c1 < aim) {
			aim = (uint16_t)((uint16_t)(aim - ln.c1) / ln.step + 1u);
			if (aim <= (uint16_t)(BAND_MAX - ln.band))
				ln.band = (uint8_t)(ln.band + LO8(aim));
		} else {
			aim = (uint16_t)((uint16_t)(ln.c1 - aim) / ln.step);
			if (aim <= ln.band)
				ln.band = (uint8_t)(ln.band - LO8(aim));
		}
	}
	band_set(p, ln.band);
}

/* full pump current, then the pump current of the link rate and the lane data on */
static void pump_rate(void)
{
	(void)seq_play(seq_dp_lane_pump, &ln_seq);
	if (ln.rate == DPCD_LINK_BW_5_4)
		(void)seq_play(seq_dp_lane_cr_end_hbr2, &ln_seq);
	else if (ln.rate == DPCD_LINK_BW_2_7)
		(void)seq_play(seq_dp_lane_cr_end_hbr, &ln_seq);
	else
		(void)seq_play(seq_dp_lane_cr_end_rbr, &ln_seq);
}

/* the equalizers' lock search on data, @n wait steps before and after the first tap's change */
static void eq_adapt(uint8_t n)
{
	if (ln.rate == DPCD_LINK_BW_5_4)
		(void)seq_play(seq_dp_lane_eq_search_hbr2, &ln_seq);
	else
		(void)seq_play(seq_dp_lane_eq_search, &ln_seq);
	wait_steps(n);
	reg_fwr(DPRX_EQA_HOLD_TAP0_ALL, FIELD_ON);
	wait_steps(n);
}

void dp_lane_cr(uint8_t rate, uint8_t lanes)
{
	uint8_t p;

	lanes_take(rate, lanes);
	reg_fwr(DPRX_SAMPLE_COMMA_DIS, FIELD_ON);
	reg_fwr(DPRX_SCRAMBLE_SCRAMB_DIS, FIELD_ON);
	reg_fwr(DPRX_PHY_CTRL_ENHANCE_MODE, FIELD_OFF);
	(void)seq_play(seq_dp_lane_cr_on, &ln_seq);
	lanes_on();
	(void)seq_play(seq_dp_lane_cr_hold, &ln_seq);
	(void)seq_play(seq_dp_lane_base, &ln_seq);
	if (rate == DPCD_LINK_BW_5_4)
		(void)seq_play(seq_dp_lane_rate_hbr2, &ln_seq);
	else if (rate == DPCD_LINK_BW_2_7)
		(void)seq_play(seq_dp_lane_rate_hbr, &ln_seq);
	else
		(void)seq_play(seq_dp_lane_rate_rbr, &ln_seq);
	(void)seq_play(seq_dp_lane_offset, &ln_seq);
	offset_wait();
	(void)seq_play(seq_dp_lane_cr_search, &ln_seq);
	if (rate == DPCD_LINK_BW_5_4) {
		wait_long(CR_HBR2_US);
	} else if (rate == DPCD_LINK_BW_2_7) {
		wait_long(CR_HBR_HALF_US);
		wait_long(CR_HBR_HALF_US);
	} else {
		wait_long(CR_RBR_HALF_US);
		wait_long(CR_RBR_HALF_US);
	}
	adapt_close();
	pump_rate();
	for (p = 0u; p < DPCD_LANES_MAX; p++) {
		ln.aim[p] = 0u;
		if ((ln.act & (uint8_t)(1u << p)) != 0u)
			ln.aim[p] = (uint16_t)(clock_count(p, WIN_CR) << WIN_RATIO_SHIFT);
	}
}

void dp_lane_eq(uint8_t rate, uint8_t lanes, uint8_t lane_set, uint8_t pattern_set)
{
	uint8_t p;

	lanes_take(rate, lanes);
	reg_fwr(DPRX_SAMPLE_COMMA_DIS, FIELD_OFF);
	if ((pattern_set & DPCD_TP_SCRAMBLE_OFF) != 0u)
		reg_fwr(DPRX_SCRAMBLE_SCRAMB_DIS, FIELD_ON);
	else
		reg_fwr(DPRX_SCRAMBLE_SCRAMB_DIS, FIELD_OFF);
	if ((lane_set & DPCD_ENHANCED_FRAME_EN) != 0u)
		reg_fwr(DPRX_PHY_CTRL_ENHANCE_MODE, FIELD_ON);
	else
		reg_fwr(DPRX_PHY_CTRL_ENHANCE_MODE, FIELD_OFF);
	(void)seq_play(seq_dp_lane_eq_hold, &ln_seq);
	(void)seq_play(seq_dp_lane_base, &ln_seq);
	(void)seq_play(seq_dp_lane_offset, &ln_seq);
	reg_wr(DPRX_VCO_START_LN0_REG, reg_rd(DPRX_BAND_FOUND_LN0_REG));
	reg_wr(DPRX_VCO_START_LN1_REG, reg_rd(DPRX_BAND_FOUND_LN1_REG));
	reg_wr(DPRX_VCO_START_LN2_REG, reg_rd(DPRX_BAND_FOUND_LN2_REG));
	reg_wr(DPRX_VCO_START_LN3_REG, reg_rd(DPRX_BAND_FOUND_LN3_REG));
	eq_adapt(STEPS(EQ_HALF_US));
	adapt_close();
	hal_delay_us(SETTLE_US);
	reg_wr_byte(DPRX_LANE_INPUT,
		    reg_fval(DPRX_LANE_INPUT_INPUT_ON, REG_FMAX(DPRX_LANE_INPUT_INPUT_ON)) |
			    reg_fval(DPRX_LANE_INPUT_SIGDET_ON,
				     REG_FMAX(DPRX_LANE_INPUT_SIGDET_ON)));
	for (p = 0u; p < DPCD_LANES_MAX; p++)
		if ((ln.act & (uint8_t)(1u << p)) != 0u)
			band_fit(p);
	pump_rate();
}

/* the lanes aligned to each other anew */
static void deskew_start(void)
{
	reg_fwr(DPRX_DESKEW_DESKEW_2LCLK_EN, FIELD_OFF);
	reg_fwr(DPRX_DESKEW_INTRA_DESKEW_EN, FIELD_OFF);
	reg_fwr(DPRX_DESKEW_INTRA_DESKEW_EN, FIELD_ON);
	ln.fresh = 1u;
}

void dp_lane_again(void)
{
	(void)seq_play(seq_dp_lane_eq_hold, &ln_seq);
	(void)seq_play(seq_dp_lane_again, &ln_seq);
	(void)seq_play(seq_dp_lane_adapt_off, &ln_seq);
	(void)seq_play(seq_dp_lane_offset, &ln_seq);
	eq_adapt(STEPS(AGAIN_HALF_US));
	(void)seq_play(seq_dp_lane_adapt_off, &ln_seq);
	(void)seq_play(seq_dp_lane_offset, &ln_seq);
	offset_wait();
	(void)seq_play(seq_dp_lane_close, &ln_seq);
	pump_rate();
	deskew_start();
	reg_fwr(DPRX_PHY_CTRL_PHY_DIG_RESET, FIELD_ON);
	reg_fwr(DPRX_PHY_CTRL_PHY_DIG_RESET, FIELD_OFF);
}

void dp_lane_end(void)
{
	deskew_start();
	reg_fwr(DPRX_SCRAMBLE_SCRAMB_DIS, FIELD_OFF);
}

uint8_t dp_lane_cr_ok(void)
{
	uint8_t v = reg_rd(DPRX_TPS_DETECT_REG);

	return logical((uint8_t)(v >> DPRX_TPS_DETECT_TP1_DETECT_LN0_SHIFT));
}

/* the good lanes of this pattern CRC select, every read of them good */
static uint8_t crc_good(void)
{
	uint8_t v = REG_FMAX(DPRX_LANE_ON_CDR_ON);

	wait_long(CRC_US);
	ln.n = (ln.rate == DPCD_LINK_BW_5_4) ? CRC_N_HBR2 : CRC_N;
	for (; ln.n != 0u; ln.n--)
		v &= reg_rd(DPRX_EQ_CRC_CTRL_REG);
	return v;
}

/* the flags of every lane cleared (write 1) */
#define CRC_CLEAR                                                                                \
	(DPRX_EQ_CRC_CTRL_EQ_CRC_CORRECT_LN0_CLEAR | DPRX_EQ_CRC_CTRL_EQ_CRC_CORRECT_LN1_CLEAR | \
	 DPRX_EQ_CRC_CTRL_EQ_CRC_CORRECT_LN2_CLEAR | DPRX_EQ_CRC_CTRL_EQ_CRC_CORRECT_LN3_CLEAR)

/* one pattern CRC check: the good physical lanes, either select is enough */
static uint8_t crc_check(void)
{
	uint8_t v;

	reg_wr_byte(DPRX_EQ_CRC_CTRL, reg_fval(DPRX_EQ_CRC_CTRL_EQ_CRC_EN, FIELD_ON) |
					      reg_fval(DPRX_EQ_CRC_CTRL_EQ_CRC_SEL, FIELD_ON) |
					      CRC_CLEAR);
	v = crc_good();
	reg_wr_byte(DPRX_EQ_CRC_CTRL, reg_fval(DPRX_EQ_CRC_CTRL_EQ_CRC_EN, FIELD_OFF) |
					      reg_fval(DPRX_EQ_CRC_CTRL_EQ_CRC_SEL, FIELD_ON) |
					      CRC_CLEAR);
	reg_wr_byte(DPRX_EQ_CRC_CTRL, reg_fval(DPRX_EQ_CRC_CTRL_EQ_CRC_EN, FIELD_ON) |
					      reg_fval(DPRX_EQ_CRC_CTRL_EQ_CRC_SEL, FIELD_OFF) |
					      CRC_CLEAR);
	v |= crc_good();
	reg_wr_byte(DPRX_EQ_CRC_CTRL, reg_fval(DPRX_EQ_CRC_CTRL_EQ_CRC_EN, FIELD_OFF) |
					      reg_fval(DPRX_EQ_CRC_CTRL_EQ_CRC_SEL, FIELD_OFF) |
					      CRC_CLEAR);
	return v;
}

uint8_t dp_lane_eq_ok(void)
{
	return logical(crc_check());
}

/* the decode error flags of every lane cleared (write 1) */
#define DEC_CLEAR                                                                        \
	(DPRX_LANE_POL_DEC_10B8B_ERR_LN0_CLEAR | DPRX_LANE_POL_DEC_10B8B_ERR_LN1_CLEAR | \
	 DPRX_LANE_POL_DEC_10B8B_ERR_LN2_CLEAR | DPRX_LANE_POL_DEC_10B8B_ERR_LN3_CLEAR)

bool dp_lane_alive(void)
{
	reg_clear(DPRX_DESKEW_LANE_ALIGN);
	ln.n = ALIGN_N;
	while (reg_ftest(DPRX_DESKEW_LANE_ALIGN) == 0u) {
		if (--ln.n == 0u) {
			if (ln.fresh != 0u)
				reg_fwr(DPRX_DESKEW_DESKEW_2LCLK_EN, FIELD_ON);
			return false;
		}
		hal_delay_us(POLL_US);
	}
	ln.fresh = 0u;
	/* a single lane is aligned with noise too: its symbols tell */
	reg_wr(DPRX_LANE_POL_REG, reg_rd(DPRX_LANE_POL_REG) | DEC_CLEAR); /* keeps the P / N swap */
	hal_delay_us(DEC_US);
	return (reg_rd(DPRX_LANE_POL_REG) & ln.act) == 0u;
}
