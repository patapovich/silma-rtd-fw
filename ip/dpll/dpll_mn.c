// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display PLL with an M / N divider (RL6432; kernel-doc in ip/dpll/dpll.h). The clock is
 * crystal x (M + 2) / 4 / 2^div x (1 - offset / 32768): the multiplier just above it, then the
 * offset down. Registers, order and formula are those of the first images, which drove the panel
 * with them (loader/first_colour.c, loader/first_dplan.c);
 * tests/host/test_dpll_mn.c compares the plans.
 *
 * Between its steps the PLL needs up to 75 ms, so dpll_set_khz_step() returns them as waits
 * (INTERFACES L6) and no pass of the main loop is held. The multiplier and the divider change only
 * while the PLL is down, so their order makes no clock that is too fast.
 *
 * A clock that the running multiplier and divider reach with another offset is set in place, by the
 * offset alone: the clock never stops, so the panel keeps its frames. That is every picture of
 * 60 Hz after another one; from 60 to 50 Hz the PLL starts anew (dpll_in_place() tells).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/dpll/dpll.h"

/*
 * The factory firmware's rules for this PLL. That the clock is right is proven
 * on the panel only at the clocks belief elsewhere
 */
#define PLL_XTAL_HZ 14318180UL  /* belief: the crystal, CHIP_XTAL_KHZ to the last Hz */
#define PLL_LOW     142000000UL /* lowest PLL clock; the factory's is 140.5 to 140.75 */
#define PLL_DIV_MAX 2u          /* the PLL divided by 4 at most */
#define PLL_M_LESS  2u          /* the register holds the multiplier - 2 */
#define PLL_M_LOOP1 0x2Fu       /* from here on the loop byte is one up */
#define PLL_M_LOOP2 0x3Du       /* and here again */
#define PLL_M_LOOP3 0x4Bu       /* and here again */
#define PLL_BITS    15u         /* of the offset's fraction */
#define PLL_HZ_KHZ  1000UL      /* unit */
#define PLL_KHZ_MAX 360000UL    /* what four lanes of 2.7 Gb/s carry at 24 bits a pixel */
#define PLL_KHZ_MIN ((PLL_LOW >> PLL_DIV_MAX) / PLL_HZ_KHZ)
#define PLL_ROOM    15u /* the clock aimed at is 15 / 16 of the PLL's, */
#define PLL_ROOM_OF 4u  /* so that the offset has room on both sides */

#define PLL_STEP    (PLL_XTAL_HZ >> 2)
#define PLL_WANT    ((PLL_STEP * PLL_ROOM) >> PLL_ROOM_OF)
#define PLL_ONE     (1UL << PLL_BITS)
#define PLL_OFF_MAX (((uint16_t)DTG_DPLL_OFFSET_H_OFFSET_MASK << 8) | DTG_DPLL_OFFSET_L_OFFSET_MASK)
/* room for the fine tune at both ends of the offset, twice its largest move (700 ppm) */
#define PLL_OFF_ROOM 48u

/* the longer of two sources each time, as in the first images */
#define PLL_M_MS      30u
#define PLL_LOCK_MS   8u
#define PLL_WDSET_MS  2u
#define PLL_SETTLE_MS 75u

/* the step the next call makes */
#define ST_BEGIN  0u
#define ST_RUN    1u
#define ST_WDSET  2u
#define ST_OFFSET 3u
#define ST_SET    4u

static struct {
	uint16_t offset;
	uint8_t m;
	uint8_t div;
	uint8_t step;
	bool power;
	bool set; /* a clock was set since the power-on */
} XDATA pll;

static uint32_t XDATA pll_hz;
static uint32_t XDATA pll_top;

/* offset = (top - hz) / top, PLL_BITS bits of the fraction; pll_hz at most pll_top */
static uint16_t pll_fraction(void)
{
	uint16_t v = 0u;
	uint8_t i;

	pll_hz = pll_top - pll_hz;
	for (i = PLL_BITS; i != 0u; i--) {
		pll_hz <<= 1;
		v <<= 1;
		if (pll_hz >= pll_top) {
			pll_hz -= pll_top;
			v |= 1u;
		}
	}
	return v;
}

/* the offset that makes @khz with the multiplier and the divider of now; 0 = there is none */
static uint16_t pll_here(uint32_t khz)
{
	uint16_t v;

	if (!pll.set || khz > PLL_KHZ_MAX)
		return 0u;
	pll_hz = (khz * PLL_HZ_KHZ) << pll.div;
	pll_top = (pll.m + PLL_M_LESS) * PLL_STEP;
	if (pll_hz >= pll_top || pll_hz < (pll_top >> 1))
		return 0u;
	v = pll_fraction();
	if (v < PLL_OFF_ROOM || v > PLL_OFF_MAX - PLL_OFF_ROOM)
		return 0u;
	return v;
}

/* m, div and offset for pll_hz, which PLL_DIV_MAX brings up to PLL_LOW */
static void pll_plan(void)
{
	pll.div = 0u;
	while (pll_hz < PLL_LOW) {
		pll_hz <<= 1;
		pll.div++;
	}
	pll.m = (uint8_t)((pll_hz + (PLL_WANT >> 1)) / PLL_WANT);
	pll_top = pll.m * PLL_STEP;
	pll.m -= PLL_M_LESS;
	pll.offset = pll_fraction();
}

static uint8_t pll_loop(void)
{
	uint8_t loop = DTG_DPLL_LOOP_LOOP_PUMP_2;

	if (pll.m >= PLL_M_LOOP1)
		loop++;
	if (pll.m >= PLL_M_LOOP2)
		loop++;
	if (pll.m >= PLL_M_LOOP3)
		loop++;
	return loop;
}

