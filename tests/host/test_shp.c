// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the display sharpness block settings (ip/colour/shp_dbg.c, OF-COLOUR-SHP) on a
 * register array that logs the order of the accesses: each enable setting leaves the two control
 * bytes it is named for (the reset pair as the register table gives it, the factory firmware's pair
 * as its trace shows it), the first control byte (the block enable) is written after the second,
 * an unknown setting writes nothing, the two clock settings open or close only the block's clock
 * gate bit (the other gates and the control bytes kept), the debug settings write the one debug
 * byte the register table names for each view (nothing else), and the peaking gain lands in the six
 * gain registers only.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

volatile uint8_t *host_reg8(uint16_t a);
#define REG8(a) (*host_reg8((uint16_t)(a)))

#include "ip/colour/shp_dbg.c"
#include "tests/host/expect.h"

#define CHECK(c)      EXPECT(c, "%s", #c)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static uint8_t reg_mem[0x10000];
static unsigned long calls;
static unsigned long last_at[0x10000];

volatile uint8_t *host_reg8(uint16_t a)
{
	calls++;
	last_at[a] = calls;
	return &reg_mem[a];
}

static void clear(void)
{
	memset(reg_mem, 0, sizeof(reg_mem));
	memset(last_at, 0, sizeof(last_at));
	calls = 0u;
}

/* one setting: the two control bytes it leaves, the enable byte written last */
static void expect_setting(uint8_t s, uint8_t c0, uint8_t c1)
{
	clear();
	reg_mem[COLOR_SHP_CTRL0_REG] = 0x5Au;
	reg_mem[COLOR_SHP_CTRL1_REG] = 0xA5u;
	colour_shp_set(s);
	EXPECT(reg_mem[COLOR_SHP_CTRL0_REG] == c0, "setting %u: first byte %02X, want %02X", s,
	       reg_mem[COLOR_SHP_CTRL0_REG], c0);
	EXPECT(reg_mem[COLOR_SHP_CTRL1_REG] == c1, "setting %u: second byte %02X, want %02X", s,
	       reg_mem[COLOR_SHP_CTRL1_REG], c1);
	EXPECT(last_at[COLOR_SHP_CTRL1_REG] != 0u &&
		       last_at[COLOR_SHP_CTRL1_REG] < last_at[COLOR_SHP_CTRL0_REG],
	       "setting %u: the enable byte last", s);
	EXPECT(calls == 2u, "setting %u: %lu accesses, want 2 (two whole-byte writes)", s, calls);
}

static void test_enable_pairs(void)
{
	/* reset values of the two control bytes */
	expect_setting(COLOUR_SHP_RESET, 0x70u, 0x6Cu);
	/* the factory firmware's pair (enable on, every sub-block off) */
	expect_setting(COLOUR_SHP_VENDOR, 0x80u, 0x00u);
	expect_setting(COLOUR_SHP_PEAK, 0xF0u, 0x6Cu);
	expect_setting(COLOUR_SHP_EDGE, 0xC0u, 0x00u);
	expect_setting(COLOUR_SHP_OFF, 0x00u, 0x00u);
	expect_setting(COLOUR_SHP_EMF, 0x80u, 0x0Cu);
	/* an unknown setting: no access at all */
	clear();
	colour_shp_set(COLOUR_SHP_SETTINGS);
	colour_shp_set(0xFFu);
	CHECK(calls == 0u);
}

/* the clock gate settings: one bit of the shared gate byte, nothing else */
static void expect_clock(uint8_t s, uint8_t before, uint8_t after)
{
	clear();
	reg_mem[P01_C7_REG] = before;
	reg_mem[COLOR_SHP_CTRL0_REG] = 0x5Au;
	reg_mem[COLOR_SHP_CTRL1_REG] = 0xA5u;
	colour_shp_set(s);
	EXPECT(reg_mem[P01_C7_REG] == after, "clock setting %u: gate byte %02X, want %02X", s,
	       reg_mem[P01_C7_REG], after);
	CHECK(reg_mem[COLOR_SHP_CTRL0_REG] == 0x5Au && reg_mem[COLOR_SHP_CTRL1_REG] == 0xA5u);
	CHECK(last_at[COLOR_SHP_CTRL0_REG] == 0u && last_at[COLOR_SHP_CTRL1_REG] == 0u);
}

