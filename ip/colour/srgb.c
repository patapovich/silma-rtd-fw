// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The tables of the colour preset sRGB and of the gamma choices (ip/colour/srgb.h). The load
 * orders are those of ip/colour/colour.c, proven there one by one (
 *) and as a chain
 *; here with the tables of one curve, in every image with room. The matrix is
 * in ip/colour/sathue.c.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour_pipe.h"
#include "ip/colour/colour_presets.h"
#include "ip/colour/colour_srgb.h"
#include "ip/colour/srgb.h"
#include "lib/work_arena.h"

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

/* the output gamma of each form (the sRGB chain: one table for every light law) */
static const uint8_t CODE *const CODE og_of[COLOUR_TABLES_END] = {
	srgb_og, /* COLOUR_TABLES_NONE: never loaded */
	g20_og,  g24_og,  gsrgb_og, srgb_og,
	srgb_og, /* COLOUR_TABLES_CAL_*: a stored table, never this */
	srgb_og, srgb_og, srgb_og,  srgb_og,
#if SILMA_HDR_IN
	pq_og,   hlg_og, /* an HDR signal */
#endif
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

/* the working values of one part, in the shared work arena (lib/work_arena.h): XDATA is short */
struct og_work {
	const uint8_t CODE *og; /* the next byte of the stream */
	uint16_t d;             /* the step of the running value */
	uint16_t v;             /* the word for the port */
	uint8_t at;             /* the place of the next part */
	uint8_t k;              /* steps left */
	uint8_t n;              /* words left of the step */
	uint8_t words;          /* words of a step */
	uint8_t scale;          /* what a step counts */
};

WORK_ARENA_FITS(struct og_work);
#define OG (*WORK_ARENA(struct og_work))

#define SRGB_PART_HEAD 4u /* bytes of a part before its steps (tools/gen_colour_curves.py) */

/*
 * the running value of the curve being loaded and the next node or step of it; for the two loads
 * alike: locals of their own cost linker XRAM for good
 */
static uint16_t XDATA acc;
static uint16_t XDATA run;

/*
 * the next part of the output gamma, all channels: its table with the pad word, then for
 * the chain the latch below its first node, each a running value from 0. The port stays
 * open from part to part: the stage is off and nothing else writes it.
 */
static void srgb_og_part(void)
{
	OG.at = srgb_at;
	OG.og = og_of[srgb_form] + OG.at;
	OG.k = *OG.og++;
	if (OG.k != 0u) {
		reg_wr(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL);
		reg_wr(COLOR_GAMMA_CTRL_REG, OG.k);
		acc = SRGB_ACC_HALF;
	}
	OG.words = *OG.og++;
	OG.scale = *OG.og++;
	OG.k = *OG.og++;
	OG.at += (uint8_t)(SRGB_PART_HEAD + OG.k);
	do {
		OG.d = (uint16_t)*OG.og++ * OG.scale;
		OG.n = OG.words;
		do {
			OG.v = acc >> SRGB_NODE_SHIFT;
			reg_wr(COLOR_GAMMA_DATA_REG, HI8(OG.v));
			reg_wr(COLOR_GAMMA_DATA_REG, LO8(OG.v));
			acc += OG.d;
		} while (--OG.n != 0u);
	} while (--OG.k != 0u);
	if (OG.at == *og_of[srgb_form]) {
		reg_wr(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL);
		OG.at = SRGB_LOADED;
	}
	srgb_at = OG.at;
}

/* the two stages off, PCM mode too as the latch is left filled; the tables forgotten */
static void srgb_off(void)
{
	if (srgb_at != SRGB_OFF) {
		reg_wr(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL);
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
			srgb_ig_load();
			reg_set(CLK_DCLK_GATE1_REG, CLK_DCLK_GATE1_IGMA_CLKEN_MASK);
		}
		srgb_at = SRGB_FIRST;
	}
#if SILMA_CALIB
	if (form == COLOUR_TABLES_CAL_A || form == COLOUR_TABLES_CAL_B)
		return srgb_at + (COLOUR_LOAD_POINTS - SRGB_FIRST);
#endif
	srgb_og_part();
	return srgb_at < SRGB_LOADED ? COLOUR_LOAD_MORE : COLOUR_LOAD_READY;
}

