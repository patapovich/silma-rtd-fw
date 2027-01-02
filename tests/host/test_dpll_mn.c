// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the display PLL verbs of ip/dpll/dpll_mn.c (RL6432) on a fake register space.
 *
 * Absolute checks: the registers the factory firmware writes for four display clocks
 *, the waits and the order of the steps, and for every clock from 36 to 360 MHz
 * the clock those registers give, in doubles, within one step of the offset. The plan of the first
 * image (loader/first_dplan.c), which drove the panel, has to come out the same.
 *
 * ip/dpll/dpll_mn.c is included here with REG8() redirected to reg_mem[], past stop_look(): the
 * multiplier, dividers and loop may change only while the PLL is down.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "hal/reg.h"
#include "tests/host/expect.h"

static uint8_t reg_mem[0x10000];

#undef REG8
#define REG8(a) (*reg_at((uint16_t)(a)))

static void stop_look(void);

/* each access looks first at what the one before it left in the registers */
static uint8_t *reg_at(uint16_t a)
{
	stop_look();
	return &reg_mem[a];
}

#include "ip/dpll/dpll_mn.c"
#include "loader/first_dplan.c"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define XTAL_HZ       14318180.0
#define KHZ_PANEL     205344ul /* spec/edp/panel_profile.tsv dclk_freerun_khz */
#define KHZ_LOW       35500ul  /* the lowest PLL clock / 4 */
#define KHZ_STEP      997ul    /* a prime: no clock lands on a step of the plan twice */

static uint8_t snap[sizeof(reg_mem)];

static const struct {
	uint32_t khz;
	uint8_t m, loop, div;
	uint16_t offset;
} rates[] = {
	{ 205343, 0x3B, 0x7B, 0, 0x7A0 },
	{ 176640, 0x33, 0x7B, 0, 0x8D2 },
	{ 211968, 0x3D, 0x7C, 0, 0x7AF },
	{ 150000, 0x2B, 0x7A, 0, 0x8CD },
};

static const uint8_t waits[] = { 30u, 8u, 2u, 75u, STEP_DONE };

static const uint16_t stop_regs[] = { DTG_DPLL_M_REG, DTG_DPLL_N_REG, DTG_DPLL_DIV_REG,
				      DTG_DPLL_LOOP_REG };
static uint8_t stop_was[ARRAY_SIZE(stop_regs)];
static bool stop_on;
static unsigned int stop_div; /* changes of the divider seen */

/* one access changes one register, so the power bit is still that of the change */
static void stop_look(void)
{
	uint8_t i;

	for (i = 0u; i < ARRAY_SIZE(stop_regs); i++) {
		if (stop_on && reg_mem[stop_regs[i]] != stop_was[i]) {
			EXPECT((reg_mem[DTG_DPLL_PWR_REG] & DTG_DPLL_PWR_PWDN_MASK) ==
				       DTG_DPLL_PWR_PWDN_DOWN,
			       "%04X changed with the PLL running", stop_regs[i]);
			stop_div += stop_regs[i] == DTG_DPLL_DIV_REG;
		}
		stop_was[i] = reg_mem[stop_regs[i]];
	}
}

static uint16_t reg_offset(void)
{
	return (uint16_t)(((reg_mem[DTG_DPLL_OFFSET_H_REG] & 0x0Fu) << 8) |
			  reg_mem[DTG_DPLL_OFFSET_L_REG]);
}

/* the clock those registers give */
static double reg_hz(void)
{
	return XTAL_HZ / 4.0 * (reg_mem[DTG_DPLL_M_REG] + 2) /
	       (1 << (reg_mem[DTG_DPLL_DIV_REG] & 3u)) * (32768 - reg_offset()) / 32768.0;
}

static void boot(void)
{
	memset(reg_mem, 0, sizeof(reg_mem));
	reg_mem[DTG_DPLL_PWR_REG] = DTG_DPLL_PWR_PWDN_DOWN;
	dpll_power(false);
	dpll_power(true);
}

static uint8_t set(uint32_t khz)
{
	uint8_t i;
	uint8_t r = STEP_FAIL;

	for (i = 0u; i < ARRAY_SIZE(waits); i++) {
		r = dpll_set_khz_step(khz);
		if (r == STEP_DONE || r == STEP_FAIL)
			break;
	}
	return r;
}