static void test_clock(void)
{
	/* the gate byte at reset; Silma opens the gamma and matrix gates */
	expect_clock(COLOUR_SHP_CLK_ON, 0x3Fu, 0x7Fu);
	expect_clock(COLOUR_SHP_CLK_ON, 0x00u, 0x40u);
	expect_clock(COLOUR_SHP_CLK_OFF, 0x7Fu, 0x3Fu);
	expect_clock(COLOUR_SHP_CLK_OFF, 0xFFu, 0xBFu);
	expect_clock(COLOUR_SHP_CLK_OFF, 0x3Fu, 0x3Fu);
}

/* a debug setting: one whole-byte write of the debug byte, the rest kept */
static void expect_debug(uint8_t s, uint8_t want)
{
	clear();
	reg_mem[COLOR_SHP_DEBUG0_REG] = 0x5Au;
	reg_mem[COLOR_SHP_CTRL0_REG] = 0xF0u;
	reg_mem[COLOR_SHP_CTRL1_REG] = 0x6Cu;
	reg_mem[P01_C7_REG] = 0xFFu;
	colour_shp_set(s);
	EXPECT(reg_mem[COLOR_SHP_DEBUG0_REG] == want, "debug setting %u: byte %02X, want %02X", s,
	       reg_mem[COLOR_SHP_DEBUG0_REG], want);
	EXPECT(calls == 1u, "debug setting %u: %lu accesses, want 1", s, calls);
	CHECK(reg_mem[COLOR_SHP_CTRL0_REG] == 0xF0u && reg_mem[COLOR_SHP_CTRL1_REG] == 0x6Cu);
	CHECK(reg_mem[P01_C7_REG] == 0xFFu);
}

static void test_debug(void)
{
	/* horizontal debug view in bits 2:0 (1 edge, 2 texture, 5 peaking out) */
	expect_debug(COLOUR_SHP_DBG_EDGE, 0x01u);
	expect_debug(COLOUR_SHP_DBG_TEX, 0x02u);
	expect_debug(COLOUR_SHP_DBG_PKOUT, 0x05u);
	/* the detail level view in bit 7, its shift (bits 6:4) 0 */
	expect_debug(COLOUR_SHP_DBG_LEVEL, 0x80u);
	expect_debug(COLOUR_SHP_DBG_OFF, 0x00u);
}

static void test_gain(void)
{
	static const uint16_t gain_regs[] = {
		COLOR_SHP_EDGE_GAIN_POS_REG, COLOR_SHP_EDGE_GAIN_NEG_REG,
		COLOR_SHP_TEX_GAIN_POS_REG,  COLOR_SHP_TEX_GAIN_NEG_REG,
		COLOR_SHP_VER_GAIN_POS_REG,  COLOR_SHP_VER_GAIN_NEG_REG,
	};
	uint8_t k;
	uint32_t a, n = 0u;

	clear();
	colour_shp_gain(0x40u);
	for (k = 0u; k < ARRAY_SIZE(gain_regs); k++)
		EXPECT(reg_mem[gain_regs[k]] == 0x40u, "gain register %04X", gain_regs[k]);
	for (a = 0u; a < sizeof(reg_mem); a++)
		n += reg_mem[a] != 0u;
	CHECK(n == 6u);
	CHECK(calls == 6u); /* whole-byte fields: no read */
	CHECK(reg_mem[COLOR_SHP_CTRL0_REG] == 0u && reg_mem[COLOR_SHP_CTRL1_REG] == 0u);
	colour_shp_gain(0u);
	for (k = 0u; k < ARRAY_SIZE(gain_regs); k++)
		EXPECT(reg_mem[gain_regs[k]] == 0u, "gain 0: register %04X", gain_regs[k]);
}

int main(void)
{
	test_enable_pairs();
	test_clock();
	test_debug();
	test_gain();
	return expect_summary("test_shp");
}
