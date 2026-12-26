// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the colour conversion verb (ip/colour/csc.c, design:range, design:colour
 * "Sharpness") on a register array: the bytes it leaves in the offset, gain and control registers
 * and the write order (codes before the control bytes). Range
 * expansion: the expected bytes are the ones the desk model and the emu2 model use
 * (offset F0 6E, gain 02 54, control 11), so a
 * change of spec/colour/range.tsv shows here first. Luma form: the BT.709 pair decoded back out of
 * the written bytes; a running first conversion keeps its table (no load, which would turn it off).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

volatile uint8_t *host_reg8(uint16_t a);
#define REG8(a) (*host_reg8((uint16_t)(a)))

#include "ip/colour/csc.c"
#include "tests/host/expect.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define REG_SPACE 0x10000UL
#define LOG_MAX   64u

static uint8_t reg_mem[REG_SPACE];
static uint16_t log_addr[LOG_MAX];
static uint8_t log_n;
static uint8_t port[32];
static uint8_t port_n;

volatile uint8_t *host_reg8(uint16_t a)
{
	if (log_n < LOG_MAX)
		log_addr[log_n] = a;
	log_n++;
	/* the RGB to YCbCr data port: every access a new byte, in order */
	if (a == COLOR_YCC_COEF_DATA_REG && port_n < sizeof(port))
		return &port[port_n++];
	return &reg_mem[a];
}

static void reset(void)
{
	memset(reg_mem, 0, sizeof(reg_mem));
	log_n = 0u;
	port_n = 0u;
}

/* the expansion codes of the desk model (rows of spec/colour/range.tsv) */
static void test_on(void)
{
	static const uint16_t pairs[] = { COLOR_CSC_R_OFS_HI_REG, COLOR_CSC_G_OFS_HI_REG,
					  COLOR_CSC_B_OFS_HI_REG };
	static const uint16_t gains[] = { COLOR_CSC_R_GAIN_HI_REG, COLOR_CSC_G_GAIN_HI_REG,
					  COLOR_CSC_B_GAIN_HI_REG };
	uint8_t i;

	reset();
	colour_csc_prepare(COLOUR_CSC_EXPAND);
	EXPECT(log_n == 13u && reg_mem[COLOR_CSC_CTRL_REG] == 0u, "the codes first, got %u", log_n);
	colour_csc_first(COLOUR_CSC_EXPAND);
	colour_csc_set(COLOUR_CSC_EXPAND);
	for (i = 0u; i < 3u; i++) {
		EXPECT(reg_mem[pairs[i]] == 0xF0u && reg_mem[pairs[i] + 1u] == 0x6Eu,
		       "channel %u offset %02X %02X, want F0 6E", i, reg_mem[pairs[i]],
		       reg_mem[pairs[i] + 1u]);
		EXPECT(reg_mem[gains[i]] == 0x02u && reg_mem[gains[i] + 1u] == 0x54u,
		       "channel %u gain %02X %02X, want 02 54", i, reg_mem[gains[i]],
		       reg_mem[gains[i] + 1u]);
	}
	EXPECT(reg_mem[COLOR_CSC_CTRL_REG] == 0x11u, "control %02X, want 11",
	       reg_mem[COLOR_CSC_CTRL_REG]);
	/* the first control byte, looks at the 4:2:2 byte and the codes, the second control byte */
	EXPECT(log_n == 17u, "17 accesses, got %u", log_n);
	EXPECT(log_addr[log_n - 1u] == COLOR_CSC_CTRL_REG, "the control byte last");
	EXPECT(log_addr[log_n - 4u] == COLOR_YCC_CTRL_REG && reg_mem[COLOR_YCC_CTRL_REG] == 0x40u,
	       "the first conversion off before it");
	EXPECT(RANGE_GAIN == 1192u && RANGE_OFFSET == 0xF06Eu, "codes %lu %lX",
	       (unsigned long)RANGE_GAIN, (unsigned long)RANGE_OFFSET);
}

