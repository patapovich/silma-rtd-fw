// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The colour preset sRGB (ip/colour/srgb.h). The load orders are those of ip/colour/colour.c,
 * proven there one by one and as a
 * chain; here with the tables of one curve, in every image with room. The
 * matrix is in ip/colour/srgb_matrix.c.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour_pipe.h"
#include "ip/colour/colour_presets.h"
#include "ip/colour/colour_srgb.h"
#include "ip/colour/srgb.h"

#if COLOUR_SRGB_IMAGE

/*
 * interface codes of srgb_at: below SRGB_LOADED the next byte of srgb_og to load,
 * SRGB_OFF = nothing loaded, the zero of the cleared memory
 */
#define SRGB_OFF    0u
#define SRGB_LOADED SRGB_OG_BYTES /* tables in place, stages off */
#define SRGB_ON     (SRGB_OG_BYTES + 1u)

static uint8_t XDATA srgb_at;

STATIC_ASSERT(SRGB_ON <= U8_MAX, "srgb_at holds every place of the stream and the codes");

/*
 * the running node value holds a 12-bit code in sixteenths, so a step of 2, 4, 8 or 16
 * nodes divides without a rest and white (4080) fits 16 bits
 */
#define SRGB_ACC_SHIFT 4u
/* colour.curve: from it to a 14-bit node value, rounded half up */
#define SRGB_NODE_SHIFT (SRGB_ACC_SHIFT - (COLOUR_GAMMA_OUT_BITS - COLOUR_GAMMA_IN_BITS))
#define SRGB_ACC_HALF   (1u << (SRGB_NODE_SHIFT - 1u))

/* the input gamma, one table for the three channels */
static void srgb_ig_load(void)
{
	uint8_t i;

	reg_wr(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_PCM_MODE_ON);
	reg_wr(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_PCM_MODE_ON | COLOR_IG_CTRL_IG_ACCESS_PORT_ON |
					  COLOR_IG_CTRL_IG_CHANNEL_CTRL_RED |
					  COLOR_IG_CTRL_IG_MODE_SEL_ONE);
	i = 0u;
	do {
		reg_wr(COLOR_IG_DATA_REG, srgb_ig[i]);
	} while (++i != SRGB_IG_STREAM);
	reg_wr(COLOR_IG_LO_R_REG, SRGB_IG_LO);
	reg_wr(COLOR_IG_HI_R_REG, SRGB_IG_HI);
	reg_wr(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_PCM_MODE_ON);
}

/*
 * the next part of the output gamma, all channels: its table with the pad word, then
 * the latch below its first node, each a running value from 0. The port stays open from
 * part to part: the stage is off and nothing else writes it.
 */
static void srgb_og_part(void)
{
	static uint16_t XDATA acc;
	uint8_t at = srgb_at;
	uint16_t d, v;
	uint8_t k, n, words, scale;

	k = srgb_og[at++];
	if (k != 0u) {
		reg_wr(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL);
		reg_wr(COLOR_GAMMA_CTRL_REG, k);
		acc = SRGB_ACC_HALF;
	}
	words = srgb_og[at++];
	scale = srgb_og[at++];
	k = srgb_og[at++];
	do {
		d = (uint16_t)srgb_og[at++] * scale;
		n = words;
		do {
			v = acc >> SRGB_NODE_SHIFT;
			reg_wr(COLOR_GAMMA_DATA_REG, HI8(v));
			reg_wr(COLOR_GAMMA_DATA_REG, LO8(v));
			acc += d;
		} while (--n != 0u);
	} while (--k != 0u);
	srgb_at = at;
	if (at == SRGB_LOADED)
		reg_wr(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL);
}

/* the three stages off, PCM mode too as the latch is left filled; the tables forgotten */
static void srgb_off(void)
{
	if (srgb_at != SRGB_OFF) {
		reg_wr(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL);
		reg_clr(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_ENABLE_MASK);
		reg_wr(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_IG_ENABLE_OFF);
	}
	srgb_at = SRGB_OFF;
}

bool colour_srgb_load(uint8_t preset, bool again) BANKED
{
	if (again && srgb_at >= SRGB_LOADED)
		srgb_off();
	if (preset != COLOUR_PRESET_SRGB || srgb_at >= SRGB_LOADED)
		return false;
	if (srgb_at == SRGB_OFF) {
		if (!colour_srgb_matrix())
			return false; /* no stage turns on: the picture stays native */
		srgb_ig_load();
		/* the clocks of both stages */
		reg_set(P01_C7_REG, P01_C7_IGMA_CLKEN_MASK | P01_C7_SRGB_CLKEN_MASK);
	}
	srgb_og_part();
	return srgb_at < SRGB_LOADED;
}

void colour_srgb_set(uint8_t preset) BANKED
{
	if (preset != COLOUR_PRESET_SRGB) {
		srgb_off();
		return;
	}
	if (srgb_at != SRGB_LOADED)
		return;
	reg_wr(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_PCM_MODE_ON | COLOR_IG_CTRL_IG_ENABLE_ON);
	reg_set(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_ENABLE_ON);
	reg_wr(COLOR_GAMMA_CTRL_REG,
	       COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL | COLOR_GAMMA_CTRL_GAMMA_ENABLE_ON);
	srgb_at = SRGB_ON;
}

#endif /* COLOUR_SRGB_IMAGE */
