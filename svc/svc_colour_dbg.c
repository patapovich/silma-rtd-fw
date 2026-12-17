// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The colour stage proof command C5 49 o v (spec/debug_slave.md, design:colour "Proofs"): each
 * operation sets one stage with a value whose effect on every pixel is known, so the bench reads
 * the D CRC and compares it with the value computed from the source picture. DEBUG builds only
 * (code bank 4); the INT1 handler has refused an operation code above COLOUR_MAX.
 */
#include "ip/colour/colour.h"
#include "ip/colour/colour_pipe.h"
#include "ip/scaler/scaler.h"
#include "kernel/dbg_cmd.h"
#include "svc/svc.h"

STATIC_ASSERT(DBG_COLOUR_MAX == DBG_COLOUR_BG, "COLOUR_MAX is the last operation");

/* colour.arg: the command's byte v x 16 = gain code (0x80 -> COLOUR_GAIN_UNITY) */
#define ARG_GAIN_SHIFT (COLOUR_GAIN_HI_SHIFT)
/* colour.arg: the command's byte v x 4 = offset code (0x80 -> COLOUR_OFS_ZERO) */
#define ARG_OFS_SHIFT (COLOUR_OFS_HI_SHIFT)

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
 * C5 49 COLOUR_BG v (OF-COLOUR-BGPOS): the background colour (PNL_BG) over the whole shown
 * picture; a release keeps the AV mute background, as svc_disp does at a show. A plain function:
 * a BANKED function must not end with a BANKED call (docs/banking.md, sdcc_banked_jump).
 */
static void background(uint8_t v)
{
	scaler_background(v != 0u || svc_in.avmute);
}

void svc_colour_dbg(uint8_t op, uint8_t v) BANKED
{
	uint16_t code;

	if (op == DBG_COLOUR_OFF) {
		colour_gamma_off();
		colour_stages(0u, 0u);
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
	} else if (op == DBG_COLOUR_OFFSET) {
		code = (uint16_t)((uint16_t)v << ARG_OFS_SHIFT);
		colour_set_offset(code, code, code);
		colour_stages(0u, 1u);
	} else if (op == DBG_COLOUR_PROBE) {
		probe(v);
	} else if (op == DBG_COLOUR_BG) {
		background(v);
	}
}
