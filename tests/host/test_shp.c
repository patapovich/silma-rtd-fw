// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the display sharpness block settings (ip/colour/shp_dbg.c, OF-COLOUR-SHP) on a
 * register array that logs the order of the accesses: each enable setting leaves the two control
 * bytes it is named for (the reset pair as the register table gives it, the factory firmware's pair
 * as its trace shows it), the first control byte (the block enable) is written after the second,
 * an unknown setting writes nothing, the two clock settings open or close only the block's clock
 * gate bit (the other gates and the control bytes kept), the debug settings write the one debug
 * byte the register table names for each view (nothing else), the path settings load the identity
 * table into the RGB to YCbCr port in its byte order before the conversion goes on, set the YCbCr
 * to RGB block to its identity form (offsets 0, gains 1.0, the control byte last) only for the
 * round trip, and turn the vertical scale-up enable alone on or off, the double buffer settings
 * write its one control byte, the luma settings load the BT.709 matrix pair (decoded back out of
 * the written bytes), and the peaking gain lands in the six gain registers only.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

volatile uint8_t *host_reg8(uint16_t a);
#define REG8(a) (*host_reg8((uint16_t)(a)))

#include "ip/colour/shp_dbg.c"
/* the luma settings go through the conversion verb of the Sharpness setting */
#undef CSC_GAIN_HI
#undef YCC_COEFS
#undef YCC_LOW_BYTES
#include "ip/colour/csc.c"
#include "tests/host/expect.h"

#define CHECK(c)      EXPECT(c, "%s", #c)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static uint8_t reg_mem[0x10000];
static unsigned long calls;
static unsigned long last_at[0x10000];
/* the RGB to YCbCr data port: every access a new byte, in order */
static uint8_t port[64];
static unsigned int port_n;

volatile uint8_t *host_reg8(uint16_t a)
{
	calls++;
	last_at[a] = calls;
	if (a == COLOR_YCC_COEF_DATA_REG && port_n < sizeof(port))
		return &port[port_n++];
	return &reg_mem[a];
}