static void check_steps(void)
{
	uint8_t i;

	boot();
	EXPECT(!dpll_is_on(), "on after the power-on alone");
	for (i = 0u; i < ARRAY_SIZE(waits); i++) {
		uint8_t r = dpll_set_khz_step(KHZ_PANEL);

		EXPECT(r == waits[i], "step %u: %u, not %u", i, r, waits[i]);
		/* powered down while M is written, the offset only when the PLL has locked */
		EXPECT(dpll_is_on() == (i >= 1u), "step %u: power", i);
		EXPECT((reg_mem[DTG_DPLL_PWR_REG] & DTG_DPLL_PWR_WDSET_MASK) ==
			       (i == 2u ? DTG_DPLL_PWR_WDSET_SET : 0u),
		       "step %u: PWR %02X", i, reg_mem[DTG_DPLL_PWR_REG]);
		EXPECT((reg_mem[DTG_DPLL_DDS_REG] & DTG_DPLL_DDS_DDS_MASK) == (i >= 3u ? 1u : 0u),
		       "step %u: DDS", i);
		EXPECT((reg_mem[DTG_DPLL_APPLY_REG] & DTG_DPLL_APPLY_READY_MASK) ==
			       (i >= 3u ? DTG_DPLL_APPLY_READY_ON : 0u),
		       "step %u: ready", i);
		EXPECT(dpll_code() == (i == 4u ? 32768u - 0x7A0u : 0u), "step %u: code %lu", i,
		       (unsigned long)dpll_code());
	}
	EXPECT(reg_mem[DTG_DPLL_CAL_REG] == 0xA0u, "CAL %02X", reg_mem[DTG_DPLL_CAL_REG]);
	EXPECT(reg_mem[DTG_DPLL_MN_HI_REG] == 0x80u, "MN_HI %02X", reg_mem[DTG_DPLL_MN_HI_REG]);
	EXPECT((reg_mem[DTG_DPLL_OFFSET_H_REG] & 0x10u) != 0u, "offset upwards");

	/* a power-off between two steps begins anew */
	boot();
	(void)dpll_set_khz_step(KHZ_PANEL);
	(void)dpll_set_khz_step(KHZ_PANEL);
	dpll_power(false);
	EXPECT(!dpll_is_on(), "on after a power-off");
	EXPECT(dpll_set_khz_step(KHZ_PANEL) == STEP_FAIL, "a step without power");
	dpll_power(true);
	EXPECT(dpll_set_khz_step(KHZ_PANEL) == waits[0], "not the first step after a power-off");
}

static void check_rates(void)
{
	uint8_t i;
	uint32_t khz;

	for (i = 0u; i < ARRAY_SIZE(rates); i++) {
		boot();
		EXPECT(set(rates[i].khz) == STEP_DONE, "%lu kHz", (unsigned long)rates[i].khz);
		EXPECT(reg_mem[DTG_DPLL_M_REG] == rates[i].m, "%lu: M %02X",
		       (unsigned long)rates[i].khz, reg_mem[DTG_DPLL_M_REG]);
		EXPECT(reg_mem[DTG_DPLL_LOOP_REG] == rates[i].loop, "%lu: loop %02X",
		       (unsigned long)rates[i].khz, reg_mem[DTG_DPLL_LOOP_REG]);
		EXPECT((reg_mem[DTG_DPLL_DIV_REG] & 3u) == rates[i].div, "%lu: div %02X",
		       (unsigned long)rates[i].khz, reg_mem[DTG_DPLL_DIV_REG]);
		EXPECT(abs((int)reg_offset() - rates[i].offset) <= 1, "%lu: offset %03X",
		       (unsigned long)rates[i].khz, reg_offset());
	}
	for (khz = KHZ_LOW; khz <= PLL_KHZ_MAX; khz += KHZ_STEP) {
		double hz;

		boot();
		EXPECT(set(khz) == STEP_DONE, "%lu kHz", (unsigned long)khz);
		hz = reg_hz();
		EXPECT(fabs(hz / (khz * 1000.0) - 1.0) < 1.0 / 28672.0, "%lu kHz gives %.0f Hz",
		       (unsigned long)khz, hz);
		dp_pll(khz * 1000u);
		EXPECT(first_dplan.m == reg_mem[DTG_DPLL_M_REG] &&
			       first_dplan.loop == reg_mem[DTG_DPLL_LOOP_REG] &&
			       first_dplan.div == (reg_mem[DTG_DPLL_DIV_REG] & 3u) &&
			       first_dplan.offset == reg_offset(),
		       "%lu kHz: another plan than the first image", (unsigned long)khz);
	}
}

static void check_refused(void)
{
	static const uint32_t bad[] = { 0u, KHZ_LOW - 1u, PLL_KHZ_MAX + 1u, UINT32_MAX };
	uint8_t i;

	for (i = 0u; i < ARRAY_SIZE(bad); i++) {
		boot();
		EXPECT(set(KHZ_PANEL) == STEP_DONE, "the panel's clock");
		memcpy(snap, reg_mem, sizeof(snap));
		EXPECT(dpll_set_khz_step(bad[i]) == STEP_FAIL, "%lu kHz taken",
		       (unsigned long)bad[i]);
		EXPECT(memcmp(snap, reg_mem, sizeof(snap)) == 0, "%lu kHz: written",
		       (unsigned long)bad[i]);
	}
}

