// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * TMDS clock rate arithmetic (lib/tmds_rate.h). Pure: no register, no state.
 */
#include "lib/tmds_rate.h"
#include "chip/chip.h"
#include "lib/long_div.h"

/* lower band edges, 100 kHz, lowest row first (chip/chip.h) */
static const uint16_t CODE band_lo_100khz[CHIP_TMDS_BANDS] = CHIP_TMDS_BAND_LO_100KHZ;

/* the tracking window is count -/+ count / 64 (seq/rx_clkdet.tsv: c -/+ (c >> 6)) */
#define TMDS_WINDOW_SHIFT 6u

/* twice the middle of a count's interval, (count + 1.5) x 2, in units of the detector */
#define COUNT_X2(count) (2UL * (count) + 3UL)
/* (unit conversion): Hz in the steps of the two results; each sum is over twice the step */
#define HZ_100K 100000UL
#define HZ_KHZ  1000UL
#define BPC_8   8u

/* count + count / 64, at most U16_MAX (tmds_window_hi()); called directly inside this bank */
static uint16_t window_hi(uint16_t count)
{
	uint16_t delta = count >> TMDS_WINDOW_SHIFT;

	/* saturate: above 64512 the sum wraps in 16 bits (review L1) */
	return count > (uint16_t)(U16_MAX - delta) ? U16_MAX : (uint16_t)(count + delta);
}

/**
 * tmds_rate_100khz() - TMDS clock rate of a detector count
 * @count: detector count, count = floor(f / CHIP_TMDS_COUNT_HZ) - 1
 *
 * The middle of the count's interval, (count + 1.5) x unit, rounded to 100 kHz:
 * ((2 x count + 3) x unit + 100 000) / 200 000. 3654 (mode N30) gives 986 (98.6 MHz).
 * Context: main (writes the long division's operands; code bank 1, DEBUG bank 5).
 *
 * Return: rate in 100 kHz.
 */
uint16_t tmds_rate_100khz(uint16_t count) BANKED
{
	/* the long division: few quotient bits (lib/long_div.h) */
	LDIV.n = COUNT_X2(count) * CHIP_TMDS_COUNT_HZ + HZ_100K;
	LDIV.d = HZ_100K << 1;
	long_div_far();
	return (uint16_t)LDIV.q;
}

/**
 * tmds_rate_khz() - pixel clock of a detector count in kHz (the published one)
 * @count: detector count, count = floor(f / CHIP_TMDS_COUNT_HZ) - 1
 * @bpc: bits per component: 8 = the pixel clock is the TMDS clock, 10 and 12 = its 8 / @bpc
 *
 * The middle of the count's interval, (count + 1.5) x unit, rounded to 1 kHz:
 * ((2 x count + 3) x unit + 1000) / 2000 (design:measure). 3654 (mode N30 in the emulator) gives
 * 98640, 3653 (N30 on the bench) 98613: the source is 98633. The top count 65535 stays below
 * bit 32. Context: main (writes the long division's operands; code bank 1, DEBUG bank 5).
 *
 * Return: rate in kHz.
 */
uint32_t tmds_rate_khz(uint16_t count, uint8_t bpc) BANKED
{
	LDIV.n = COUNT_X2(count) * CHIP_TMDS_COUNT_HZ + HZ_KHZ;                 /* lib/long_div.h */
	LDIV.d = (uint16_t)((uint16_t)bpc * (uint16_t)((HZ_KHZ << 1) / BPC_8)); /* 2000 at 8 bits */
	long_div_far();
	return LDIV.q;
}

/**
 * tmds_band() - PHY band row of a TMDS rate
 * @rate_100khz: TMDS clock rate in 100 kHz (tmds_rate_100khz())
 *
 * A rate at an edge belongs to the row above it. Context: main (pure; code bank 1, DEBUG bank 5).
 *
 * Return: band row 0 .. CHIP_TMDS_BANDS - 1, TMDS_BAND_NONE below the lowest edge or above
 * CHIP_TMDS_RATE_MAX_100KHZ plus the window tolerance (review L1, m1b close: a garbage count
 * or a source above the port limit is out of range, not a lock of the top row).
 */
uint8_t tmds_band(uint16_t rate_100khz) BANKED
{
	uint8_t row = CHIP_TMDS_BANDS;

	if (rate_100khz > window_hi(CHIP_TMDS_RATE_MAX_100KHZ))
		return TMDS_BAND_NONE;

	while (row != 0u) {
		row--;
		if (rate_100khz >= band_lo_100khz[row])
			return row;
	}
	return TMDS_BAND_NONE;
}

