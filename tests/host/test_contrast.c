// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the Contrast setting (ip/colour/contrast.c, design:colour "Contrast") on a model of
 * the gain / offset port: 50 = with the preset Native the stage off, no code written; every other
 * setting one gain code on the three channels, 1/128 of unity a step (0 = 1248, 100 = 2848), low
 * bits 0, the stage bit last, the offset codes and the other bits of the control register left
 * alone. The colour preset (design:colour "Colour presets") takes its part off each channel at
 * every setting. The user colours take their own part off each channel and put their black levels
 * in the offset codes; the offset stage is off again with every other preset.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

volatile uint8_t *host_reg8(uint16_t a);
#define REG8(a) (*host_reg8((uint16_t)(a)))

#include "ip/colour/contrast.c"
#include "tests/host/expect.h"

/* the white of a table behind the gain stage (ip/colour/srgb.c): here every cut + 1 */
void colour_gamma_cuts(uint8_t *c, uint8_t form)
{
	uint8_t i;

	for (i = 0u; form != 0u && i < COLOUR_PRESET_CHANNELS; i++)
		c[i]++;
}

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
	colour_contrast_prepare(setting, preset, 0u);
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
 * 0.2999 0.3128, whites D65, 5000 K, 9300 K, gamma 2.155)
 */
static const uint8_t want_cut[COLOUR_PRESETS][3] = {
	[COLOUR_PRESET_NATIVE] = { 0u, 0u, 0u }, [COLOUR_PRESET_NEUTRAL] = { 0u, 6u, 22u },
	[COLOUR_PRESET_WARM] = { 0u, 27u, 69u }, [COLOUR_PRESET_COOL] = { 30u, 15u, 0u },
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
	EXPECT(port[3] == 0x80u && port[4] == 0x7Du && port[5] == 0x75u, "%s",
	       "neutral: codes 2048, 2000, 1872");
}

/*
 * the user colours on gains and black levels of their VCP range: gain v keeps (v + 1) / 256 of the
 * code, black level b is the offset code 0x200 - 128 + b
 */
static void test_user(void)
{
	static const uint8_t vals[] = { 0u, 1u, 2u, 3u, 127u, 128u, 129u, 200u, 254u, 255u };
	static const uint8_t cts[] = { 0u, CONTRAST_UNITY, CONTRAST_SETTING_MAX };
	unsigned int a, b, s, i, code, ofs_v[3], base, lo;
	uint8_t g[3], k[3];
	bool blacks;

	for (s = 0u; s < sizeof(cts); s++) {
		for (a = 0u; a < sizeof(vals); a++) {
			for (b = 0u; b < sizeof(vals); b++) {
				blacks = false;
				for (i = 0u; i < 3u; i++) {
					g[i] = vals[(a + 3u * i) % sizeof(vals)];
					k[i] = vals[(b + 4u * i) % sizeof(vals)];
					if (b == 5u)
						k[i] = 128u; /* no black level at all */
					blacks = blacks || k[i] != 128u;
					colour_user[i] = (uint8_t)(255u - g[i]);
					colour_user[3u + i] = (uint8_t)(k[i] ^ 128u);
					ofs_v[i] = 0x180u + k[i];
				}
				set_both(cts[s], COLOUR_PRESET_USER);
				base = 1248u + 16u * cts[s];
				lo = 0u;
				for (i = 0u; i < 3u; i++) {
					code = base * (g[i] + 1u) / 256u;
					EXPECT(port[3u + i] == code >> 4 &&
						       (i == 2u ? port[0x22] >> 4 :
							i == 1u ? port[0x21] & 15u :
								  port[0x21] >> 4) == (code & 15u),
					       "contrast %u gain %u channel %u: %02X, want code %u",
					       cts[s], g[i], i, port[3u + i], code);
					lo |= (ofs_v[i] & 3u) << (6u - 2u * i);
					EXPECT(port[i] == (blacks ? ofs_v[i] >> 2 : FILL),
					       "black %u channel %u: %02X", k[i], i, port[i]);
				}
				EXPECT(port[0x20] == (blacks ? lo : FILL) &&
					       port_n == (blacks ? 9u : 5u) && port[6] == FILL &&
					       port[0x23] == FILL,
				       "low bits %02X, want %02X, %u port bytes", port[0x20], lo,
				       port_n);
				EXPECT((reg_mem[COLOR_PROC_CTRL_REG] & 3u) == (blacks ? 3u : 2u),
				       "stage bits %02X", reg_mem[COLOR_PROC_CTRL_REG]);
			}
		}
	}
	/* another preset turns the offset stage off, once, also with the gain stage off */
	colour_user[3] = 1u;
	set_both(CONTRAST_UNITY, COLOUR_PRESET_USER);
	colour_contrast_prepare(CONTRAST_UNITY, COLOUR_PRESET_NATIVE, 0u);
	colour_contrast();
	EXPECT((reg_mem[COLOR_PROC_CTRL_REG] & 3u) == 0u, "native after the user colours: %02X",
	       reg_mem[COLOR_PROC_CTRL_REG]);
	reg_mem[COLOR_PROC_CTRL_REG] |= 1u;
	colour_contrast();
	EXPECT((reg_mem[COLOR_PROC_CTRL_REG] & 3u) == 1u, "%s",
	       "no write to an offset stage not used");
	/* a gamma table behind the stage: its cuts, each 8 codes lower here; Native stays off */
	colour_contrast_prepare(CONTRAST_UNITY, COLOUR_PRESET_WARM, 1u);
	colour_contrast();
	EXPECT(port[3] == (2040u >> 4) && port[4] == ((2048u - 28u * 8u) >> 4) &&
		       port[5] == ((2048u - 70u * 8u) >> 4) && (reg_mem[COLOR_PROC_CTRL_REG] & 2u),
	       "a table: %02X %02X %02X", port[3], port[4], port[5]);
	colour_contrast_prepare(CONTRAST_UNITY, COLOUR_PRESET_NATIVE, 1u);
	colour_contrast();
	EXPECT(!(reg_mem[COLOR_PROC_CTRL_REG] & 2u), "%s", "native with a table: no gain");
	/* the matrix has the white: the Contrast alone in the gains, no black level written */
	colour_user[3] = 1u;
	colour_white.in_matrix = 1u;
	for (i = 0u; i < 2u; i++) {
		set_both(70u, i != 0u ? COLOUR_PRESET_USER : COLOUR_PRESET_WARM);
		code = 1248u + 16u * 70u;
		EXPECT(port[3] == code >> 4 && port[4] == code >> 4 && port[5] == code >> 4 &&
			       port[0x21] == 0u && port[0x22] == 0u && port_n == 5u,
		       "without the white: %02X %02X %02X", port[3], port[4], port[5]);
	}
	EXPECT(colour_white.black[0] == 1u, "%s", "the black level is kept for the matrix");
	colour_white.in_matrix = 0u;
	/* cleared memory = the exact picture */
	memset(colour_user, 0, sizeof(colour_user));
	set_both(CONTRAST_UNITY, COLOUR_PRESET_USER);
	EXPECT(port[3] == 0x80u && port[4] == 0x80u && port[5] == 0x80u && port[0x21] == 0u &&
		       port[0x22] == 0u && port_n == 5u,
	       "%s", "no user value: the unity codes");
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
	test_user();
	return expect_summary("test_contrast");
}
