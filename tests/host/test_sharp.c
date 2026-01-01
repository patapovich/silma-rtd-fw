// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the Sharpness steps (ip/colour/sharp.c, design:colour "Sharpness") on a register
 * array: off = the block on with every part off; steps 1 .. 4 = the edge
 * peaking alone with gain 4, 8, 16, 32 on both sides, the byte with the block enable last (the
 * settings of the bench reads).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

volatile uint8_t *host_reg8(uint16_t a);
#define REG8(a) (*host_reg8((uint16_t)(a)))

#include "ip/colour/sharp.c"
#include "tests/host/expect.h"

static uint8_t reg_mem[0x10000];
static uint16_t last_addr;
static unsigned int calls;

volatile uint8_t *host_reg8(uint16_t a)
{
	last_addr = a;
	calls++;
	return &reg_mem[a];
}

static void set(uint8_t step)
{
	memset(reg_mem, 0x5A, sizeof(reg_mem));
	calls = 0u;
	colour_sharp(step);
}

int main(void)
{
	static const uint8_t gain[] = { 4u, 8u, 16u, 32u };
	uint8_t s;

	/* the first show turns the block on: a step later only turns a part on */
	set(SHARP_OFF);
	EXPECT(reg_mem[COLOR_SHP_CTRL0_REG] == 0x80u && reg_mem[COLOR_SHP_CTRL1_REG] == 0x00u,
	       "off, never on: control %02X %02X, want 80 00", reg_mem[COLOR_SHP_CTRL0_REG],
	       reg_mem[COLOR_SHP_CTRL1_REG]);
	EXPECT(last_addr == COLOR_SHP_CTRL0_REG, "off, never on: the enable byte last");
	/* after a step the enable stays on, every part off */
	set(SHARP_SETTING_MAX);
	colour_sharp(SHARP_OFF);
	EXPECT(reg_mem[COLOR_SHP_CTRL0_REG] == 0x80u && reg_mem[COLOR_SHP_CTRL1_REG] == 0x00u,
	       "off after a step: control %02X %02X, want 80 00", reg_mem[COLOR_SHP_CTRL0_REG],
	       reg_mem[COLOR_SHP_CTRL1_REG]);
	EXPECT(last_addr == COLOR_SHP_CTRL0_REG, "off after a step: the enable byte last");
	EXPECT(sizeof(gain) == SHARP_SETTING_MAX, "a gain for every step");
	for (s = 1u; s <= SHARP_SETTING_MAX; s++) {
		set(s);
		EXPECT(reg_mem[COLOR_SHP_EDGE_GAIN_POS_REG] == gain[s - 1u] &&
			       reg_mem[COLOR_SHP_EDGE_GAIN_NEG_REG] == gain[s - 1u],
		       "step %u: gains %u %u", s, reg_mem[COLOR_SHP_EDGE_GAIN_POS_REG],
		       reg_mem[COLOR_SHP_EDGE_GAIN_NEG_REG]);
		EXPECT(reg_mem[COLOR_SHP_CTRL0_REG] == 0xC0u &&
			       reg_mem[COLOR_SHP_CTRL1_REG] == 0x00u,
		       "step %u: control %02X %02X, want C0 00", s, reg_mem[COLOR_SHP_CTRL0_REG],
		       reg_mem[COLOR_SHP_CTRL1_REG]);
		EXPECT(last_addr == COLOR_SHP_CTRL0_REG, "step %u: the enable last", s);
	}
	return expect_summary("test_sharp");
}