#if SILMA_CALIB
/* the nodes from one point to the next, the points at every 8-bit input */
#define CAL_NODES ((COLOUR_GAMMA_NODES - 1u) / COLOUR_CAL_POINTS)
/* acc holds a node in quarters and the half that rounds it */
#define CAL_SHIFT 2u /* quarters */
#define CAL_HALF  (1u << (CAL_SHIFT - 1u))
/* from 16 bits to a node */
#define CAL_NODE_SHIFT (16u - COLOUR_GAMMA_OUT_BITS) /* colour.curve */
/* words of the last point: up to node 1023, node 1024, the pad word */
#define CAL_LAST_WORDS (CAL_NODES + 1u + COLOUR_GAMMA_PAD_BYTES / COLOUR_GAMMA_NODE_BYTES)
#define CAL_PARTS_ALL  (COLOUR_PRESET_CHANNELS * COLOUR_CAL_PARTS)
STATIC_ASSERT(CAL_NODES == 1u << CAL_SHIFT, "a quarter of the way to the next point a node");
STATIC_ASSERT(SRGB_FIRST == 1u, "srgb_at = the count of parts with the next one");
STATIC_ASSERT(SRGB_FIRST + CAL_PARTS_ALL < SRGB_LOADED, "srgb_at holds every part and the codes");
STATIC_ASSERT(COLOUR_LOAD_POINTS + CAL_PARTS_ALL <= U8_MAX, "so does the answer");

/* @n words from acc on, `run` quarters more each */
static void cal_words(uint8_t n)
{
	do {
		reg_wr(COLOR_GAMMA_DATA_REG, HI8(acc >> CAL_SHIFT));
		reg_wr(COLOR_GAMMA_DATA_REG, LO8(acc >> CAL_SHIFT));
		acc += run;
	} while (--n != 0u);
}

uint8_t colour_srgb_points(const uint8_t XDATA *p) BANKED
{
	uint8_t i = srgb_at - SRGB_FIRST;

	if (i % COLOUR_CAL_PARTS == 0u) {
		acc = 0u; /* no point yet: with one it is CAL_HALF or more */
		i = REG_VPUT(COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL, i / COLOUR_CAL_PARTS);
		reg_wr(COLOR_GAMMA_CTRL_REG, i);
		reg_wr(COLOR_GAMMA_CTRL_REG, i | COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_ON);
	}
	for (i = COLOUR_CAL_PART_POINTS; i != 0u; i--) {
		run = U16(p[0], p[1]);
		p += sizeof(uint16_t);
		/* 257 x i gives node 64 x i, white 0xFFFF the white of the 8-bit identity */
		run = (uint16_t)(run - HI8(run)) >> CAL_NODE_SHIFT;
		if (acc == 0u) {
			acc = (uint16_t)(run << CAL_SHIFT) + CAL_HALF;
			continue;
		}
		/* down too: the sum wraps back */
		run -= acc >> CAL_SHIFT;
		cal_words(CAL_NODES);
	}
	if (srgb_at % COLOUR_CAL_PARTS == 0u) { /* SRGB_FIRST = 1: the last part of a channel */
		run = 0u;
		cal_words(CAL_LAST_WORDS);
	}
	if (srgb_at++ != CAL_PARTS_ALL)
		return COLOUR_LOAD_MORE;
	reg_wr(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL);
	srgb_at = SRGB_LOADED;
	return COLOUR_LOAD_READY;
}
#endif

void colour_srgb_set(uint8_t form) BANKED
{
	if (form == COLOUR_TABLES_NONE) {
		srgb_off();
		return;
	}
	if (srgb_at != SRGB_LOADED || form != srgb_form)
		return;
	if (form >= COLOUR_TABLES_CHAIN)
		reg_wr(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_PCM_MODE_ON | COLOR_IG_CTRL_IG_ENABLE_ON);
	reg_wr(COLOR_GAMMA_CTRL_REG,
	       COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL_ALL | COLOR_GAMMA_CTRL_GAMMA_ENABLE_ON);
	srgb_at = SRGB_ON;
}

void colour_gamma_cuts(uint8_t XDATA *cuts, uint8_t form) BANKED
{
	uint8_t i;

	if (form == COLOUR_TABLES_NONE || form >= COLOUR_TABLES_CAL_A)
		return;
	form -= COLOUR_TABLES_LOW;
	for (i = 0u; i < COLOUR_PRESET_CHANNELS; i++)
		cuts[i] = gamma_cut[form][cuts[i]];
}

#endif /* COLOUR_SRGB_IMAGE */