/* the offset, spread off, taken over by a rising ready bit */
static void pll_offset(void)
{
	reg_wr(DTG_DPLL_OFFSET_H_REG, DTG_DPLL_OFFSET_H_UP_DOWN_DOWN |
					      REG_VPUT(DTG_DPLL_OFFSET_H_OFFSET, HI8(pll.offset)));
	reg_wr(DTG_DPLL_OFFSET_L_REG, LO8(pll.offset));
	reg_upd(DTG_DPLL_APPLY_REG, DTG_DPLL_APPLY_SPREAD_MASK | DTG_DPLL_APPLY_READY_MASK,
		DTG_DPLL_APPLY_SPREAD_OFF | DTG_DPLL_APPLY_READY_OFF);
	reg_upd(DTG_DPLL_APPLY_REG, DTG_DPLL_APPLY_READY_MASK, DTG_DPLL_APPLY_READY_ON);
}

/* the first step: the multiplier, the PLL down */
static uint8_t pll_begin(void)
{
	reg_upd(DTG_DPLL_REF_REG, DTG_DPLL_REF_REF_SEL_MASK, DTG_DPLL_REF_REF_SEL_XTAL);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PWDN_MASK, DTG_DPLL_PWR_PWDN_DOWN);
	reg_upd(DTG_DPLL_CAL_REG, DTG_DPLL_CAL_CAL_MASK, DTG_DPLL_CAL_CAL_MODE2_BYPASS);
	reg_wr(DTG_DPLL_M_REG, pll.m);
	reg_wr(DTG_DPLL_MN_HI_REG, DTG_DPLL_MN_HI_MN_HI_APPLY_BY_N);
	pll.set = false;
	pll.step = ST_RUN;
	return PLL_M_MS;
}

/* down: at once. Up: nothing yet, the PLL starts with its multiplier in dpll_set_khz_step() */
void dpll_power(bool on) BANKED
{
	pll.step = ST_BEGIN;
	pll.set = false;
	pll.power = on;
	if (on)
		return;
	reg_upd(DTG_DPLL_DDS_REG, DTG_DPLL_DDS_DDS_MASK, DTG_DPLL_DDS_DDS_OFF);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PWDN_MASK, DTG_DPLL_PWR_PWDN_DOWN);
}

bool dpll_in_place(uint32_t khz) BANKED
{
	return pll.step == ST_BEGIN && pll_here(khz) != 0u;
}

uint8_t dpll_set_khz_step(uint32_t khz) BANKED
{
	uint16_t here;

	if (pll.step == ST_BEGIN) {
		if (!pll.power || khz < PLL_KHZ_MIN || khz > PLL_KHZ_MAX)
			return STEP_FAIL;
		here = pll_here(khz);
		if (here != 0u) {
			pll.offset = here;
			pll_offset();
			pll.step = ST_SET;
			return PLL_SETTLE_MS;
		}
		pll_hz = khz * PLL_HZ_KHZ;
		pll_plan();
		return pll_begin();
	}
	if (pll.step == ST_RUN) {
		reg_wr(DTG_DPLL_N_REG, DTG_DPLL_N_O_DIV1 | DTG_DPLL_N_N_N2);
		reg_upd(DTG_DPLL_DIV_REG, DTG_DPLL_DIV_DIV_MASK, pll.div);
		reg_wr(DTG_DPLL_LOOP_REG, pll_loop());
		reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PWDN_MASK, DTG_DPLL_PWR_PWDN_UP);
		pll.step = ST_WDSET;
		return PLL_LOCK_MS;
	}
	if (pll.step == ST_WDSET) {
		reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_WDSET_MASK, DTG_DPLL_PWR_WDSET_SET);
		pll.step = ST_OFFSET;
		return PLL_WDSET_MS;
	}
	if (pll.step == ST_OFFSET) {
		reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_WDSET_MASK, DTG_DPLL_PWR_WDSET_IDLE);
		reg_upd(DTG_DPLL_DDS_REG, DTG_DPLL_DDS_DDS_MASK, DTG_DPLL_DDS_DDS_ON);
		pll_offset();
		pll.step = ST_SET;
		return PLL_SETTLE_MS;
	}
	pll.step = ST_BEGIN; /* the next call sets another clock */
	pll.set = true;
	return STEP_DONE;
}

#if CHIP_SLEEP_DISPLAY
uint8_t dpll_again(void) BANKED
{
	if (!pll.set)
		return 0u;
	reg_upd(DTG_DPLL_DDS_REG, DTG_DPLL_DDS_DDS_MASK, DTG_DPLL_DDS_DDS_OFF);
	return pll_begin();
}
#endif

void dpll_trim(int16_t steps) BANKED
{
	int16_t v = (int16_t)pll.offset - steps; /* a smaller offset is a faster clock */

	if (!pll.set || v < 0 || v > (int16_t)PLL_OFF_MAX)
		return;
	pll.offset = (uint16_t)v;
	pll_offset();
}

/*
 * nothing to do: the supply of the PLL goes with display group A (power.md P11), and as
 * long as the group stays it runs from the crystal; dpll_again() starts it with the clock of before
 */
void dpll_sleep(void) BANKED
{
}

bool dpll_wake(void) BANKED
{
	return pll.set;
}

uint32_t dpll_code(void) BANKED
{
	return pll.set ? PLL_ONE - pll.offset : 0u;
}

bool dpll_is_on(void) BANKED
{
	return (reg_rd(DTG_DPLL_PWR_REG) & DTG_DPLL_PWR_PWDN_MASK) == 0u;
}
