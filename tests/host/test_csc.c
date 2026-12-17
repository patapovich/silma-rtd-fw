// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the range expansion verb (ip/colour/csc.c, design:range) on a register array: the
 * bytes it leaves in the offset, gain and control registers and the write order (codes before
 * the control byte). The expected bytes are the ones the desk model and the emu2 model use
 * (range_model.py: offset F0 6E, gain 02 54, control 11), so a
 * change of spec/colour/range.tsv shows here first.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

volatile uint8_t *host_reg8(uint16_t a);
#define REG8(a) (*host_reg8((uint16_t)(a)))

#include "ip/colour/csc.c"
#include "tests/host/expect.h"

#define REG_SPACE 0x10000UL
#define LOG_MAX   32u

static uint8_t reg_mem[REG_SPACE];
static uint16_t log_addr[LOG_MAX];
static uint8_t log_n;

volatile uint8_t *host_reg8(uint16_t a)
{
	if (log_n < LOG_MAX)
		log_addr[log_n] = a;
	log_n++;
	return &reg_mem[a];
}

static void reset(void)
{
	memset(reg_mem, 0, sizeof(reg_mem));
	log_n = 0u;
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
	colour_csc_expand(true);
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
	EXPECT(log_n == 13u, "13 writes, got %u", log_n);
	EXPECT(log_addr[log_n - 1u] == COLOR_CSC_CTRL_REG, "the control byte last");
	for (i = 0u; i + 1u < log_n && i < LOG_MAX; i++)
		EXPECT(log_addr[i] != COLOR_CSC_CTRL_REG, "control byte written before code %u", i);
	EXPECT(RANGE_GAIN == 1192u && RANGE_OFFSET == 0xF06Eu, "codes %lu %lX",
	       (unsigned long)RANGE_GAIN, (unsigned long)RANGE_OFFSET);
}

/* off: the control byte only, the block passes the picture (reset state 00) */
static void test_off(void)
{
	reset();
	reg_mem[COLOR_CSC_CTRL_REG] = 0x11u;
	reg_mem[COLOR_CSC_R_GAIN_HI_REG] = 0x02u;
	colour_csc_expand(false);
	EXPECT(log_n == 1u && log_addr[0] == COLOR_CSC_CTRL_REG,
	       "off writes the control byte only");
	EXPECT(reg_mem[COLOR_CSC_CTRL_REG] == 0x00u, "control %02X, want 00",
	       reg_mem[COLOR_CSC_CTRL_REG]);
	EXPECT(reg_mem[COLOR_CSC_R_GAIN_HI_REG] == 0x02u, "codes left as they were");
}

int main(void)
{
	test_on();
	test_off();
	return expect_summary("test_csc");
}