static void clear(void)
{
	memset(reg_mem, 0, sizeof(reg_mem));
	memset(last_at, 0, sizeof(last_at));
	memset(port, 0xEE, sizeof(port));
	port_n = 0u;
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
	reg_mem[CLK_DCLK_GATE1_REG] = before;
	reg_mem[COLOR_SHP_CTRL0_REG] = 0x5Au;
	reg_mem[COLOR_SHP_CTRL1_REG] = 0xA5u;
	colour_shp_set(s);
	EXPECT(reg_mem[CLK_DCLK_GATE1_REG] == after, "clock setting %u: gate byte %02X, want %02X",
	       s, reg_mem[CLK_DCLK_GATE1_REG], after);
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
	reg_mem[CLK_DCLK_GATE1_REG] = 0xFFu;
	colour_shp_set(s);
	EXPECT(reg_mem[COLOR_SHP_DEBUG0_REG] == want, "debug setting %u: byte %02X, want %02X", s,
	       reg_mem[COLOR_SHP_DEBUG0_REG], want);
	EXPECT(calls == 1u, "debug setting %u: %lu accesses, want 1", s, calls);
	CHECK(reg_mem[COLOR_SHP_CTRL0_REG] == 0xF0u && reg_mem[COLOR_SHP_CTRL1_REG] == 0x6Cu);
	CHECK(reg_mem[CLK_DCLK_GATE1_REG] == 0xFFu);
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

/* the identity table in port order: Y = G, Cb = B, Cr = R (1.0 = high byte 04), low bytes 0 */
static const uint8_t ycc_identity[23] = {
	0x00u, 0x00u, 0x04u, 0x00u, 0x00u, 0x00u, /* Y: R, G, B */
	0x00u, 0x00u, 0x00u, 0x00u, 0x04u, 0x00u, /* Cb */
	0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, /* Cr */
	0x00u, 0x00u, 0x00u, 0x00u, 0x00u,        /* the low bits */
};

/* the diagonal table: Y = R, Cb = G, Cr = B */
static const uint8_t ycc_diagonal[23] = {
	0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x04u, 0x00u, 0x00u, 0x00u,
	0x00u, 0x00u, 0x00u, 0x00u, 0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
};

/* the CSC offset and gain bytes, P14.AC .. P14.B7 */
static const uint16_t csc_regs[] = {
	COLOR_CSC_R_OFS_HI_REG,  COLOR_CSC_R_OFS_LO_REG,  COLOR_CSC_G_OFS_HI_REG,
	COLOR_CSC_G_OFS_LO_REG,  COLOR_CSC_B_OFS_HI_REG,  COLOR_CSC_B_OFS_LO_REG,
	COLOR_CSC_R_GAIN_HI_REG, COLOR_CSC_R_GAIN_LO_REG, COLOR_CSC_G_GAIN_HI_REG,
	COLOR_CSC_G_GAIN_LO_REG, COLOR_CSC_B_GAIN_HI_REG, COLOR_CSC_B_GAIN_LO_REG,
};

static void preset_paths(void)
{
	uint8_t k;

	clear();
	reg_mem[COLOR_YCC_CTRL_REG] = 0xC0u;
	reg_mem[COLOR_CSC_CTRL_REG] = 0x13u;
	for (k = 0u; k < ARRAY_SIZE(csc_regs); k++)
		reg_mem[csc_regs[k]] = 0x5Au;
	reg_mem[SCALER_SU_CTRL_REG] = 0x21u;
	reg_mem[COLOR_SHP_DEBUG0_REG] = 0x01u;
}

/* the identity table loaded with the port open, then the conversion on */
static void expect_ycc_in(const char *what)
{
	EXPECT(port_n == sizeof(ycc_identity), "%s: %u port bytes, want 23", what, port_n);
	EXPECT(memcmp(port, ycc_identity, sizeof(ycc_identity)) == 0, "%s: identity table", what);
	EXPECT(reg_mem[COLOR_YCC_CTRL_REG] == 0x01u, "%s: conversion control %02X, want 01", what,
	       reg_mem[COLOR_YCC_CTRL_REG]);
	EXPECT(last_at[COLOR_YCC_CTRL_REG] > last_at[COLOR_YCC_COEF_DATA_REG],
	       "%s: the enable after the table", what);
}

static void test_paths(void)
{
	uint8_t k;

	/* the conversion alone: the display-side block off, its codes kept */
	preset_paths();
	colour_shp_set(COLOUR_SHP_YCC_IN);
	expect_ycc_in("ycc in");
	CHECK(reg_mem[COLOR_CSC_CTRL_REG] == 0x00u);
	for (k = 0u; k < ARRAY_SIZE(csc_regs); k++)
		EXPECT(reg_mem[csc_regs[k]] == 0x5Au, "ycc in: CSC byte %04X kept", csc_regs[k]);
	CHECK(reg_mem[SCALER_SU_CTRL_REG] == 0x21u && reg_mem[COLOR_SHP_DEBUG0_REG] == 0x01u);

	/* the round trip: offsets 0, gains 1.0 (0x400: high byte 02, low byte 00), control last */
	preset_paths();
	colour_shp_set(COLOUR_SHP_YCC_ID);
	expect_ycc_in("round trip");
	for (k = 0u; k < ARRAY_SIZE(csc_regs); k++)
		EXPECT(reg_mem[csc_regs[k]] == (k >= 6u && (k & 1u) == 0u ? 0x02u : 0x00u),
		       "round trip: CSC byte %04X = %02X", csc_regs[k], reg_mem[csc_regs[k]]);
	EXPECT(reg_mem[COLOR_CSC_CTRL_REG] == 0x11u, "round trip: CSC control %02X, want 11",
	       reg_mem[COLOR_CSC_CTRL_REG]);
	for (k = 0u; k < ARRAY_SIZE(csc_regs); k++)
		CHECK(last_at[csc_regs[k]] < last_at[COLOR_CSC_CTRL_REG]);
	CHECK(reg_mem[SCALER_SU_CTRL_REG] == 0x21u && reg_mem[COLOR_SHP_DEBUG0_REG] == 0x01u);

	/* the rotation: the diagonal table, the display-side block as in the round trip */
	preset_paths();
	colour_shp_set(COLOUR_SHP_YCC_ROT);
	CHECK(port_n == sizeof(ycc_diagonal));
	CHECK(memcmp(port, ycc_diagonal, sizeof(ycc_diagonal)) == 0);
	CHECK(reg_mem[COLOR_YCC_CTRL_REG] == 0x01u && reg_mem[COLOR_CSC_CTRL_REG] == 0x11u);
	CHECK(reg_mem[COLOR_CSC_R_GAIN_HI_REG] == 0x02u &&
	      reg_mem[COLOR_CSC_R_OFS_HI_REG] == 0x00u);

	/* both off: no table, the codes kept */
	preset_paths();
	colour_shp_set(COLOUR_SHP_YCC_OFF);
	CHECK(port_n == 0u);
	CHECK(reg_mem[COLOR_YCC_CTRL_REG] == 0x00u && reg_mem[COLOR_CSC_CTRL_REG] == 0x00u);
	CHECK(reg_mem[COLOR_CSC_R_GAIN_HI_REG] == 0x5Au);

	/* the vertical enable is bit 1, the horizontal one (bit 0) kept */
	preset_paths();
	colour_shp_set(COLOUR_SHP_VSU_ON);
	EXPECT(reg_mem[SCALER_SU_CTRL_REG] == 0x23u, "vsu on: %02X, want 23",
	       reg_mem[SCALER_SU_CTRL_REG]);
	colour_shp_set(COLOUR_SHP_VSU_OFF);
	EXPECT(reg_mem[SCALER_SU_CTRL_REG] == 0x21u, "vsu off: %02X, want 21",
	       reg_mem[SCALER_SU_CTRL_REG]);
	CHECK(port_n == 0u && reg_mem[COLOR_YCC_CTRL_REG] == 0xC0u &&
	      reg_mem[COLOR_CSC_CTRL_REG] == 0x13u);
}

/* BT.709 in 13 fraction bits, signed, rows Y / Cb / Cr by column R / G / B */
static const long luma_want[9] = { 1742, 5859, 591, -939, -3157, 4096, 4096, -3720, -376 };

/* one coefficient out of the port bytes: high, middle, then a low nibble, 19 bits signed */
static long port_coef(unsigned int i)
{
	unsigned int low = port[18u + i / 2u];
	long v = ((long)port[2u * i] << 11) | ((long)port[2u * i + 1u] << 3) |
		 (long)((i & 1u) != 0u ? (low & 7u) : ((low >> 4) & 7u));

	return (v & 0x40000L) != 0L ? v - 0x80000L : v;
}

static long csc_coef(uint16_t hi, uint8_t top_mask)
{
	return ((long)(reg_mem[hi] & top_mask) << 11) | ((long)reg_mem[hi + 1u] << 3) |
	       (long)(reg_mem[hi] >> 5);
}

/*
 * a luma setting: both tables loaded, which of the two blocks it leaves on, the offset and gain
 * bytes
 */
static void expect_luma(uint8_t s, bool in, bool out, uint16_t ofs, uint8_t gain_hi,
			uint8_t gain_lo)
{
	unsigned int i;

	preset_paths();
	colour_shp_set(s);
	EXPECT(port_n == 23u, "luma %u: %u port bytes", s, port_n);
	for (i = 0u; i < 9u; i++)
		EXPECT(port_coef(i) == luma_want[i], "luma %u: coefficient %u = %ld, want %ld", s,
		       i, port_coef(i), luma_want[i]);
	EXPECT(reg_mem[COLOR_YCC_CTRL_REG] == (in ? 0x41u : 0x00u), "luma %u: first control %02X",
	       s, reg_mem[COLOR_YCC_CTRL_REG]);
	EXPECT(reg_mem[COLOR_CSC_CTRL_REG] == (out ? 0x05u : 0x00u), "luma %u: second control %02X",
	       s, reg_mem[COLOR_CSC_CTRL_REG]);
	if (in)
		CHECK(last_at[COLOR_YCC_CTRL_REG] > last_at[COLOR_YCC_COEF_DATA_REG]);
	if (out) {
		CHECK(csc_coef(COLOR_CSC_K11_HI_REG, 0x0Fu) == 8192);
		CHECK(csc_coef(COLOR_CSC_K13_HI_REG, 0x0Fu) == 12901);
		CHECK(csc_coef(COLOR_CSC_K22_HI_REG, 0x03u) == 1535);
		CHECK(csc_coef(COLOR_CSC_K23_HI_REG, 0x03u) == 3835);
		CHECK(csc_coef(COLOR_CSC_K32_HI_REG, 0x0Fu) == 15201);
		CHECK((reg_mem[COLOR_CSC_K11_HI_REG] & 0x10u) == 0u);
		CHECK((reg_mem[COLOR_CSC_K22_HI_REG] & 0x1Cu) == 0u);
		CHECK(last_at[COLOR_CSC_K32_LO_REG] < last_at[COLOR_CSC_CTRL_REG]);
	}
	for (i = 0u; i < 3u; i++) {
		EXPECT(reg_mem[csc_regs[2u * i]] == HI8(ofs) &&
			       reg_mem[csc_regs[2u * i + 1u]] == LO8(ofs),
		       "luma %u: offset %u", s, i);
		EXPECT(reg_mem[csc_regs[6u + 2u * i]] == gain_hi &&
			       reg_mem[csc_regs[7u + 2u * i]] == gain_lo,
		       "luma %u: gain %u", s, i);
	}
	CHECK(reg_mem[SCALER_SU_CTRL_REG] == 0x21u && reg_mem[COLOR_SHP_DEBUG0_REG] == 0x01u);
}

static void test_luma(void)
{
	expect_luma(COLOUR_SHP_LUMA_IN, true, false, 0u, 0x02u, 0x00u);
	expect_luma(COLOUR_SHP_LUMA_OUT, false, true, 0u, 0x02u, 0x00u);
	expect_luma(COLOUR_SHP_LUMA, true, true, 0u, 0x02u, 0x00u);
	/* the expansion codes of design:range: offset F06E, gain 1192 (high byte 02, low byte 54)
	 */
	expect_luma(COLOUR_SHP_LUMA_RANGE, true, true, 0xF06Eu, 0x02u, 0x54u);
}

/* the double buffer settings: one whole-byte write of its control byte, no other access */
static void expect_dbuf(uint8_t s, uint8_t before, uint8_t want)
{
	clear();
	reg_mem[SCALER_DBUF_CTRL_REG] = before;
	colour_shp_set(s);
	EXPECT(reg_mem[SCALER_DBUF_CTRL_REG] == want, "double buffer setting %u: %02X, want %02X",
	       s, reg_mem[SCALER_DBUF_CTRL_REG], want);
	EXPECT(calls == 1u, "double buffer setting %u: %lu accesses, want 1", s, calls);
}

static void test_double_buffer(void)
{
	/* enable in bit 7, ready in bit 6 */
	expect_dbuf(COLOUR_SHP_DBUF_OFF, 0x80u, 0x00u);
	expect_dbuf(COLOUR_SHP_DBUF_ON, 0x00u, 0x80u);
	expect_dbuf(COLOUR_SHP_DBUF_APPLY, 0x80u, 0xC0u);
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
	test_paths();
	test_luma();
	test_double_buffer();
	test_gain();
	return expect_summary("test_shp");
}
