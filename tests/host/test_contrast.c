// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the Contrast setting (ip/colour/contrast.c, design:colour "Contrast") on a model of
 * the gain / offset port: 50 = with the preset Native the stage off, no code written; every other
 * setting one gain code on the three channels, 1/128 of unity a step (0 = 1248, 100 = 2848), low
 * bits 0, the stage bit last, the offset codes and the other bits of the control register left
 * alone. The colour preset (design:colour "Colour presets") takes its part off each channel at
 * every setting.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

volatile uint8_t *host_reg8(uint16_t a);
#define REG8(a) (*host_reg8((uint16_t)(a)))

#include "ip/colour/contrast.c"
#include "tests/host/expect.h"

#define FILL 0x5Au /* the stage bit (bit 1) reads on, the offset bit (bit 0) off */

static uint8_t reg_mem[0x10000];
static uint8_t port[256];
static unsigned int port_n;
static uint16_t last_addr;

/* a data access goes to the byte at the index, which then steps up */
volatile uint8_t *host_reg8(uint16_t a)
{
	last_addr = a;
	if (a == COLOR_CB_DATA_REG) {
		port_n++;
		return &port[reg_mem[COLOR_CB_IDX_REG]++];
	}
	return &reg_mem[a];
}

static void set_both(uint8_t setting, uint8_t preset)
{
	memset(reg_mem, FILL, sizeof(reg_mem));
	memset(port, FILL, sizeof(port));
	port_n = 0u;
	colour_contrast_prepare(setting, preset);
	EXPECT(port_n == 0u && reg_mem[COLOR_PROC_CTRL_REG] == FILL, "%s",
	       "prepare writes nothing");
	colour_contrast();
}

static void set(uint8_t setting)
{
	set_both(setting, COLOUR_PRESET_NATIVE);
}

/*
 * the 1 / 256 of the gain code each channel loses, computed apart from the generator (panel white
 * 0.306 0.320, whites D65, 5000 K, 9300 K, gamma 2.2)
 */
static const uint8_t want_cut[COLOUR_PRESETS][3] = {
	[COLOUR_PRESET_NATIVE] = { 0u, 0u, 0u }, [COLOUR_PRESET_NEUTRAL] = { 0u, 3u, 12u },
	[COLOUR_PRESET_WARM] = { 0u, 26u, 62u }, [COLOUR_PRESET_COOL] = { 40u, 21u, 0u },
	[COLOUR_PRESET_SRGB] = { 0u, 0u, 0u }, /* white in its matrix */
};

static void test_presets(void)
{
	unsigned int p, s, i, base, code[3];

	for (p = COLOUR_PRESET_NEUTRAL; p < COLOUR_PRESETS; p++) {
		for (s = 0u; s <= CONTRAST_SETTING_MAX; s++) {
			set_both((uint8_t)s, (uint8_t)p);
			base = 1248u + 16u * s;
			for (i = 0u; i < 3u; i++) {
				code[i] = base * (256u - want_cut[p][i]) / 256u;
				EXPECT(port[3u + i] == code[i] >> 4,
				       "preset %u setting %u channel %u: %02X, want code %u", p, s,
				       i, port[3u + i], code[i]);
			}
			EXPECT(port[0x21] == ((code[0] & 15u) << 4 | (code[1] & 15u)) &&
				       port[0x22] == (code[2] & 15u) << 4 && port_n == 5u,
			       "preset %u setting %u: low bits %02X %02X, %u port bytes", p, s,
			       port[0x21], port[0x22], port_n);
			EXPECT(reg_mem[COLOR_PROC_CTRL_REG] == (FILL | 0x02u) &&
				       last_addr == COLOR_PROC_CTRL_REG,
			       "preset %u setting %u: the stage bit on, last", p, s);
		}
	}
	set_both(CONTRAST_UNITY, COLOUR_PRESET_NEUTRAL);
	EXPECT(port[3] == 0x80u && port[4] == 0x7Eu && port[5] == 0x7Au, "%s",
	       "neutral: codes 2048, 2024, 1952");
}

int main(void)
{
	unsigned int s, i, code;

	set(CONTRAST_UNITY);
	EXPECT(reg_mem[COLOR_PROC_CTRL_REG] == (FILL & ~0x02u) && port_n == 0u,
	       "50: control %02X, %u port bytes, want the stage off and none",
	       reg_mem[COLOR_PROC_CTRL_REG], port_n);
	for (s = 0u; s <= CONTRAST_SETTING_MAX; s++) {
		if (s == CONTRAST_UNITY)
			continue;
		set((uint8_t)s);
		code = 1248u + 16u * s;
		for (i = 0u; i < 3u; i++)
			EXPECT(port[3u + i] == code >> 4, "setting %u channel %u: %02X", s, i,
			       port[3u + i]);
		EXPECT(port[0x21] == 0u && port[0x22] == 0u && port_n == 5u,
		       "setting %u: low bits %02X %02X, %u port bytes", s, port[0x21], port[0x22],
		       port_n);
		EXPECT(reg_mem[COLOR_PROC_CTRL_REG] == (FILL | 0x02u) &&
			       last_addr == COLOR_PROC_CTRL_REG,
		       "setting %u: the stage bit on, last", s);
	}
	test_presets();
	return expect_summary("test_contrast");
}
