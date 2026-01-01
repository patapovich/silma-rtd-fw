// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The tables of the colour preset sRGB and of the gamma choices (ip/colour/srgb.h). The load
 * orders are those of ip/colour/colour.c, proven there one by one (
 *) and as a chain
 *; here with the tables of one curve, in every image with room. The matrix is
 * in ip/colour/srgb_matrix.c.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour_pipe.h"
#include "ip/colour/colour_presets.h"
#include "ip/colour/colour_srgb.h"
#include "ip/colour/srgb.h"

#if COLOUR_SRGB_IMAGE

/*
 * interface codes of srgb_at: below SRGB_LOADED the next byte of the output gamma stream to
 * load, SRGB_OFF = nothing loaded, the zero of the cleared memory (byte 0 is the stream's size)
 */
#define SRGB_OFF    0u
#define SRGB_FIRST  1u    /* the first part */
#define SRGB_LOADED 0xFEu /* tables in place, stages off */
#define SRGB_ON     0xFFu

static uint8_t XDATA srgb_at;
static uint8_t XDATA srgb_form; /* what the tables are, COLOUR_TABLES_*, while not SRGB_OFF */

STATIC_ASSERT(SRGB_OG_MAX < SRGB_LOADED, "srgb_at holds every place of a stream and the codes");

/* the output gamma of each form (the chain: one table for every light law) */
static const uint8_t CODE *const CODE og_of[COLOUR_TABLES_CHAIN + 1u] = {
	srgb_og, /* COLOUR_TABLES_NONE: never loaded */
	g20_og,  g24_og, gsrgb_og, srgb_og,
};

/*
 * the running node value holds a 12-bit code in sixteenths, so a step of 2, 4, 8 or 16
 * nodes divides without a rest and white (4080) fits 16 bits
 */
#define SRGB_ACC_SHIFT 4u
/* colour.curve: from it to a 14-bit node value, rounded half up */
#define SRGB_NODE_SHIFT (SRGB_ACC_SHIFT - (COLOUR_GAMMA_OUT_BITS - COLOUR_GAMMA_IN_BITS))
#define SRGB_ACC_HALF   (1u << (SRGB_NODE_SHIFT - 1u))

/* the input gamma of the chain, one table for the three channels */
static void srgb_ig_load(void)
{
	const uint8_t CODE *ig = srgb_ig[srgb_form - COLOUR_TABLES_CHAIN];
	uint8_t i;

	reg_wr(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_PCM_MODE_ON);
	reg_wr(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_PCM_MODE_ON | COLOR_IG_CTRL_IG_ACCESS_PORT_ON |
					  COLOR_IG_CTRL_IG_CHANNEL_CTRL_RED |
					  COLOR_IG_CTRL_IG_MODE_SEL_ONE);
	i = 0u;
	do {
		reg_wr(COLOR_IG_DATA_REG, *ig);
		ig++;
	} while (++i != SRGB_IG_STREAM);
	reg_wr(COLOR_IG_LO_R_REG, *ig);
	ig++;
	reg_wr(COLOR_IG_HI_R_REG, *ig);
	reg_wr(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_PCM_MODE_ON);
}

/*
 * the next part of the output gamma, all channels: its table with the pad word, then for
 * the chain the latch below its first node, each a running value from 0. The port stays
 * open from part to part: the stage is off and nothing else writes it.
 */
static void srgb_og_part(void)
{
	static uint16_t XDATA acc;
	const uint8_t CODE *og;
	uint8_t at = srgb_at;
	uint16_t d, v;
	uint8_t k, n, words, scale;

	og = og_of[srgb_form < COLOUR_TABLES_CHAIN ? srgb_form : COLOUR_TABLES_CHAIN];
	k = og[at++];
	if (k != 0u) {
		reg_wr(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL);
		reg_wr(COLOR_GAMMA_CTRL_REG, k);
		acc = SRGB_ACC_HALF;
	}
	words = og[at++];
	scale = og[at++];
	k = og[at++];
	do {
		d = (uint16_t)og[at++] * scale;
		n = words;
		do {
			v = acc >> SRGB_NODE_SHIFT;
			reg_wr(COLOR_GAMMA_DATA_REG, HI8(v));
			reg_wr(COLOR_GAMMA_DATA_REG, LO8(v));
			acc += d;
		} while (--n != 0u);
	} while (--k != 0u);
	if (at == og[0]) {
		reg_wr(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL);
		at = SRGB_LOADED;
	}
	srgb_at = at;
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

uint8_t colour_srgb_load(uint8_t form, bool again) BANKED
{
	if (again && srgb_at >= SRGB_LOADED)
		srgb_off();
	if (form == COLOUR_TABLES_NONE || (srgb_at >= SRGB_LOADED && form == srgb_form))
		return COLOUR_LOAD_READY;
	if (srgb_at == SRGB_ON)
		return COLOUR_LOAD_CLEAR;
	if (form != srgb_form)
		srgb_off(); /* the stages are off: other tables, or a part of them */
	if (srgb_at == SRGB_OFF) {
		srgb_form = form;
		if (form >= COLOUR_TABLES_CHAIN) {
			if (!colour_srgb_matrix())
				return COLOUR_LOAD_READY; /* no stage turns on: native */
			srgb_ig_load();
			/* the clocks of both stages */
			reg_set(CLK_DCLK_GATE1_REG,
				CLK_DCLK_GATE1_IGMA_CLKEN_MASK | CLK_DCLK_GATE1_SRGB_CLKEN_MASK);
		}
		srgb_at = SRGB_FIRST;
	}
	srgb_og_part();
	return srgb_at < SRGB_LOADED ? COLOUR_LOAD_MORE : COLOUR_LOAD_READY;
}

void colour_srgb_set(uint8_t form) BANKED
{
	if (form == COLOUR_TABLES_NONE) {
		srgb_off();
		return;
	}
	if (srgb_at != SRGB_LOADED || form != srgb_form)
		return;
	if (form >= COLOUR_TABLES_CHAIN) {
		reg_wr(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_PCM_MODE_ON | COLOR_IG_CTRL_IG_ENABLE_ON);
		reg_set(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_ENABLE_ON);
	}
	reg_wr(COLOR_GAMMA_CTRL_REG,
	       COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL | COLOR_GAMMA_CTRL_GAMMA_ENABLE_ON);
	srgb_at = SRGB_ON;
}

void colour_gamma_cuts(uint8_t XDATA *cuts, uint8_t form) BANKED
{
	uint8_t i;

	if (form == COLOUR_TABLES_NONE || form >= COLOUR_TABLES_CHAIN)
		return;
	form -= COLOUR_TABLES_LOW;
	for (i = 0u; i < COLOUR_PRESET_CHANNELS; i++)
		cuts[i] = gamma_cut[form][cuts[i]];
}

#endif /* COLOUR_SRGB_IMAGE */