/* off: the control byte only, the block passes the picture (reset state 00) */
static void test_off(void)
{
	reset();
	reg_mem[COLOR_CSC_CTRL_REG] = 0x11u;
	reg_mem[COLOR_YCC_CTRL_REG] = 0x41u;
	reg_mem[COLOR_CSC_R_GAIN_HI_REG] = 0x02u;
	colour_csc_prepare(0u);
	log_n = 0u;
	colour_csc_first(0u);
	colour_csc_set(0u);
	EXPECT(log_n == 3u && log_addr[0] == COLOR_YCC_CTRL_REG &&
		       log_addr[1] == COLOR_CHROMA_CTRL_REG && log_addr[2] == COLOR_CSC_CTRL_REG,
	       "off writes the two control bytes only");
	/* the shift would act before the enable that waits: it stays */
	EXPECT(reg_mem[COLOR_YCC_CTRL_REG] == 0x40u, "first control %02X, want 40",
	       reg_mem[COLOR_YCC_CTRL_REG]);
	EXPECT(reg_mem[COLOR_CSC_CTRL_REG] == 0x00u, "control %02X, want 00",
	       reg_mem[COLOR_CSC_CTRL_REG]);
	EXPECT(reg_mem[COLOR_CSC_R_GAIN_HI_REG] == 0x02u, "codes left as they were");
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

/* the luma form with one set of offset and gain codes, from the first conversion @ycc before */
static void expect_luma(uint8_t form, uint8_t ycc, uint16_t ofs, uint8_t gain_hi, uint8_t gain_lo)
{
	bool load = (ycc & 1u) == 0u;
	unsigned int prep;
	uint8_t i;

	reset();
	reg_mem[COLOR_YCC_CTRL_REG] = ycc;
	reg_mem[COLOR_CSC_CTRL_REG] = load ? 0u : 0x05u; /* both run or none */
	colour_csc_prepare(form);
	EXPECT(reg_mem[COLOR_YCC_CTRL_REG] == (load ? 0x40u : ycc) &&
		       reg_mem[COLOR_CSC_CTRL_REG] == (load ? 0u : 0x05u),
	       "form %u from %02X: prepared, nothing on yet", form, ycc);
	EXPECT(load || (log_n == 2u && reg_mem[COLOR_CSC_K11_LO_REG] == 0u),
	       "the luma form runs: two reads, no write, got %u", log_n);
	prep = log_n;
	colour_csc_first(form);
	EXPECT(log_n - prep == 2u && log_addr[prep] == COLOR_YCC_CTRL_REG,
	       "form %u: one write and a look at the 4:2:2 byte", form);
	colour_csc_set(form);
	/* codes in the blank only when the block runs with other ones */
	EXPECT(log_n - prep == (load || ofs == 0u ? 4u : 16u), "form %u: %u accesses in the blank",
	       form, log_n - prep);
	EXPECT(port_n == (load ? 23u : 0u), "form %u from %02X: %u port bytes", form, ycc, port_n);
	for (i = 0u; load && i < 9u; i++)
		EXPECT(port_coef(i) == luma_want[i], "coefficient %u = %ld, want %ld", i,
		       port_coef(i), luma_want[i]);
	EXPECT(!load || (csc_coef(COLOR_CSC_K11_HI_REG, 0x0Fu) == 8192 &&
			 csc_coef(COLOR_CSC_K13_HI_REG, 0x0Fu) == 12901 &&
			 csc_coef(COLOR_CSC_K22_HI_REG, 0x03u) == 1535 &&
			 csc_coef(COLOR_CSC_K23_HI_REG, 0x03u) == 3835 &&
			 csc_coef(COLOR_CSC_K32_HI_REG, 0x0Fu) == 15201),
	       "form %u: the inverse matrix", form);
	EXPECT(reg_mem[COLOR_CSC_R_OFS_HI_REG] == HI8(ofs) &&
		       reg_mem[COLOR_CSC_G_OFS_LO_REG] == LO8(ofs) &&
		       reg_mem[COLOR_CSC_B_OFS_HI_REG] == HI8(ofs) &&
		       reg_mem[COLOR_CSC_R_GAIN_HI_REG] == gain_hi &&
		       reg_mem[COLOR_CSC_G_GAIN_LO_REG] == gain_lo &&
		       reg_mem[COLOR_CSC_B_GAIN_HI_REG] == gain_hi,
	       "form %u: offset %04X gain %02X %02X", form, ofs, gain_hi, gain_lo);
	EXPECT(reg_mem[COLOR_YCC_CTRL_REG] == 0x41u && reg_mem[COLOR_CSC_CTRL_REG] == 0x05u,
	       "form %u: control bytes %02X %02X, want 41 05", form, reg_mem[COLOR_YCC_CTRL_REG],
	       reg_mem[COLOR_CSC_CTRL_REG]);
	EXPECT(log_n <= LOG_MAX && log_addr[log_n - 1u] == COLOR_CSC_CTRL_REG,
	       "form %u: the second control byte last", form);
}

static void test_luma(void)
{
	expect_luma(COLOUR_CSC_LUMA, 0x00u, 0u, 0x02u, 0x00u);
	expect_luma(COLOUR_CSC_LUMA | COLOUR_CSC_EXPAND, 0x00u, 0xF06Eu, 0x02u, 0x54u);
	/* on already: the table and the enable stay */
	expect_luma(COLOUR_CSC_LUMA | COLOUR_CSC_EXPAND, 0x41u, 0xF06Eu, 0x02u, 0x54u);
}

/* the coefficients of a YCbCr input: K11, K13, K22, K23, K32 by matrix and range */
static const struct {
	uint8_t form;
	uint16_t k[5];
} ycc_want[] = {
	{ COLOUR_CSC_YCC_601, { 8192u, 11485u, 2819u, 5850u, 14516u } },
	{ COLOUR_CSC_YCC_601 | COLOUR_CSC_EXPAND, { 9539u, 13075u, 3209u, 6660u, 16525u } },
	{ COLOUR_CSC_YCC_709, { 8192u, 12901u, 1535u, 3835u, 15201u } },
	{ COLOUR_CSC_YCC_709 | COLOUR_CSC_EXPAND, { 9539u, 14686u, 1747u, 4366u, 17305u } },
	{ COLOUR_CSC_YCC_2020, { 8192u, 12080u, 1348u, 4681u, 15412u } },
	{ COLOUR_CSC_YCC_2020 | COLOUR_CSC_EXPAND, { 9539u, 13752u, 1535u, 5328u, 17545u } },
};

/* one channel of the block for a grey of @y (12 bits, Cb and Cr at mid-scale) */
static long grey_out(long y)
{
	long ofs = (long)reg_mem[COLOR_CSC_G_OFS_HI_REG] << 8 | reg_mem[COLOR_CSC_G_OFS_LO_REG];
	long v = csc_coef(COLOR_CSC_K11_HI_REG, 0x0Fu) * y / 512;

	return (v + (ofs >= 0x8000L ? ofs - 0x10000L : ofs)) / 16;
}

static void expect_ycc(uint8_t i, const char *what)
{
	EXPECT(csc_coef(COLOR_CSC_K11_HI_REG, 0x0Fu) == ycc_want[i].k[0] &&
		       csc_coef(COLOR_CSC_K13_HI_REG, 0x0Fu) == ycc_want[i].k[1] &&
		       csc_coef(COLOR_CSC_K22_HI_REG, 0x03u) == ycc_want[i].k[2] &&
		       csc_coef(COLOR_CSC_K23_HI_REG, 0x03u) == ycc_want[i].k[3] &&
		       csc_coef(COLOR_CSC_K32_HI_REG, 0x0Fu) == ycc_want[i].k[4],
	       "YCbCr %u %s: the matrix", i, what);
	EXPECT(reg_mem[COLOR_CSC_CTRL_REG] == 0x05u && reg_mem[COLOR_YCC_CTRL_REG] == 0x40u,
	       "YCbCr %u %s: control bytes %02X %02X, want 05 40", i, what,
	       reg_mem[COLOR_CSC_CTRL_REG], reg_mem[COLOR_YCC_CTRL_REG]);
	EXPECT(reg_mem[COLOR_CSC_R_GAIN_HI_REG] == 0x02u &&
		       reg_mem[COLOR_CSC_B_GAIN_LO_REG] == 0x00u,
	       "YCbCr %u %s: gain 1.0", i, what);
	if ((ycc_want[i].form & COLOUR_CSC_EXPAND) != 0u)
		EXPECT(grey_out(16L * 16L) == 0 && grey_out(235L * 16L) == 255L * 16L,
		       "YCbCr %u %s: black %ld, white %ld", i, what, grey_out(16L * 16L),
		       grey_out(235L * 16L));
	else
		EXPECT(grey_out(0) == 0 && grey_out(255L * 16L) == 255L * 16L,
		       "YCbCr %u %s: full range", i, what);
}

static void apply(uint8_t form)
{
	colour_csc_prepare(form);
	colour_csc_first(form);
	colour_csc_set(form);
	log_n = 0u;
	port_n = 0u;
}

/* design:ycc: every matrix from the reset state and after every other form */
static void test_ycc(void)
{
	static const uint8_t rgb[] = { 0u, COLOUR_CSC_EXPAND, COLOUR_CSC_LUMA,
				       COLOUR_CSC_LUMA | COLOUR_CSC_EXPAND };
	uint8_t i;
	uint8_t j;

	for (i = 0u; i < ARRAY_SIZE(ycc_want); i++) {
		reset();
		apply(ycc_want[i].form);
		expect_ycc(i, "from reset");
		for (j = 0u; j < ARRAY_SIZE(ycc_want); j++) {
			apply(ycc_want[j].form);
			apply(ycc_want[i].form);
			expect_ycc(i, "after another");
		}
		for (j = 0u; j < sizeof(rgb); j++) {
			apply(rgb[j]);
			apply(ycc_want[i].form);
			expect_ycc(i, "after RGB");
			/* and the RGB form after it is as from the reset state */
			apply(rgb[j]);
			EXPECT(rgb[j] == 0u ||
				       reg_mem[COLOR_CSC_R_OFS_LO_REG] ==
					       ((rgb[j] & COLOUR_CSC_EXPAND) != 0u ? 0x6Eu : 0u),
			       "RGB form %u after YCbCr %u: offset", rgb[j], i);
			EXPECT((rgb[j] & COLOUR_CSC_LUMA) == 0u ||
				       csc_coef(COLOR_CSC_K13_HI_REG, 0x0Fu) == 12901,
			       "RGB form %u after YCbCr %u: matrix", rgb[j], i);
		}
	}
	/* 4:2:2: its conversion on, off again with the next 4:4:4 or RGB input, else not written */
	reset();
	apply(COLOUR_CSC_YCC_709 | COLOUR_CSC_HALF);
	EXPECT(reg_mem[COLOR_CHROMA_CTRL_REG] == 0x08u, "4:2:2: %02X, want 08",
	       reg_mem[COLOR_CHROMA_CTRL_REG]);
	apply(COLOUR_CSC_YCC_709);
	EXPECT(reg_mem[COLOR_CHROMA_CTRL_REG] == 0u, "4:4:4 after 4:2:2: %02X",
	       reg_mem[COLOR_CHROMA_CTRL_REG]);
}

int main(void)
{
	test_on();
	test_off();
	test_luma();
	test_ycc();
	return expect_summary("test_csc");
}
