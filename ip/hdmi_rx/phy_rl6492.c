// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Receiver PHY, RL6492 variant (spec/seq/rx_phy_init.tsv, spec/seq/rx_phy_lock.tsv,
 * band rows spec/video/band_rows.tsv). Only writer of the RXPHY_* registers. Every byte comes from
 * the spec: the fixed runs are step tables (spec/seq/tables.tsv, the rows of these two files,
 * generated into chip/rl6492/seq_tables.c), the band-dependent bytes come from the band row of this
 * band (generated into chip/rl6492/rxphy_bands.c) as table parameters or direct writes. Rows below
 * RXPHY_ROW_ANALOG_FIRST lock on the CMU (digital CDR) path; rows from it (200.0 MHz, band_cols.tsv
 * path ANALOG) take the analog-CDR bytes of rxphy_analog over the row (the end state of the lock;
 * belief: read them at 209.32 MHz with lane-0 errors, until L16 / L2c). On that
 * path the lock runs procedure F of spec/seq/rx_phy_lock.tsv (VCO band fine tune, doubled charge
 * pump, loop close): without it the VCO stayed on the CMU-path band 0x40 and 209.25 MHz never
 * locked (band5-2026-12-13: E_CDR, data lanes 118-121 vs clock 133). Band rows are whole
 * bytes: the first write of every band-row register in one lock writes the full byte (recovery rule
 * design:rx-rules whole band rows, spec/seq/rx_phy_lock.tsv).
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "chip_learn_grid.h"
#include "chip_rxphy.h"
#include "chip_seq.h"
#include "hal/delay.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/clkdet.h"
#include "ip/hdmi_rx/phy.h"
#include "lib/cdr_learn.h"
#include "lib/seq.h"
#include "lib/tmds_rate.h"

/* the 150 / 360 / 150 / 290 / 300 us minimum waits of the lock run as one tick (1 ms) */
#define T_TICK_MS 1u
/*
 * minimum waits of the loop close of procedure F (spec/seq/rx_phy_lock.tsv steps 109-110,
 * enough for the analog-path locks at 200-267 MHz; the hardware minimum is not
 * measured): busy waits (hal_delay_us(), calibrated against Timer2), as short as the reference's
 */
#define T_ICP_DOUBLE_US 25u /* doubled charge pump before the loop close */
#define T_LOOP_CLOSE_US 80u /* loop closed before the charge pump goes back */

/* phases of hdmirx_phy_lock_step (numbering) */
#define PH_ROWS   0u /* band row, equaliser start values, offset calibration */
#define PH_FLD    1u /* frequency lock */
#define PH_CMU_ON 2u /* CMU on */
#define PH_ADAPT  3u /* adaptation window */
#define PH_END    4u /* end writes and read-back */
#define PH_FINE   5u /* analog-CDR path: procedure F, auto band and open loop, VCO count started */
#define PH_BAND   6u /* analog-CDR path: VCO count of the auto band, neighbour band counted next */
#define PH_NEXT   7u /* analog-CDR path: VCO count of the neighbour band, the closer band chosen */
#define PH_LOOP   8u /* analog-CDR path: detector back, loop close, charge pump back */
#define PH_FAILED 9u

/* phases of hdmirx_phy_retrig_step (numbering; spec/seq/rx_phy_retrig.tsv) */
#define RT_IDLE   0u
#define RT_KOFS   1u /* K-offset restart */
#define RT_LOAD   2u /* DFE load, analog bytes, CDR release, window */
#define RT_FREEZE 3u /* freeze after the window */

/* step-table parameters: rx_cmu and rx_cdr use one slot each (slot 0) */
#define RXPHY_PARAMS SEQ_RX_CDR_NPARAMS

/*
 * One part (MASK, ON or OFF) of the count enables of lanes 0-3 in RXPHY_ERRCNT_KP;
 * the one lane list serves the mask and both values, so they cannot drift apart
 */
