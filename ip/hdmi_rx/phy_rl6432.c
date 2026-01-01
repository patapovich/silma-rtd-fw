// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Receiver PHY, RL6432 variant (spec/first.md "The PHY lock"). Only writer of the RXPHY_*
 * registers, but for the clock detector's input (chip/rl6432/chip.c). Every byte comes from the
 * spec: the steps are the tables of seq/rx_phy_rl6432.tsv, what depends on the clock is a row
 * of spec/chip/rl6432/rxphy_rows.tsv, copied to XDATA as the parameters of these tables. Up to
 * 200 MHz the CMU makes the clock and a digital clock recovery follows the data; above it every
 * data lane has its own VCO (analog clock recovery). From 290 MHz on the
 * equaliser starts twice, the second time from what it found. The PHY gives
 * no status bit to wait for on either way, so the lock always ends; the lane counters of
 * ip/hdmi_rx/mac.c tell whether it holds. The verbs of the link-quality monitor and of the cell
 * search are not here (CHIP_RX_LINK_QUALITY 0).
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "chip_rxphy.h"
#include "chip_seq.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/phy.h"
#include "ip/hdmi_rx/phy_feed.h"
#include "ip/hdmi_rx/port3.h" /* RX_PORT3, RX_BANKED: this file is also compiled for port D3 */
#include "lib/seq.h"

/*
 * minimum waits, whole ticks. The factory firmware waits less: 0.13 ms
 * for the offsets, 0.3 for the VCO, 20 to 70 us for the steps of the analog loop
 */
#define T_OFSCAL_MS 2u
#define T_VCO_MS    3u
#define T_CMU_MS    2u
#define T_ADAPT_MS  3u
#define T_LOOP_MS   1u
#define T_RECORD_MS 1u /* 0.13 ms */

/* phases of hdmirx_phy_lock_step (numbering) */
#define PH_SETUP     0u /* rate, dividers, equaliser, offset calibration */
#define PH_FLD       1u /* frequency lock detector */
#define PH_CMU_ON    2u
#define PH_ADAPT     3u /* clock out, loops of the adaptation */
#define PH_END       4u
#define PH_ANA_OPEN  5u /* analog way: loops off, offsets calibrated again */
#define PH_ANA_WIDE  6u /* the bands taken, wide locking range */
#define PH_ANA_CLOSE 7u /* loops closed on the data */
#define PH_ANA_LOOP  8u /* usual loop */
#define PH_FAILED    9u
#define PH_ANA_REC   10u /* analog way from 290 MHz: limits of the adaptation recorded */
#define PH_ANA_FEED  11u /* and taken as start values of the taps */

/* from this clock on the lanes have their own VCOs */
#define ANALOG_FROM_100KHZ 2000u
/* the loop that stops after the lock */
#define ADAPT_ONCE 0x40u

/* start value of the servo; another one for an offset far from the middle */
#define SERVO_MID  0x90u
#define SERVO_LOW  0x88u /* belief: no lane was that far off */
#define SERVO_HIGH 0x98u /* belief */
#define OFS_LOW    0x08u /* belief: the edges between the three */
#define OFS_HIGH   0x18u /* belief */
/* bits 4:0 of the six, compares them; the same place in every lane */
#define OFS_M (RXPHY_OFS_L0_OFS_MASK >> 1)
/* the loop's charge pump code is in the low half, its double for a while */
#define LOOP_PUMP_M 0x0Fu

/* parameters of the table rx_ana_servo, in the bytes of the row the table rx_lock is done with */
STATIC_ASSERT(SEQ_RX_ANA_SERVO_NPARAMS <= RXPHY_ROW_ADAPT, "the slots of the servo fit the row");

static struct {
	struct seq_ctx seq;
	uint8_t row[RXPHY_ROW_BYTES];
	uint8_t phase;
	bool analog;
	uint8_t vco;  /* analog way: the VCO band of lane 0 */
	uint8_t loop; /* analog way: loop of the clock recovery (RXPHY_ROW_LOOP) */
	bool feed;    /* analog way: the equaliser starts twice */
} XDATA rxphy;

/**
 * hdmirx_phy_init() - port in HDMI mode, bias, termination level, clock lane on
 *
 * See seq/rx_phy_rl6432.tsv. Terminations stay off (hdmirx_phy_term()). Call once after
 * chip_pwr_up_step(CHIP_PWR_HDMI_RX) returned STEP_DONE.
 *
 * Context: main.
 */
void hdmirx_phy_init(void) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_phy_init();
		return;
	}
	(void)seq_play(seq_rx_phy_init, &rxphy.seq);
}

/**
 * hdmirx_phy_term() - switch the input terminations of the four TMDS lanes
 * @on: true = terminations on (the source sees a sink), false = off
 *
 * Context: main.
 */