static void check_trim(void)
{
	boot();
	dpll_trim(5);
	EXPECT(reg_offset() == 0u, "a trim before the clock");
	EXPECT(!dpll_wake(), "a clock to wake before one was set");
	EXPECT(set(KHZ_PANEL) == STEP_DONE, "the panel's clock");
	dpll_trim(5);
	EXPECT(reg_offset() == 0x7A0u - 5u, "faster: offset %03X", reg_offset());
	EXPECT(dpll_code() == 32768u - 0x7A0u + 5u, "faster: code");
	dpll_trim(-7);
	EXPECT(reg_offset() == 0x7A0u + 2u, "slower: offset %03X", reg_offset());
	dpll_trim(0x7A3);
	EXPECT(reg_offset() == 0x7A0u + 2u, "past 0: offset %03X", reg_offset());
	dpll_trim(-0x85E);
	EXPECT(reg_offset() == 0x7A0u + 2u, "past the field: offset %03X", reg_offset());
	dpll_trim(-0x85D);
	EXPECT(reg_offset() == 0xFFFu, "the end of the field: offset %03X", reg_offset());
	dpll_sleep();
	EXPECT(dpll_wake() && dpll_is_on(), "the clock after a sleep");
}

/* a clock near the running one: the offset alone, the PLL is never stopped */
static void check_in_place(void)
{
	static const struct {
		uint32_t from, to;
		bool here;
	} way[] = {
		{ 205343, 211968, true },  { 211968, 205343, true },  { 205343, 205343, true },
		{ 205343, 176640, false }, { 176640, 205343, false }, { 205343, 150000, false },
		{ 205343, 300000, false }, { 205343, 102671, false },
	};
	uint8_t i;

	boot();
	EXPECT(!dpll_in_place(KHZ_PANEL), "in place before a clock was set");
	for (i = 0u; i < ARRAY_SIZE(way); i++) {
		boot();
		EXPECT(set(way[i].from) == STEP_DONE, "%lu kHz", (unsigned long)way[i].from);
		memcpy(snap, reg_mem, sizeof(snap));
		EXPECT(dpll_in_place(way[i].to) == way[i].here, "%lu to %lu kHz: in place %u",
		       (unsigned long)way[i].from, (unsigned long)way[i].to, !way[i].here);
		EXPECT(memcmp(snap, reg_mem, sizeof(snap)) == 0, "the question wrote");
		if (way[i].here) {
			EXPECT(dpll_set_khz_step(way[i].to) == waits[3], "in place: the wait");
			EXPECT(!dpll_in_place(way[i].to), "in place in the middle of a clock");
			snap[DTG_DPLL_OFFSET_H_REG] = reg_mem[DTG_DPLL_OFFSET_H_REG];
			snap[DTG_DPLL_OFFSET_L_REG] = reg_mem[DTG_DPLL_OFFSET_L_REG];
			EXPECT(memcmp(snap, reg_mem, sizeof(snap)) == 0,
			       "in place: more than the offset written");
			EXPECT(dpll_set_khz_step(way[i].to) == STEP_DONE, "in place: the end");
		} else {
			EXPECT(set(way[i].to) == STEP_DONE, "%lu kHz", (unsigned long)way[i].to);
		}
		EXPECT(fabs(reg_hz() / 1e3 - (double)way[i].to) < XTAL_HZ / 1e3 / 1000.0,
		       "%lu kHz: the registers give %.1f", (unsigned long)way[i].to,
		       reg_hz() / 1e3);
	}
}

/* from every clock to every other one: the PLL stands while its divider changes, both ways */
static void check_stopped(void)
{
	static const uint32_t khz[] = { 300000, 211968, 205343, 150000, 142000,
					141999, 102671, 71000,  70999,  36000 };
	uint8_t from;
	uint8_t to;

	for (from = 0u; from < ARRAY_SIZE(khz); from++) {
		for (to = 0u; to < ARRAY_SIZE(khz); to++) {
			boot();
			EXPECT(set(khz[from]) == STEP_DONE, "%lu kHz", (unsigned long)khz[from]);
			stop_look();
			stop_on = true;
			EXPECT(set(khz[to]) == STEP_DONE, "%lu kHz", (unsigned long)khz[to]);
			stop_look();
			stop_on = false;
		}
	}
	EXPECT(stop_div > 0u, "%s", "no divider step in it");
}

/* the supply went and came: the same registers again, the trim too, in the steps of a start */
static void check_again(void)
{
	double hz;
	uint8_t i;

	boot();
	EXPECT(dpll_again() == 0u, "%s", "again: no clock was set");
	set(KHZ_PANEL);
	dpll_trim(-37);
	hz = reg_hz();
	memset(reg_mem, 0, sizeof(reg_mem));
	EXPECT(dpll_again() == waits[0], "%s", "again: the first wait");
	EXPECT(dpll_code() == 0u, "%s", "again: no clock on the way");
	for (i = 1u; i < ARRAY_SIZE(waits); i++)
		EXPECT(dpll_set_khz_step(1u) == waits[i], "again: step %u", i);
	EXPECT(reg_hz() == hz, "again: %f Hz, not %f", reg_hz(), hz);
	EXPECT(dpll_is_on() && dpll_code() != 0u, "%s", "again: on");
}

int main(void)
{
	check_steps();
	check_rates();
	check_refused();
	check_trim();
	check_in_place();
	check_stopped();
	check_again();
	return expect_summary("test_dpll_mn");
}
