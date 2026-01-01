// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The colour stage proof command C5 49 o v (spec/debug_slave.md, design:colour "Proofs"): each
 * operation sets one stage with a value whose effect on every pixel is known, so the bench reads
 * the D CRC and compares it with the value computed from the source picture (or from the display
 * pattern generator's computed pattern, OF-COLOUR-DPG). DEBUG builds only
 * (code bank 6); the INT1 handler has refused an operation code above COLOUR_MAX.
 */
#include "ip/colour/colour.h"
#include "ip/colour/colour_curves.h"
#include "ip/colour/colour_pipe.h"
#include "ip/colour/shp.h"
#include "ip/scaler/scaler.h"
#include "kernel/dbg_cmd.h"
#include "svc/svc.h"

STATIC_ASSERT(DBG_COLOUR_MAX == DBG_COLOUR_SHP_GAIN, "COLOUR_MAX is the last operation");
STATIC_ASSERT(DBG_COLOUR_SHP > DBG_COLOUR_PG_LEVEL_B && DBG_COLOUR_SHP_GAIN > DBG_COLOUR_SHP,
	      "the sharpness operations follow the patch levels");
/* the C5 49 0D argument: 0 the pattern generator off, then the pattern number + 1 */
STATIC_ASSERT(DBG_COLOUR_PG_OFF == 0u && COLOUR_PG_WHITE == 0u,
	      "C5 49 0D argument: 0 off, the pattern + 1");
/* C5 49 0E / 0F / 10: the channel is the operation code minus COLOUR_PG_LEVEL_R */
STATIC_ASSERT(DBG_COLOUR_PG_LEVEL_G - DBG_COLOUR_PG_LEVEL_R - COLOUR_GREEN == 0u &&
		      DBG_COLOUR_PG_LEVEL_B - DBG_COLOUR_PG_LEVEL_R - COLOUR_BLUE == 0u &&
		      COLOUR_RED == 0u,
	      "C5 49 0E .. 10: red, green, blue");
/* the C5 49 0B argument: 0 the matrix off, then the proof table number + 1 */
STATIC_ASSERT(DBG_COLOUR_MATRIX_OFF == 0u && COLOUR_MATRIX_ZERO == 0u,
	      "C5 49 0B argument: 0 off, the proof table + 1");
STATIC_ASSERT(DBG_COLOUR_MATRIX_PRESET - COLOUR_MATRIX_PRESET - 1u == 0u,
	      "C5 49 0B argument: the preset matrices follow the proof tables");
STATIC_ASSERT(DBG_COLOUR_IG_IDENTITY - COLOUR_IG_IDENTITY - 1u == 0u &&
		      DBG_COLOUR_IG_FINE2 - COLOUR_IG_FINE2 - 1u == 0u &&
		      DBG_COLOUR_IG_LATCH_END - COLOUR_IG_LATCH_END - 1u == 0u &&
		      DBG_COLOUR_IG_LATCH_ENDH - COLOUR_IG_LATCH_ENDH - 1u == 0u &&
		      COLOUR_IG_TABLES - COLOUR_IG_LATCH_ENDH - 1u == 0u &&
		      DBG_COLOUR_IG_DIAL > DBG_COLOUR_IG_LATCH_ENDH,
	      "C5 49 09 argument: input gamma table + 1 (0 = off), a dial above");
/* the C5 49 0A argument: the PCM mode bit (0 clear, 1 set), then the latch table number + 2 */
STATIC_ASSERT(DBG_COLOUR_PCM_MODE_OFF == 0u && DBG_COLOUR_PCM_MODE_ON - 1u == 0u,
	      "C5 49 0A argument: the mode bit");
STATIC_ASSERT(DBG_COLOUR_PCM_LATCH_ZERO - COLOUR_LATCH_ZERO - DBG_COLOUR_PCM_MODE_ON - 1u == 0u,
	      "C5 49 0A argument: latch table + 2");
STATIC_ASSERT(DBG_COLOUR_PCM_LATCH_RAMP - COLOUR_LATCH_RAMP - DBG_COLOUR_PCM_LATCH_ZERO == 0u &&
		      COLOUR_LATCHES - COLOUR_LATCH_RAMP - 1u == 0u,
	      "C5 49 0A argument: latch table + 2, the ramp last");
STATIC_ASSERT(DBG_COLOUR_CURVE_PQ == COLOUR_CURVE_PQ && DBG_COLOUR_CURVE_HLG == COLOUR_CURVE_HLG &&
		      DBG_COLOUR_CURVE_HLG + 1u == COLOUR_CURVES,
	      "the C5 49 08 argument is the curve number");

/* colour.arg: the command's byte v x 16 = gain code (0x80 -> COLOUR_GAIN_UNITY) */
#define ARG_GAIN_SHIFT (COLOUR_GAIN_HI_SHIFT)
/* colour.arg: the command's byte v x 4 = offset code (0x80 -> COLOUR_OFS_ZERO) */
#define ARG_OFS_SHIFT (COLOUR_OFS_HI_SHIFT)

/*
 * OF-PCM-MODE: the input gamma control byte as the first C5 49 COLOUR_IG found it, before any
 * write: colour_ig_found[0] = DBG_COLOUR_IG_FOUND once read, [1] = the byte (the bench reads it
 * by RAM peek; page 09 is not in spec/debug_peek_allow.tsv).
 */
uint8_t colour_ig_found[2];

/*
 * The result of the last C5 49 COLOUR_MATRIX table load for the bench (RAM peek):
 * DBG_COLOUR_MATRIX_LOADED, or DBG_COLOUR_MATRIX_REFUSED when nothing was written (a stage that
 * reads as not applied is then the port, not the stage)
 */
uint8_t colour_matrix_res;

/* the gamma table: the computed table on every channel, then the stage on */
static void table_on(uint8_t table)
{
	if (colour_gamma_fill(COLOUR_ALL, table))
		colour_gamma_on();
}

/*
 * C5 49 COLOUR_PROBE v: a non-zero start first loads the inverting table
 * with the colour_gamma_fill() form, so the nodes the probe does not reach are known; then the
 * identity nodes from the start node in the form of v, the stage on. Both form bits: nothing done.
 */
static void probe(uint8_t v)
{
	uint16_t k = (uint16_t)((v & DBG_COLOUR_PROBE_START_MASK) * COLOUR_GAMMA_PROBE_START_STEP);
	uint8_t form = COLOUR_FORM_TWO_STEP;

	if (v & DBG_COLOUR_PROBE_ONE_WRITE)
		form = COLOUR_FORM_ONE_WRITE;
	if (v & DBG_COLOUR_PROBE_NO_ADDR)
		form = (form == COLOUR_FORM_ONE_WRITE) ? COLOUR_FORMS : COLOUR_FORM_NO_ADDR;
	if (form == COLOUR_FORMS)
		return;
	if (k != 0u && !colour_gamma_fill(COLOUR_ALL, COLOUR_TABLE_INVERT))
		return;
	colour_gamma_off();
	colour_gamma_open_probe(form, k);
	for (; k < COLOUR_GAMMA_NODES; k++)
		colour_gamma_node(colour_table_node(COLOUR_TABLE_IDENTITY, k));
	colour_gamma_close();
	colour_gamma_on();
}

/*
 * C5 49 COLOUR_IG v (OF-PCM-IGNODES): v = 0 the input gamma stage off, v = 1 .. 8 the proof table
 * v - 1 loaded and the stage on, v = COLOUR_IG_DIAL or higher the identity with node 1 stored as v
 * (OF-PCM-LATCH) and the stage on, any other v nothing done; the output gamma, matrix, gain and
 * offset stages are the caller's (C5 49 COLOUR_OFF first). The first call saves the control byte
 * it finds.
 */
static void input_gamma(uint8_t v)
{
	if (colour_ig_found[0] != DBG_COLOUR_IG_FOUND) {
		colour_ig_found[1] = colour_ig_ctrl();
		colour_ig_found[0] = DBG_COLOUR_IG_FOUND;
	}
	if (v == DBG_COLOUR_IG_OFF) {
		colour_ig_off();
	} else if (v >= DBG_COLOUR_IG_DIAL) {
		colour_ig_fill_dial(v);
		colour_ig_on();
	} else if (colour_ig_fill((uint8_t)(v - 1u))) {
		colour_ig_on();
	}
}

/*
 * C5 49 COLOUR_PCM v (OF-PCM-MODE, OF-PCM-LATCH): v = 0 / 1 the PCM mode bit clear / set, v = 2 / 3
 * the latch table v - 2 on all channels with the output gamma stage left on or off as found, a
 * higher v nothing done; the input gamma is the caller's (C5 49 COLOUR_IG).
 */
static void pcm(uint8_t v)
{
	bool8_t on;

	if (v <= DBG_COLOUR_PCM_MODE_ON) {
		colour_pcm_mode(v == DBG_COLOUR_PCM_MODE_ON);
		return;
	}
	on = colour_gamma_is_on();
	if (colour_latch_fill((uint8_t)(v - DBG_COLOUR_PCM_LATCH_ZERO)) && on)
		colour_gamma_on();
}

/*
 * C5 49 COLOUR_BG v (OF-COLOUR-BGPOS): the background colour (PNL_BG) over the whole shown
 * picture; a release keeps the AV mute background, as svc_disp does at a show. A plain function:
 * a BANKED function must not end with a BANKED call (docs/banking.md, sdcc_banked_jump).
 */
static void background(uint8_t v)
{
	scaler_background(v != 0u || svc_in.avmute);
}

/*
 * C5 49 COLOUR_SHP / COLOUR_SHP_GAIN (OF-COLOUR-SHP): the sharpness block in code bank 6. Plain
 * functions: a BANKED function must not end with a BANKED call (docs/banking.md,
 * sdcc_banked_jump).
 */
static void sharpness(uint8_t op, uint8_t v)
{
	if (op == DBG_COLOUR_SHP)
		colour_shp_set(v);
	else
		colour_shp_gain(v);
}

void svc_colour_dbg(uint8_t op, uint8_t v) BANKED
{
	uint16_t code;

	if (op == DBG_COLOUR_OFF) {
		colour_gamma_off();
		colour_stages(0u, 0u);
		colour_matrix_off();
	} else if (op == DBG_COLOUR_IDENTITY) {
		table_on(COLOUR_TABLE_IDENTITY);
	} else if (op == DBG_COLOUR_INVERT) {
		table_on(COLOUR_TABLE_INVERT);
	} else if (op == DBG_COLOUR_INVERT_CH) {
		if (v >= COLOUR_ALL)
			return;
		/* identity on all three, then the inverting table over the one channel */
		if (colour_gamma_fill(COLOUR_ALL, COLOUR_TABLE_IDENTITY) &&
		    colour_gamma_fill(v, COLOUR_TABLE_INVERT))
			colour_gamma_on();
	} else if (op == DBG_COLOUR_GAIN) {
		code = (uint16_t)((uint16_t)v << ARG_GAIN_SHIFT);
		colour_set_gain(code, code, code);
		colour_stages(1u, 0u);
	} else if (op == DBG_COLOUR_OFFSET || op == DBG_COLOUR_BOTH) {
		/* OF-COLOUR-GAINOFS: COLOUR_BOTH keeps the gain codes and turns both stages on */
		code = (uint16_t)((uint16_t)v << ARG_OFS_SHIFT);
		colour_set_offset(code, code, code);
		colour_stages(op == DBG_COLOUR_BOTH, 1u);
	} else if (op == DBG_COLOUR_PROBE) {
		probe(v);
	} else if (op == DBG_COLOUR_BG) {
		background(v);
	} else if (op == DBG_COLOUR_CURVE) {
		/* design:hdr: the tone-map curve as a table, so the D CRC model predicts it */
		if (colour_gamma_curve(COLOUR_ALL, v))
			colour_gamma_on();
	} else if (op == DBG_COLOUR_IG) {
		input_gamma(v);
	} else if (op == DBG_COLOUR_PCM) {
		pcm(v);
	} else if (op == DBG_COLOUR_PG) {
		/* OF-COLOUR-DPG: 0 off, else pattern v - 1 (the fill refuses a higher v) */
		if (v == DBG_COLOUR_PG_OFF)
			colour_pg_off();
		else
			(void)colour_pg_fill((uint8_t)(v - 1u));
	} else if (op >= DBG_COLOUR_SHP) {
		sharpness(op, v);
	} else if (op >= DBG_COLOUR_PG_LEVEL_R) {
		colour_pg_level((uint8_t)(op - DBG_COLOUR_PG_LEVEL_R),
				(uint16_t)((uint16_t)v << COLOUR_PG_LEVEL_SHIFT));
	} else if (op == DBG_COLOUR_MATRIX) {
		/* 0 off, else proof table v - 1 (the fill refuses a higher v) */
		if (v == DBG_COLOUR_MATRIX_OFF)
			colour_matrix_off();
		else if (colour_matrix_fill((uint8_t)(v - 1u)))
			colour_matrix_res = DBG_COLOUR_MATRIX_LOADED;
		else
			colour_matrix_res = DBG_COLOUR_MATRIX_REFUSED;
	}
}