void hdmirx_phy_term(bool on) RX_BANKED
{
	if (RX_PORT3) {
		hdmirx3_phy_term(on);
		return;
	}
	reg_upd(RXPHY_TERM_REG, RXPHY_TERM_EN_MASK, on ? RXPHY_TERM_EN_ALL_ON : RXPHY_TERM_EN_OFF);
}

/* the lowest clock of every row, as lib/tmds_rate.c has it */
static const uint16_t CODE rxphy_from[CHIP_TMDS_BANDS] = CHIP_TMDS_BAND_LO_100KHZ;

/**
 * hdmirx_phy_lock_begin() - start the lock of the PHY on one row
 * @band: row of lib/tmds_rate (tmds_band()), 0 .. CHIP_TMDS_BANDS - 1
 * @tmds_count: detector count of the clock, not used: this PHY finds its VCO band by itself
 *
 * CMU off, lanes on one after the other, loop of the way. A row outside the table makes the next
 * hdmirx_phy_lock_step() fail with E_PHY.
 *
 * Context: main.
 */
void hdmirx_phy_lock_begin(uint8_t band, uint16_t tmds_count) RX_BANKED
{
	uint8_t i;

	if (RX_PORT3) {
		hdmirx3_phy_lock_begin(band, tmds_count);
		return;
	}
	(void)tmds_count;
	rxphy.phase = PH_FAILED;
	if (band >= CHIP_TMDS_BANDS)
		return;
	rxphy.phase = PH_SETUP;
	rxphy.analog = rxphy_from[band] >= ANALOG_FROM_100KHZ;
	rxphy.feed = rxphy_from[band] >= CHIP_TMDS_FEED_100KHZ;
	for (i = 0u; i < RXPHY_ROW_BYTES; i++)
		rxphy.row[i] = rxphy_rows[band][i];
	rxphy.loop = rxphy.row[RXPHY_ROW_LOOP];
	if (rxphy.analog)
		(void)seq_play(seq_rx_way_ana, &rxphy.seq);
	else
		(void)seq_play(seq_rx_way_cmu, &rxphy.seq);
}

/**
 * hdmirx_phy_on_analog() - tell the way of the clock recovery of this lock
 *
 * Context: main, after hdmirx_phy_lock_begin().
 * Return: true when every data lane has its own VCO.
 */
bool hdmirx_phy_on_analog(void) RX_BANKED
{
	if (RX_PORT3)
		return hdmirx3_phy_on_analog();
	return rxphy.analog;
}

/**
 * hdmirx_phy_cdr_path() - way and VCO band of this lock, for the DEBUG read-out
 *
 * Context: main, after hdmirx_phy_lock_step() returned STEP_DONE.
 * Return: 0 on the CMU's way, else HDMIRX_PHY_PATH_ANALOG | the VCO band found for lane 0.
 */
uint8_t hdmirx_phy_cdr_path(void) RX_BANKED
{
	if (RX_PORT3)
		return hdmirx3_phy_cdr_path();
	return rxphy.analog ? (uint8_t)(HDMIRX_PHY_PATH_ANALOG | rxphy.vco) : 0u;
}

/* the loops of the adaptation on all data lanes */
static void rxphy_adapt(uint8_t loops)
{
	rxphy.row[RXPHY_ROW_ADAPT] = loops;
	seq_start(&rxphy.seq);
	(void)seq_run(seq_rx_adapt, &rxphy.row[RXPHY_ROW_ADAPT], &rxphy.seq);
}

/* start value of the servo for the offset a lane was calibrated to */
static uint8_t rxphy_servo(uint8_t ofs)
{
	ofs &= OFS_M;
	if (ofs < OFS_LOW)
		return SERVO_LOW;
	return ofs > OFS_HIGH ? SERVO_HIGH : SERVO_MID;
}