/**
 * tmds_window_lo() - lower bound of the tracking window around a count
 * @count: detector count
 *
 * Context: main (pure; code bank 1, DEBUG bank 5). Return: count - count / 64.
 */
uint16_t tmds_window_lo(uint16_t count) BANKED
{
	return count - (count >> TMDS_WINDOW_SHIFT);
}

/**
 * tmds_window_hi() - upper bound of the tracking window around a count
 * @count: detector count
 *
 * Context: main (pure; code bank 1, DEBUG bank 5). Return: count + count / 64, at most U16_MAX.
 */
uint16_t tmds_window_hi(uint16_t count) BANKED
{
	return window_hi(count);
}

/**
 * tmds_lane_ok() - is a data lane's clock count close to the clock lane's
 * @lane_count: count of one data lane (hdmirx_mac_lane_count())
 * @count: reference: the clock lane's result of the same counter (lane 3), not the detector count
 *
 * Context: main (pure; code bank 1, DEBUG bank 5). Return: true when |lane_count - count| <= count
 * / 64.
 */
bool tmds_lane_ok(uint16_t lane_count, uint16_t count) BANKED
{
	uint16_t diff = lane_count > count ? (uint16_t)(lane_count - count) :
					     (uint16_t)(count - lane_count);

	return diff <= (count >> TMDS_WINDOW_SHIFT);
}

#if CHIP_RX_VCO_STEP
/* distance of two detector counts */
static uint16_t count_dist(uint16_t a, uint16_t b)
{
	return a > b ? (uint16_t)(a - b) : (uint16_t)(b - a);
}

/**
 * tmds_vco_next() - the neighbour VCO band towards the TMDS clock (procedure F of the analog CDR)
 * @band: VCO band the frequency lock found (its open-loop count is @vco_count)
 * @vco_count: detector count of the CDR VCO on @band, TMDS_VCO_NO_COUNT when none was ready
 * @tmds_count: detector count of the TMDS clock (same detector and reference: no unit conversion)
 * @band_max: highest VCO band code
 *
 * See seq/rx_phy_lock.tsv step 108h. The count rises with the frequency and the VCO frequency
 * with the band code (band 0x32 below 209.32 MHz, 0x33 above). A VCO below the
 * clock, or no count (as the reference), looks one band up; a VCO above it one band down; equal
 * counts or a band at its limit stay. Context: main (pure; code bank 1, DEBUG bank 5).
 *
 * Return: the band to count next, @band when no neighbour needs a count.
 */
uint8_t tmds_vco_next(uint8_t band, uint16_t vco_count, uint16_t tmds_count,
		      uint8_t band_max) BANKED
{
	if (vco_count == TMDS_VCO_NO_COUNT || vco_count < tmds_count)
		return band < band_max ? (uint8_t)(band + 1u) : band;
	if (vco_count > tmds_count && band != 0u)
		return (uint8_t)(band - 1u);
	return band;
}

/**
 * tmds_vco_pick() - the VCO band whose open-loop count is closest to the TMDS count
 * @band: VCO band the frequency lock found
 * @band_count: its VCO count (TMDS_VCO_NO_COUNT: none)
 * @next: tmds_vco_next() of @band
 * @next_count: the VCO count on @next (TMDS_VCO_NO_COUNT: none or not counted)
 * @tmds_count: detector count of the TMDS clock
 *
 * See seq/rx_phy_lock.tsv step 108h (band5 follow-up 2026-12-14: the reference only
 * steps one band up when the VCO is below; at 209.25 MHz,
 * failed locks: the data lanes about 6 % slow on band 0x32 and 7 % fast on 0x33, so the step is not
 * always the closer band). Without a count of @band, or of @next above @band, the reference step
 * holds (one band up); a missing count of @next below @band never moves the band. Equal distance
 * takes the reference direction (up), else stays.
 * Context: main (pure; code bank 1, DEBUG bank 5).
 *
 * Return: @band or @next.
 */
uint8_t tmds_vco_pick(uint8_t band, uint16_t band_count, uint8_t next, uint16_t next_count,
		      uint16_t tmds_count) BANKED
{
	uint16_t d_band;
	uint16_t d_next;

	if (next == band || band_count == TMDS_VCO_NO_COUNT)
		return next;
	if (next_count == TMDS_VCO_NO_COUNT)
		return next > band ? next : band;
	d_band = count_dist(band_count, tmds_count);
	d_next = count_dist(next_count, tmds_count);
	if (d_next < d_band || (d_next == d_band && next > band))
		return next;
	return band;
}
#endif