#define ERRCNT_ENABLES(part)                                                         \
	(RXPHY_ERRCNT_KP_ERRCNT_EN_L0_##part | RXPHY_ERRCNT_KP_ERRCNT_EN_L1_##part | \
	 RXPHY_ERRCNT_KP_ERRCNT_EN_L2_##part | RXPHY_ERRCNT_KP_ERRCNT_EN_L3_##part)

/* (key P1D.4B-P1D.4E): the low byte of the count of lanes 0-3 */
static const uint16_t phy_err_low[HDMIRX_PHY_ERR_LANES] = {
	RXPHY_ERRCNT_L0_REG,
	RXPHY_ERRCNT_L1_REG,
	RXPHY_ERRCNT_L2_REG,
	RXPHY_ERRCNT_L3_REG,
};

/* phy_err_hi width of the high bits of one lane (lane 0 at the top, the next below) */
#define ERR_HI_STEP \
	(RXPHY_ERRCNT_HI_REG_ER_COUNT_RO_L0_SHIFT - RXPHY_ERRCNT_HI_REG_ER_COUNT_RO_L1_SHIFT)

static struct {
	struct seq_ctx seq;
	uint8_t params[RXPHY_PARAMS];
	uint8_t phase;
	uint8_t band;
	uint8_t vco_band;    /* VCO band of procedure F (analog-CDR path) */
	uint8_t vco_next;    /* neighbour band procedure F counts (tmds_vco_next()) */
	uint16_t vco_count;  /* VCO count of the auto band (TMDS_VCO_NO_COUNT: none ready) */
	uint16_t tmds_count; /* detector count of the stable TMDS clock (hdmirx_phy_lock_begin()) */
	uint8_t err;
	bool retried;
	bool readapt;     /* a level-1 adaptation window is open (hdmirx_phy_readapt_step()) */
	uint8_t rt;       /* RT_* phase of a re-trigger */
	uint8_t rt_flags; /* HDMIRX_RETRIG_* of that re-trigger */
	struct rxphy_knobs knobs; /* knobs of that re-trigger (icp also when it writes none) */
} XDATA rxphy;

/*
 * Knob values of the learning grid (design:cdr-learning, spec/chip/rl6492/learn_grid.tsv
 * until L16): a row is the charge pump code (analog-CDR path) or the CDR gain KP (CMU path), a
 * column the equaliser start value. Values and shape come from the _lo / _mid / _hi rows of that
 * table (gen_consts); the assert below ties the shape to LEARN_GRID_SIDE
 */
static const uint8_t
	CODE rxphy_grid_icp[] = { CHIP_LEARN_ICP_LO, CHIP_LEARN_ICP_MID, CHIP_LEARN_ICP_HI };
static const uint8_t
	CODE rxphy_grid_kp[] = { CHIP_LEARN_KP_LO, CHIP_LEARN_KP_MID, CHIP_LEARN_KP_HI };
static const uint8_t
	CODE rxphy_grid_le[] = { CHIP_LEARN_LE_LO, CHIP_LEARN_LE_MID, CHIP_LEARN_LE_HI };
STATIC_ASSERT(sizeof(rxphy_grid_icp) == LEARN_GRID_SIDE &&
		      sizeof(rxphy_grid_kp) == LEARN_GRID_SIDE &&
		      sizeof(rxphy_grid_le) == LEARN_GRID_SIDE,
	      "one knob value per grid row / column");

/**
 * hdmirx_phy_init() - bias, digital part and port set-up of the receiver PHY
 *
 * See spec/seq/rx_phy_init.tsv (step table rx_phy_init): terminations referenced to 3.3 V,
 * bandgap and bias, clock detect from the comparator, port 0 in HDMI mode, straight lane order, no
 * P/N swap, clock-lane receiver on, CMU reference = TMDS clock, offset calibration idle,
 * termination level, lane and CDR resets released, ready signals manual, P/N short guard on.
 * Terminations stay off (hdmirx_phy_term()). Call once after chip_pwr_up_step(CHIP_PWR_HDMI_RX)
 * returned STEP_DONE.
 *
 * Context: main.
 */
void hdmirx_phy_init(void)
{
	(void)seq_play(seq_rx_phy_init, &rxphy.seq);
}

/**
 * hdmirx_phy_term() - switch the input terminations of the four TMDS lanes
 * @on: true = terminations on (the source sees a sink), false = off
 *
 * See spec/seq/rx_phy_init.tsv. Context: main.
 */
void hdmirx_phy_term(bool on)
{
	reg_upd(RXPHY_TERM_P0_REG, RXPHY_TERM_P0_EN_MASK,
		on ? RXPHY_TERM_P0_EN_ALL_ON : RXPHY_TERM_P0_EN_OFF);
}

/**
 * hdmirx_phy_lock_begin() - start the lock of the PHY on one band row
 * @band: band row of lib/tmds_rate (tmds_band()), 0 .. CHIP_TMDS_BANDS - 1
 * @tmds_count: detector count of the stable TMDS clock that chose @band (not 0): procedure F
 *	of the analog-CDR path compares the VCO count with it (spec/seq/rx_phy_lock.tsv 108e)
 *
 * See spec/seq/rx_phy_lock.tsv (step table rx_lock_begin): CMU off with the P/N guard, lane
 * receivers on, bias filter on (45 us busy), CDR enables lane by lane, guard off. A band outside
 * the table makes the next hdmirx_phy_lock_step() fail with E_PHY.
 *
 * Context: main.
 */
void hdmirx_phy_lock_begin(uint8_t band, uint16_t tmds_count)
{
	rxphy.band = band;
	rxphy.tmds_count = tmds_count;
	rxphy.retried = false;
	rxphy.readapt = false;
	rxphy.rt = RT_IDLE;
	rxphy.err = E_OK;
	rxphy.phase = PH_ROWS;
	if (band >= CHIP_TMDS_BANDS) {
		rxphy.err = E_PHY;
		rxphy.phase = PH_FAILED;
		return;
	}
	(void)seq_play(seq_rx_lock_begin, &rxphy.seq);
}

/* equaliser start values of the band row, the three data lanes */
static void rxphy_le_start(const struct rxphy_band CODE *b)
{
	reg_wr(RXPHY_DFE_L0_LE_INIT_REG, b->le_start);
	reg_wr(RXPHY_DFE_L1_LE_INIT_REG, b->le_start);
	reg_wr(RXPHY_DFE_L2_LE_INIT_REG, b->le_start);
}

/*
 * See spec/seq/rx_phy_lock.tsv. CDR path and CMU set-up with the divider of the band row
 * (table rx_cmu), the frequency-lock dividers, rate and CMU dividers of the band row (one band's
 * run of these steps), CDR gain of the band row, ready signals and lane resets (table rx_cdr),
 * equaliser start values of the band row, tap start values and offset calibration trigger (table
 * rx_eq)
 */
static void rxphy_rows(const struct rxphy_band CODE *b)
{
	rxphy.params[SEQ_RX_CMU_P_CMU_DIV] = b->cmu_div;
	seq_start(&rxphy.seq);
	(void)seq_run(seq_rx_cmu, rxphy.params, &rxphy.seq);
	reg_wr(RXPHY_FLD_REF_DIV_REG, b->fld_ref_div);
	reg_wr(RXPHY_FLD_CDR_DIV_REG, b->fld_cdr_div);
	reg_wr(RXPHY_RATE_SEL_REG, b->cdr_rate);
	reg_wr(RXPHY_CMU_DIV_REG, b->cmu_div);
	reg_wr(RXPHY_CMU_PREDIV_REG, b->cmu_prediv);
	reg_wr(RXPHY_CMU_DIVN_REG, b->cmu_divn);
	rxphy.params[SEQ_RX_CDR_P_KP] = b->kp;
	seq_start(&rxphy.seq);
	(void)seq_run(seq_rx_cdr, rxphy.params, &rxphy.seq);
	rxphy_le_start(b);
	(void)seq_play(seq_rx_eq, &rxphy.seq);
}

/* true = the band row of this lock runs on the analog-CDR path (band_cols.tsv path ANALOG) */
static bool rxphy_on_analog(void)
{
	return rxphy.band >= RXPHY_ROW_ANALOG_FIRST;
}

/**
 * hdmirx_phy_on_analog() - tell the CDR path of the band row of this lock
 *
 * The receiver service asks it after a lane-check loss (design:cdr-learning): a loss on the
 * analog-CDR path is a bad first second of that row.
 *
 * Context: main, after hdmirx_phy_lock_begin().
 * Return: true when the row runs on the analog-CDR path (band_cols.tsv path ANALOG).
 */
bool hdmirx_phy_on_analog(void)
{
	return rxphy_on_analog();
}

/**
 * hdmirx_phy_cdr_path() - CDR path and VCO band of this lock, for the DEBUG read-out
 *
 * Context: main, after hdmirx_phy_lock_step() returned STEP_DONE.
 * Return: 0 on the CMU path, else HDMIRX_PHY_PATH_ANALOG | the VCO band procedure F chose.
 */
uint8_t hdmirx_phy_cdr_path(void)
{
	if (!rxphy_on_analog())
		return 0u;
	return (uint8_t)(HDMIRX_PHY_PATH_ANALOG | rxphy.vco_band);
}

/*
 * End state of the lock (band_rows.tsv column analog, belief until L16 / L2c): the analog-CDR
 * bytes over the row under their masks; the VCO band field stays (the lock's result)
 */
static void rxphy_analog_over(void)
{
	const struct rxphy_check CODE *c;
	uint8_t i;

	for (i = 0u; i < RXPHY_ANALOG_ROWS; i++) {
		c = &rxphy_analog[i];
		reg_upd(RXPHY_PAGE | c->reg, c->rw_mask, c->value);
	}
}

/* row-check mask without the bits the analog-CDR path owns (whole mask on the CMU path) */
static uint8_t rxphy_cmu_mask(const struct rxphy_check CODE *c)
{
	uint8_t mask = c->rw_mask;
	uint8_t i;

	if (!rxphy_on_analog())
		return mask;
	for (i = 0u; i < RXPHY_ANALOG_ROWS; i++) {
		if (rxphy_analog[i].reg == c->reg)
			mask &= (uint8_t)~rxphy_analog[i].rw_mask;
	}
	/*
	 * the VCO band is procedure F's result on this path (band_rows.tsv analog "code"), checked
	 * against rxphy.vco_band in rxphy_row_ok; band5-2026-12-13: the CMU value 0x40 in
	 * the check gave E_PHY_ROW at 209.25 MHz
	 */
	if (c->reg == (uint8_t)RXPHY_VCO_BAND_REG)
		mask &= (uint8_t)~RXPHY_VCO_BAND_BAND_MASK;
	return mask;
}

/* true = a register reads value under its rw mask */
static bool rxphy_reads(uint16_t reg, uint8_t rw_mask, uint8_t value)
{
	return (reg_rd(reg) & rw_mask) == (value & rw_mask);
}

/* true = the whole band row (and the analog-CDR bytes) reads back as written */
static bool rxphy_row_ok(const struct rxphy_band CODE *b)
{
	const struct rxphy_check CODE *c;
	uint8_t i;

	for (i = 0u; i < RXPHY_CHECK_ROWS; i++) {
		c = &rxphy_row_check[i];
		if (!rxphy_reads(RXPHY_PAGE | c->reg, rxphy_cmu_mask(c), c->value))
			return false;
	}
	for (i = 0u; rxphy_on_analog() && i < RXPHY_ANALOG_ROWS; i++) {
		c = &rxphy_analog[i];
		if (!rxphy_reads(RXPHY_PAGE | c->reg, c->rw_mask, c->value))
			return false;
	}
	if (rxphy_on_analog() && reg_frd(RXPHY_VCO_BAND_BAND) != rxphy.vco_band)
		return false;
	return rxphy_reads(RXPHY_CMU_DIVN_REG, RXPHY_BAND_CMU_DIVN_RW, b->cmu_divn) &&
	       rxphy_reads(RXPHY_CMU_DIV_REG, RXPHY_BAND_CMU_DIV_RW, b->cmu_div) &&
	       rxphy_reads(RXPHY_CMU_PREDIV_REG, RXPHY_BAND_CMU_PREDIV_RW, b->cmu_prediv) &&
	       rxphy_reads(RXPHY_FLD_REF_DIV_REG, RXPHY_BAND_FLD_REF_DIV_RW, b->fld_ref_div) &&
	       rxphy_reads(RXPHY_FLD_CDR_DIV_REG, RXPHY_BAND_FLD_CDR_DIV_RW, b->fld_cdr_div) &&
	       rxphy_reads(RXPHY_RATE_SEL_REG, RXPHY_BAND_CDR_RATE_RW, b->cdr_rate) &&
	       rxphy_reads(RXPHY_KP_L0_REG, RXPHY_BAND_KP_RW, b->kp) &&
	       rxphy_reads(RXPHY_DFE_L0_LE_INIT_REG, RXPHY_BAND_LE_START_RW, b->le_start);
}

/* end writes (table rx_lock_end) and read-back; one rewrite, then E_PHY_ROW */
static uint8_t rxphy_end_step(const struct rxphy_band CODE *b)
{
	(void)seq_play(seq_rx_lock_end, &rxphy.seq);
	if (rxphy_on_analog())
		rxphy_analog_over();
	if (rxphy_row_ok(b))
		return STEP_DONE;
	if (!rxphy.retried) {
		rxphy.retried = true;
		rxphy.phase = PH_ROWS;
		return T_TICK_MS;
	}
	rxphy.err = E_PHY_ROW;
	rxphy.phase = PH_FAILED;
	return STEP_FAIL;
}

/*
 * analog-CDR path: the path bytes of the reference before the frequency lock runs, then the FLD
 * reset again (spec/seq/rx_phy_lock.tsv steps 103a-103f; table rx_fld wrote the CMU-path bytes)
 */
static void rxphy_analog_fld(void)
{
	reg_wr(RXPHY_CDR_PATH_REG,
	       RXPHY_CDR_PATH_LANE_EN_ON | RXPHY_CDR_PATH_ANALOG_CDR_ON |
		       RXPHY_CDR_PATH_CK_DATA_MANUAL_EN_OFF | RXPHY_CDR_PATH_CK_DATA_MANUAL_ON |
		       RXPHY_CDR_PATH_CK_EQ_MANUAL_EN_OFF | RXPHY_CDR_PATH_CK_EQ_MANUAL_ON);
	reg_wr(RXPHY_RESET_REG,
	       RXPHY_RESET_RST_N_L0_RUN | RXPHY_RESET_RST_N_L1_RUN | RXPHY_RESET_RST_N_L2_RUN |
		       RXPHY_RESET_RST_N_L3_RUN | RXPHY_RESET_CDR_RST_N_L0_RESET |
		       RXPHY_RESET_CDR_RST_N_L1_RUN | RXPHY_RESET_CDR_RST_N_L2_RUN |
		       RXPHY_RESET_CDR_RST_N_L3_RESET);
	reg_fwr_rt(RXPHY_CDR_LOOP_CP_CURRENT, RXPHY_CDR_LOOP_CP_CURRENT_AT_B4A);
	reg_upd(RXPHY_FLD_CTRL4_REG,
		RXPHY_FLD_CTRL4_FLD_RST_N_MASK | RXPHY_FLD_CTRL4_FSM_RST_N_MASK,
		RXPHY_FLD_CTRL4_FLD_RST_N_RESET | RXPHY_FLD_CTRL4_FSM_RST_N_RESET);
	reg_upd(RXPHY_FLD_CTRL4_REG,
		RXPHY_FLD_CTRL4_FLD_RST_N_MASK | RXPHY_FLD_CTRL4_FSM_RST_N_MASK,
		RXPHY_FLD_CTRL4_FLD_RST_N_RUN | RXPHY_FLD_CTRL4_FSM_RST_N_RUN);
}

/* manual VCO band (whole byte, rule M1B.BANDROW): wide-temperature mode and band */
static void rxphy_vco_band(uint8_t band)
{
	reg_wr(RXPHY_VCO_BAND_REG,
	       RXPHY_VCO_BAND_WIDE_TEMP_ON | reg_fval_rt(RXPHY_VCO_BAND_BAND, band));
}

/*
 * procedure F, first part (spec/seq/rx_phy_lock.tsv steps 107-108f): clock out, the band the FLD
 * auto mode found as the manual band, loop open, the detector counts the VCO
 */
static void rxphy_fine_begin(void)
{
	reg_fwr_name(RXPHY_READY_CLK_CLK_OUT_MANUAL, RXPHY_READY_CLK_CLK_OUT_MANUAL_ON);
	rxphy.vco_band = reg_frd(RXPHY_VCO_BAND_RD_BAND);
	rxphy_vco_band(rxphy.vco_band);
	reg_fwr_name(RXPHY_FLD_CTRL0_AUTO, RXPHY_FLD_CTRL0_AUTO_OFF);
	reg_upd(RXPHY_ADAPT_CTRL_REG,
		RXPHY_ADAPT_CTRL_CP_MANUAL_MASK | RXPHY_ADAPT_CTRL_ADAPT_MANUAL_MASK,
		RXPHY_ADAPT_CTRL_CP_MANUAL_OFF | RXPHY_ADAPT_CTRL_ADAPT_MANUAL_ON);
	hdmirx_clkdet_vco_begin();
}

/* procedure F, the chosen band: manual band, the detector counts the TMDS clock again */
static void rxphy_fine_set(uint8_t band)
{
	rxphy.vco_band = band;
	rxphy_vco_band(band);
	hdmirx_clkdet_vco_end();
}

/*
 * procedure F, the count of the auto band (spec/seq/rx_phy_lock.tsv 108h): when it is off the
 * TMDS count, the neighbour band towards it is counted too (true); else the band is chosen now
 * (false): the auto band, or one up without a count, as the reference
 */
static bool rxphy_fine_count(void)
{
	rxphy.vco_count = hdmirx_clkdet_vco_count();
	rxphy.vco_next = tmds_vco_next(rxphy.vco_band, rxphy.vco_count, rxphy.tmds_count,
				       RXPHY_VCO_BAND_BAND_MASK >> RXPHY_VCO_BAND_BAND_SHIFT);
	if (rxphy.vco_count == TMDS_VCO_NO_COUNT || rxphy.vco_next == rxphy.vco_band) {
		rxphy_fine_set(rxphy.vco_next);
		return false;
	}
	rxphy_vco_band(rxphy.vco_next);
	hdmirx_clkdet_vco_begin(); /* a new count on the neighbour band */
	return true;
}

/* charge pump doubled for the locking range, at most the field maximum */
static void rxphy_icp_double(void)
{
	uint8_t icp = (uint8_t)(RXPHY_CDR_LOOP_CP_CURRENT_AT_B4A << 1);

	if (icp > (RXPHY_CDR_LOOP_CP_CURRENT_MASK >> RXPHY_CDR_LOOP_CP_CURRENT_SHIFT))
		icp = RXPHY_CDR_LOOP_CP_CURRENT_MASK >> RXPHY_CDR_LOOP_CP_CURRENT_SHIFT;
	reg_fwr_rt(RXPHY_CDR_LOOP_CP_CURRENT, icp);
}

/*
 * procedure F and the loop close: the 300 us counts wait a tick each; the 25 and 80 us waits of
 * the loop close are busy waits (spec/seq/rx_phy_lock.tsv 109-110), as the reference; the 80 us
 * wait after the charge pump goes back (111) stays a tick
 */
static uint8_t rxphy_fine_step(void)
{
	switch (rxphy.phase) {
	case PH_FINE:
		rxphy_fine_begin();
		rxphy.phase = PH_BAND;
		return T_TICK_MS; /* VCO count, 300 us */
	case PH_BAND:
		rxphy.phase = rxphy_fine_count() ? PH_NEXT : PH_LOOP;
		return T_TICK_MS; /* the neighbour's VCO count or one TMDS count, 300 us */
	case PH_NEXT:
		rxphy_fine_set(tmds_vco_pick(rxphy.vco_band, rxphy.vco_count, rxphy.vco_next,
					     hdmirx_clkdet_vco_count(), rxphy.tmds_count));
		rxphy.phase = PH_LOOP;
		return T_TICK_MS; /* one TMDS count, 300 us */
	case PH_LOOP:
		hdmirx_clkdet_vco_restore();
		rxphy_icp_double();
		hal_delay_us(T_ICP_DOUBLE_US);
		reg_fwr_name(RXPHY_ADAPT_CTRL_CP_MANUAL, RXPHY_ADAPT_CTRL_CP_MANUAL_ON);
		hal_delay_us(T_LOOP_CLOSE_US);
		reg_fwr_rt(RXPHY_CDR_LOOP_CP_CURRENT, RXPHY_CDR_LOOP_CP_CURRENT_AT_B4A);
		rxphy.phase = PH_ADAPT;
		return T_TICK_MS; /* 80 us after the charge pump goes back (111), one tick */
	default: /* unreachable: hdmirx_phy_lock_step() sends only PH_FINE .. PH_LOOP here */
		rxphy.phase = PH_FAILED;
		return STEP_FAIL;
	}
}

/**
 * hdmirx_phy_lock_step() - one step of the PHY lock begun by hdmirx_phy_lock_begin()
 *
 * See spec/seq/rx_phy_lock.tsv. Five phases: band row and equaliser start values with offset
 * calibration, frequency lock (table rx_fld), CMU on (rx_cmu_on, CMU path only), adaptation
 * window (rx_adapt), end writes and read-back of the band row. On the analog-CDR path (rows from
 * RXPHY_ROW_ANALOG_FIRST) the analog bytes go over the row after the row writes and after the end
 * writes, and read back with it. The 150 / 360 / 150 / 290 us waits between the phases are
 * minimums and run as one tick each.
 *
 * Context: main (INTERFACES L6).
 * Return: STEP_DONE when locked, 1..STEP_WAIT_MAX = call again after that many ms, STEP_FAIL =
 * failed (hdmirx_phy_error() gives E_PHY or E_PHY_ROW).
 */
uint8_t hdmirx_phy_lock_step(void)
{
	const struct rxphy_band CODE *b;

	if (rxphy.phase >= PH_FAILED) {
		if (rxphy.err == E_OK)
			rxphy.err = E_PHY;
		return STEP_FAIL;
	}
	b = &rxphy_bands[rxphy.band];
	switch (rxphy.phase) {
	case PH_ROWS:
		rxphy_rows(b);
		if (rxphy_on_analog())
			rxphy_analog_over();
		rxphy.phase = PH_FLD;
		return T_TICK_MS; /* offset calibration, 150 us */
	case PH_FLD:
		(void)seq_play(seq_rx_fld, &rxphy.seq);
		/* CMU on is the CMU path only: the analog path runs procedure F instead */
		rxphy.phase = PH_CMU_ON;
		if (rxphy_on_analog()) {
			rxphy_analog_fld();
			rxphy.phase = PH_FINE;
		}
		return T_TICK_MS; /* VCO settle, 360 us */
	case PH_CMU_ON:
		(void)seq_play(seq_rx_cmu_on, &rxphy.seq);
		rxphy.phase = PH_ADAPT;
		return T_TICK_MS; /* CMU settle, 150 us */
	case PH_ADAPT:
		/* analog-CDR path: clock-lane data and equaliser manual enables on */
		if (rxphy_on_analog())
			reg_wr(RXPHY_CDR_PATH_REG, RXPHY_CDR_PATH_LANE_EN_ON |
							   RXPHY_CDR_PATH_ANALOG_CDR_ON |
							   RXPHY_CDR_PATH_CK_DATA_MANUAL_EN_ON |
							   RXPHY_CDR_PATH_CK_DATA_MANUAL_ON |
							   RXPHY_CDR_PATH_CK_EQ_MANUAL_EN_ON |
							   RXPHY_CDR_PATH_CK_EQ_MANUAL_ON);
		(void)seq_play(seq_rx_adapt, &rxphy.seq);
		rxphy.phase = PH_END;
		return T_TICK_MS; /* adaptation window, 290 us */
	case PH_END:
		return rxphy_end_step(b);
	default: /* PH_FINE .. PH_LOOP: analog-CDR path */
		return rxphy_fine_step();
	}
}

/**
 * hdmirx_phy_readapt_step() - level-1 re-adaptation of the locked band (step function)
 *
 * See spec/seq/rx_phy_lock.tsv (design:readapt-timing): the first call writes the equaliser
 * start values of the band row, the tap start values and their load strobe (table rx_eq_reload) and
 * opens the adaptation window (rx_adapt_window); the call after the window (290 us) freezes it
 * again (rx_eq_frozen). No lane reset and no CDR, FLD or CMU step: the picture stays shown. Call
 * only on a band locked by hdmirx_phy_lock_step(); hdmirx_phy_lock_begin() drops an open window
 * (the lock opens and freezes it itself).
 *
 * Context: main.
 * Return: T_TICK_MS after the first call (call again after it), STEP_DONE after the second.
 */
uint8_t hdmirx_phy_readapt_step(void)
{
	if (rxphy.readapt) {
		(void)seq_play(seq_rx_eq_frozen, &rxphy.seq);
		rxphy.readapt = false;
		return STEP_DONE;
	}
	rxphy_le_start(&rxphy_bands[rxphy.band]);
	(void)seq_play(seq_rx_eq_reload, &rxphy.seq);
	(void)seq_play(seq_rx_adapt_window, &rxphy.seq);
	rxphy.readapt = true;
	return T_TICK_MS; /* adaptation window, 290 us */
}

/* the knob whole bytes (M1B.BANDROW learning exception) */
static void rxphy_knobs_wr(const struct rxphy_knobs XDATA *k)
{
	reg_wr(RXPHY_KP_L0_REG, k->kp);
	reg_wr(RXPHY_KP_L1_REG, k->kp);
	reg_wr(RXPHY_KP_L2_REG, k->kp);
	reg_fwr_rt(RXPHY_CDR_LOOP_CP_CURRENT, k->icp);
	reg_wr(RXPHY_DFE_L0_LE_INIT_REG, k->le_start);
	reg_wr(RXPHY_DFE_L1_LE_INIT_REG, k->le_start);
	reg_wr(RXPHY_DFE_L2_LE_INIT_REG, k->le_start);
}

/* re-trigger: digital CDR reset (table rx_cdr_rst); the K-offset step is next */
static void rxphy_retrig_reset(uint8_t flags)
{
	rxphy.rt_flags = flags;
	rxphy.readapt = false;
	(void)seq_play(seq_rx_cdr_rst, &rxphy.seq);
	rxphy.rt = RT_KOFS;
}

/**
 * hdmirx_phy_retrig_begin() - start a CDR re-trigger RETRIG of the locked band
 * @k: knob whole bytes to write first, or NULL = the bytes as they stand (LAB C5 34)
 * @flags: HDMIRX_RETRIG_KEEP_ADAPT, HDMIRX_RETRIG_SKIP_KOFS (other bits ignored)
 *
 * See spec/seq/rx_phy_retrig.tsv steps 1 and 3 (design:cdr-learning, one routine for the learning,
 * level 2 and LAB C5 34): digital CDR reset (table rx_cdr_rst), then the knob bytes.
 * hdmirx_phy_retrig_step() runs the rest. The analog loop open / close (procedure F) are not in the
 * spec yet: on the analog-CDR path the analog bytes go over the row again after the DFE
 * load, and the charge pump code of this re-trigger (@k, or the one that stood at the call: a LAB
 * C5 35 write) goes over them again, so the analog bytes never undo the knob that is scored
 *. Call only on a band locked by hdmirx_phy_lock_step(), with the picture parked.
 *
 * Context: main.
 */
void hdmirx_phy_retrig_begin(const struct rxphy_knobs XDATA *k, uint8_t flags) BANKED
{
	if (!k) {
		/* the charge pump code as it stands (a LAB C5 35 write) */
		rxphy.knobs.icp = reg_frd(RXPHY_CDR_LOOP_CP_CURRENT);
		rxphy_retrig_reset(flags);
		return;
	}
	rxphy.knobs.kp = k->kp;
	rxphy.knobs.icp = k->icp;
	rxphy.knobs.le_start = k->le_start;
	rxphy_retrig_reset(flags);
	rxphy_knobs_wr(&rxphy.knobs); /* the knob bytes */
}

/**
 * hdmirx_phy_retrig_cell() - start a re-trigger RETRIG with the knobs of one learning grid cell
 * @cell: grid cell, row-major (row = cell / LEARN_GRID_SIDE, column = cell % LEARN_GRID_SIDE)
 * @flags: as hdmirx_phy_retrig_begin()
 *
 * design:cdr-learning grid: the row is the charge pump code on the analog-CDR path or the CDR gain
 * KP on the CMU path (the path of the locked band row), the column the equaliser start value; the
 * other gain keeps its band-row value. A cell outside the grid (a stale cache entry, safety G9)
 * writes nothing. hdmirx_phy_retrig_step() runs the rest. Call only on a band locked by
 * hdmirx_phy_lock_step(), with the picture parked.
 *
 * Context: main.
 * Return: E_OK, or E_ARG for a cell outside the grid.
 */
uint8_t hdmirx_phy_retrig_cell(uint8_t cell, uint8_t flags) BANKED
{
	struct rxphy_knobs XDATA *k = &rxphy.knobs;
	uint8_t row;

	if (cell >= LEARN_CELLS)
		return E_ARG;
	row = (uint8_t)(cell / LEARN_GRID_SIDE);
	k->kp = rxphy_bands[rxphy.band].kp;
	k->icp = reg_frd(RXPHY_CDR_LOOP_CP_CURRENT);
	if (rxphy_on_analog())
		k->icp = rxphy_grid_icp[row];
	else
		k->kp = rxphy_grid_kp[row];
	k->le_start = rxphy_grid_le[cell % LEARN_GRID_SIDE];
	rxphy_retrig_reset(flags);
	rxphy_knobs_wr(k); /* the knob bytes */
	return E_OK;
}

/* re-trigger: DFE load, analog bytes, CDR release, window; then the freeze */
static uint8_t rxphy_retrig_load(void)
{
	(void)seq_play(seq_rx_dfe_load, &rxphy.seq);
	if (rxphy_on_analog()) {
		rxphy_analog_over();
		reg_fwr_rt(RXPHY_CDR_LOOP_CP_CURRENT, rxphy.knobs.icp);
	}
	(void)seq_play(seq_rx_cdr_rel, &rxphy.seq);
	(void)seq_play(seq_rx_adapt_window, &rxphy.seq);
	rxphy.rt = RT_FREEZE;
	return T_TICK_MS; /* adaptation window, 290 us */
}

/**
 * hdmirx_phy_retrig_step() - one step of the re-trigger begun by hdmirx_phy_retrig_begin()
 *
 * See spec/seq/rx_phy_retrig.tsv steps 4-8: K-offset restart (rx_kofs, 150 us; skipped with
 * HDMIRX_RETRIG_SKIP_KOFS), DFE load 17 -> 00 per lane (rx_dfe_load), CDR release (rx_cdr_rel),
 * adaptation window (rx_adapt_window, 290 us), then frozen (rx_eq_frozen) unless
 * HDMIRX_RETRIG_KEEP_ADAPT. The waits are minimums and run as one tick each.
 *
 * Context: main.
 * Return: 1..STEP_WAIT_MAX = call again after that many ms, STEP_DONE when finished (also when
 * no re-trigger was begun).
 */
uint8_t hdmirx_phy_retrig_step(void) BANKED
{
	switch (rxphy.rt) {
	case RT_KOFS:
		if ((rxphy.rt_flags & HDMIRX_RETRIG_SKIP_KOFS) != 0u)
			return rxphy_retrig_load(); /* K-offset restart skipped (candidate K1) */
		(void)seq_play(seq_rx_kofs, &rxphy.seq);
		rxphy.rt = RT_LOAD;
		return T_TICK_MS; /* offset calibration, 150 us */
	case RT_LOAD:
		return rxphy_retrig_load();
	case RT_FREEZE:
		if ((rxphy.rt_flags & HDMIRX_RETRIG_KEEP_ADAPT) == 0u)
			(void)seq_play(seq_rx_eq_frozen, &rxphy.seq);
		rxphy.rt = RT_IDLE;
		return STEP_DONE;
	default: /* RT_IDLE */
		return STEP_DONE;
	}
}

/**
 * hdmirx_phy_error() - reason of the last STEP_FAIL of hdmirx_phy_lock_step()
 *
 * Context: main.
 * Return: E_PHY (no lock: band outside the table or step out of order), E_PHY_ROW (band row read
 * back wrong after one rewrite), E_OK when no step failed.
 */
uint8_t hdmirx_phy_error(void)
{
	return rxphy.err;
}

/**
 * hdmirx_phy_errors_on() - switch the error counters of the four lanes on or off
 * @on: true = counting (RX_ACTIVE entry, reference build link-quality step), false = off (loss,
 *reference build input loss step)
 *
 * See spec/seq/rx_phy_errcnt.tsv. The four count enables; the dynamic-gain bits of the byte
 * are kept. On the Silma DEBUG image at N30 the byte reads F0 in ACTIVE
 *; the meaning of the enables is belief (spec P1D.49). Context: main.
 */
void hdmirx_phy_errors_on(bool on)
{
	reg_upd(RXPHY_ERRCNT_KP_REG, ERRCNT_ENABLES(MASK),
		on ? ERRCNT_ENABLES(ON) : ERRCNT_ENABLES(OFF));
}

/**
 * hdmirx_phy_errors() - error counts of the four lanes and the BER-timer read-back
 * @lane: HDMIRX_PHY_ERR_WORDS words out: lanes 0-3 (10-bit counts), then the BER timers
 *        (RXPHY_DCDR_TIMER0 high byte, RXPHY_DCDR_TIMER1 low byte; HR2 19-1A export only)
 *
 * See spec/seq/rx_phy_errcnt.tsv (read only): the high bits of all lanes
 * from one byte, the low byte per lane. Context: main, once per LQ_WINDOW_MS window.
 */
void hdmirx_phy_errors(uint16_t XDATA *lane)
{
	uint8_t hi = reg_rd(RXPHY_ERRCNT_HI_REG);
	uint8_t i;

	/* each lane's high bits move to the lane-0 field in turn */
	for (i = 0u; i < HDMIRX_PHY_ERR_LANES; i++) {
		lane[i] = U16(REG_VGET(RXPHY_ERRCNT_HI_REG_ER_COUNT_RO_L0, hi),
			      reg_rd(phy_err_low[i]));
		hi = (uint8_t)(hi << ERR_HI_STEP);
	}
	lane[HDMIRX_PHY_ERR_BER] =
		U16(reg_rd(RXPHY_DCDR_TIMER0_REG), reg_rd(RXPHY_DCDR_TIMER1_REG));
}