/* the VCO band the detector found for a data lane, now by hand */
#define RXPHY_TAKE_BAND(lane)                                                   \
	reg_upd(RXPHY_VCO_BAND_##lane##_REG, RXPHY_VCO_BAND_##lane##_BAND_MASK, \
		reg_rd(RXPHY_VCO_FOUND_##lane##_REG) & RXPHY_VCO_FOUND_##lane##_BAND_MASK)

/* analog way: loops off, start value of the servo by the offsets, which are calibrated again */
static void rxphy_ana_open(void)
{
	rxphy_adapt(0u);
	(void)seq_play(seq_rx_ana_open, &rxphy.seq);
	rxphy.row[SEQ_RX_ANA_SERVO_P_SERVO_L0] = rxphy_servo(reg_rd(RXPHY_OFS_L0_REG));
	rxphy.row[SEQ_RX_ANA_SERVO_P_SERVO_L1] = rxphy_servo(reg_rd(RXPHY_OFS_L1_REG));
	rxphy.row[SEQ_RX_ANA_SERVO_P_SERVO_L2] = rxphy_servo(reg_rd(RXPHY_OFS_L2_REG));
	seq_start(&rxphy.seq);
	(void)seq_run(seq_rx_ana_servo, rxphy.row, &rxphy.seq);
	(void)seq_play(seq_rx_ofscal, &rxphy.seq);
}

/* next phase and the wait before it */
static uint8_t rxphy_next(uint8_t phase, uint8_t ms)
{
	rxphy.phase = phase;
	return ms;
}

/**
 * hdmirx_phy_lock_step() - one step of the lock
 *
 * Context: main, after hdmirx_phy_lock_begin().
 * Return: ms to wait before the next call, STEP_DONE when the data is out, STEP_FAIL for a row
 * outside the table.
 */
uint8_t hdmirx_phy_lock_step(void) RX_BANKED
{
	if (RX_PORT3)
		return hdmirx3_phy_lock_step();
	switch (rxphy.phase) {
	case PH_SETUP:
		seq_start(&rxphy.seq);
		(void)seq_run(seq_rx_lock, rxphy.row, &rxphy.seq);
		(void)seq_play(seq_rx_ofscal, &rxphy.seq);
		return rxphy_next(PH_FLD, T_OFSCAL_MS);
	case PH_FLD:
		if (rxphy.analog) {
			(void)seq_play(seq_rx_fld_ana, &rxphy.seq);
			rxphy_adapt(rxphy.row[RXPHY_ROW_ADAPT]);
			return rxphy_next(rxphy.feed ? PH_ANA_REC : PH_ANA_OPEN, T_VCO_MS);
		}
		(void)seq_play(seq_rx_fld, &rxphy.seq);
		return rxphy_next(PH_CMU_ON, T_VCO_MS);
	case PH_CMU_ON:
		(void)seq_play(seq_rx_cmu_on, &rxphy.seq);
		return rxphy_next(PH_ADAPT, T_CMU_MS);
	case PH_ADAPT:
		(void)seq_play(seq_rx_eq_on, &rxphy.seq);
		rxphy_adapt(rxphy.row[RXPHY_ROW_ADAPT]);
		return rxphy_next(PH_END, T_ADAPT_MS);
	case PH_ANA_REC:
		hdmirx_phy_record(true);
		return rxphy_next(PH_ANA_FEED, T_RECORD_MS);
	case PH_ANA_FEED:
		hdmirx_phy_record(false);
		rxphy_adapt(0u);
		hdmirx_phy_feed();
		rxphy_ana_open();
		return rxphy_next(PH_ANA_WIDE, T_OFSCAL_MS);
	case PH_ANA_OPEN:
		rxphy_ana_open();
		return rxphy_next(PH_ANA_WIDE, T_OFSCAL_MS);
	case PH_ANA_WIDE:
		RXPHY_TAKE_BAND(L0);
		RXPHY_TAKE_BAND(L1);
		RXPHY_TAKE_BAND(L2);
		rxphy.vco = reg_frd(RXPHY_VCO_BAND_L0_BAND);
		rxphy.row[RXPHY_ROW_ADAPT] = rxphy.loop + (rxphy.loop & LOOP_PUMP_M);
		seq_start(&rxphy.seq);
		(void)seq_run(seq_rx_ana_wide, &rxphy.row[RXPHY_ROW_ADAPT], &rxphy.seq);
		return rxphy_next(PH_ANA_CLOSE, T_LOOP_MS);
	case PH_ANA_CLOSE:
		(void)seq_play(seq_rx_ana_close, &rxphy.seq);
		return rxphy_next(PH_ANA_LOOP, T_LOOP_MS);
	case PH_ANA_LOOP:
		seq_start(&rxphy.seq);
		(void)seq_run(seq_rx_ana_loop, &rxphy.loop, &rxphy.seq);
		return rxphy_next(PH_END, T_LOOP_MS);
	case PH_END:
		if (!rxphy.analog)
			rxphy_adapt(rxphy.row[RXPHY_ROW_ADAPT] & ~ADAPT_ONCE);
		(void)seq_play(seq_rx_data_on, &rxphy.seq);
		return STEP_DONE;
	default:
		return STEP_FAIL;
	}
}

/**
 * hdmirx_phy_error() - error of a failed lock
 *
 * Context: main, after hdmirx_phy_lock_step() returned STEP_FAIL.
 * Return: E_PHY, a row outside the table: the only way this lock fails.
 */
uint8_t hdmirx_phy_error(void)
{
	return E_PHY;
}
