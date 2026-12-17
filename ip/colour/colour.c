// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display colour stage verbs (ip/colour/colour.h, design:colour). Number formats and table sizes
 * come from spec/colour/pipe.tsv (ip/colour/colour_pipe.h); the stage order of the chip is
 * gain, then offset, then the colour matrix, then the output gamma table, then the dither
 * (register text; the D CRC after the dither sees all of them).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour.h"
#include "ip/colour/colour_pipe.h"

/* the index-port register R is one of the CB port (data at COLOR_CB_DATA): a build error else */
#define CB_PORT_CHECK(R) REG_CONST_CHECK(R##_PORT_ADDR != COLOR_CB_DATA_REG)

/**
 * colour_gamma_off() - output gamma stage off (the table is not used)
 *
 * The table may be written only while the stage is off: it has no second buffer (
 *).
 *
 * Context: main.
 */
void colour_gamma_off(void)
{
	reg_upd(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_ENABLE_MASK,
		COLOR_GAMMA_CTRL_GAMMA_ENABLE_OFF);
}

/**
 * colour_gamma_on() - output gamma stage on with the table written last
 *
 * Context: main, after colour_gamma_close().
 */
void colour_gamma_on(void)
{
	reg_upd(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_ENABLE_MASK,
		COLOR_GAMMA_CTRL_GAMMA_ENABLE_ON);
}

/**
 * colour_gamma_open() - start writing the table of one channel (or all three) from node 0
 * @channel: COLOUR_RED, COLOUR_GREEN, COLOUR_BLUE or COLOUR_ALL
 *
 * One control byte: the stage off and the port open for @channel. Opening the port puts its
 * pointer on node 0, and the first word after it is node 0; no address bytes (an address word a
 * in address mode is stored as a node itself, at node 2a, and the nodes follow it from 2a + 1:
 * spec/colour/pipe.tsv gamma_addr_node_scale). The caller then gives
 * COLOUR_GAMMA_NODES nodes with colour_gamma_node() and ends with colour_gamma_close().
 *
 * Context: main.
 */
void colour_gamma_open(uint8_t channel)
{
	reg_wr(COLOR_GAMMA_CTRL_REG,
	       COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_ON |
		       REG_VPUT(COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL, channel));
}

/**
 * colour_gamma_open_probe() - open the table port of all three channels in a load form under test
 * @form: COLOUR_FORM_TWO_STEP (the port opens, then address mode: the load form before
 *), COLOUR_FORM_ONE_WRITE (the port opens in address mode in the same
 *        control write) or COLOUR_FORM_NO_ADDR (no address bytes: the form of colour_gamma_open())
 * @start: the start address word (not written with COLOUR_FORM_NO_ADDR)
 *
 * DEBUG proof of the load form only (C5 49 COLOUR_PROBE): the address forms
 * put the address word on node 2a and the nodes from 2a + 1, so they are measurements, not loads
 * the picture may rely on. The stage must be off (colour_gamma_off()); colour_gamma_node() and
 * colour_gamma_close() follow as after colour_gamma_open().
 *
 * Context: main.
 */
void colour_gamma_open_probe(uint8_t form, uint16_t start)
{
	if (form == COLOUR_FORM_NO_ADDR) {
		reg_wr(COLOR_GAMMA_CTRL_REG,
		       COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_ON |
			       REG_VPUT(COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL, COLOUR_ALL));
		return;
	}
	if (form == COLOUR_FORM_ONE_WRITE) {
		reg_wr(COLOR_GAMMA_CTRL_REG,
		       COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_ON |
			       COLOR_GAMMA_CTRL_GAMMA_PORT_ADD_ENABLE_ADDRESS |
			       REG_VPUT(COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL, COLOUR_ALL));
	} else {
		/* COLOUR_FORM_TWO_STEP: open, then address mode */
		reg_wr(COLOR_GAMMA_CTRL_REG,
		       COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_ON |
			       REG_VPUT(COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL, COLOUR_ALL));
		reg_upd(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_PORT_ADD_ENABLE_MASK,
			COLOR_GAMMA_CTRL_GAMMA_PORT_ADD_ENABLE_ADDRESS);
	}
	reg_wr(COLOR_GAMMA_DATA_REG, HI8(start));
	reg_wr(COLOR_GAMMA_DATA_REG, LO8(start));
	reg_upd(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_PORT_ADD_ENABLE_MASK,
		COLOR_GAMMA_CTRL_GAMMA_PORT_ADD_ENABLE_DATA);
}

/**
 * colour_gamma_node() - the next node of the open channel
 * @v: node value; a value above COLOUR_GAMMA_NODE_MAX is written as COLOUR_GAMMA_NODE_MAX
 *
 * Two bytes, high byte first.
 *
 * Context: main, between colour_gamma_open() and colour_gamma_close().
 */
void colour_gamma_node(uint16_t v)
{
	if (v > COLOUR_GAMMA_NODE_MAX)
		v = COLOUR_GAMMA_NODE_MAX;
	reg_wr(COLOR_GAMMA_DATA_REG, HI8(v));
	reg_wr(COLOR_GAMMA_DATA_REG, LO8(v));
}

/**
 * colour_gamma_close() - end the channel: the pad bytes, then the port closed
 *
 * The port does not store the last word before it closes, so the pad word carries the last node
 * in. The stage stays off; colour_gamma_on turns it on.
 *
 * Context: main, after the last node.
 */
void colour_gamma_close(void)
{
	uint8_t i;

	for (i = 0u; i < COLOUR_GAMMA_PAD_BYTES; i++)
		reg_wr(COLOR_GAMMA_DATA_REG, COLOUR_GAMMA_PAD_VALUE);
	reg_upd(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_MASK,
		COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_OFF);
}

/**
 * colour_table_node() - node k of a computed proof table
 * @table: COLOUR_TABLE_IDENTITY or COLOUR_TABLE_INVERT
 * @k: node 0..COLOUR_GAMMA_NODES - 1
 *
 * The identity table gives output = input (node k = k x the identity step, the last node clamped
 * by colour_gamma_node()). The inverting table maps the node an 8-bit component v lands on
 * (4v, spec/colour/pipe.tsv pix8_scale) to (255 - v) x 64, so its output is exact in the eight
 * high bits and 0 in the bits below: the D CRC then follows from the picture alone (design:colour
 * "Proofs").
 *
 * Context: any (pure).
 * Return: the node value (COLOUR_GAMMA_NODE_MAX or less after colour_gamma_node()).
 */
uint16_t colour_table_node(uint8_t table, uint16_t k)
{
	if (table == COLOUR_TABLE_INVERT)
		return (k >= COLOUR_GAMMA_INVERT_TOP) ? 0u :
							(uint16_t)((COLOUR_GAMMA_INVERT_TOP - k) *
								   COLOUR_GAMMA_IDENTITY_STEP);
	return (uint16_t)(k * COLOUR_GAMMA_IDENTITY_STEP);
}

/**
 * colour_gamma_fill() - write a computed proof table to one channel or all three
 * @channel: COLOUR_RED, COLOUR_GREEN, COLOUR_BLUE or COLOUR_ALL
 * @table: COLOUR_TABLE_IDENTITY or COLOUR_TABLE_INVERT
 *
 * Turns the stage off first and leaves it off.
 *
 * Context: main (COLOUR_GAMMA_NODES node writes: a few ms).
 * Return: true when written; false for an unknown @channel or @table (nothing written).
 */
bool8_t colour_gamma_fill(uint8_t channel, uint8_t table)
{
	uint16_t k;

	if (channel > COLOUR_ALL || table >= COLOUR_TABLES)
		return 0u;
	colour_gamma_off();
	colour_gamma_open(channel);
	for (k = 0u; k < COLOUR_GAMMA_NODES; k++)
		colour_gamma_node(colour_table_node(table, k));
	colour_gamma_close();
	return 1u;
}

/**
 * colour_set_gain() - whole-frame gain codes of the three channels
 * @r: red gain code, 0..COLOUR_GAIN_MAX (COLOUR_GAIN_UNITY = unchanged); larger values clamp
 * @g: green gain code
 * @b: blue gain code
 *
 * High bytes (bits 11:4) at their indices, then the low nibbles. The stage applies
 * them while it is on (colour_stages()).
 *
 * Context: main.
 */
void colour_set_gain(uint16_t r, uint16_t g, uint16_t b)
{
	if (r > COLOUR_GAIN_MAX)
		r = COLOUR_GAIN_MAX;
	if (g > COLOUR_GAIN_MAX)
		g = COLOUR_GAIN_MAX;
	if (b > COLOUR_GAIN_MAX)
		b = COLOUR_GAIN_MAX;
	(void)(CB_PORT_CHECK(COLOR_GAIN_R) + CB_PORT_CHECK(COLOR_GAIN_LO_RG));
	/* one write per byte (no helper with eight computed arguments: those take IRAM temporaries)
	 */
	reg_wr(COLOR_CB_IDX_REG, COLOR_GAIN_R_INDEX); /* the index steps up per data byte
						       */
	reg_wr(COLOR_CB_DATA_REG, REG_VFROM(r, COLOUR_GAIN_HI_SHIFT));
	reg_wr(COLOR_CB_DATA_REG, REG_VFROM(g, COLOUR_GAIN_HI_SHIFT));
	reg_wr(COLOR_CB_DATA_REG, REG_VFROM(b, COLOUR_GAIN_HI_SHIFT));
	reg_wr(COLOR_CB_IDX_REG, COLOR_GAIN_LO_RG_INDEX);
	reg_wr(COLOR_CB_DATA_REG,
	       (uint8_t)(REG_VPUT(COLOR_GAIN_LO_RG_R, r) | REG_VPUT(COLOR_GAIN_LO_RG_G, g)));
	reg_wr(COLOR_CB_DATA_REG, REG_VPUT(COLOR_GAIN_LO_B_B, b));
}

/**
 * colour_set_offset() - whole-frame offset codes of the three channels
 * @r: red offset code, 0..COLOUR_OFS_MAX (COLOUR_OFS_ZERO = no offset); larger values clamp
 * @g: green offset code
 * @b: blue offset code
 *
 * High bytes (bits 9:2) at their indices, then the packed low bits.
 *
 * Context: main.
 */
void colour_set_offset(uint16_t r, uint16_t g, uint16_t b)
{
	if (r > COLOUR_OFS_MAX)
		r = COLOUR_OFS_MAX;
	if (g > COLOUR_OFS_MAX)
		g = COLOUR_OFS_MAX;
	if (b > COLOUR_OFS_MAX)
		b = COLOUR_OFS_MAX;
	(void)(CB_PORT_CHECK(COLOR_OFS_R) + CB_PORT_CHECK(COLOR_OFS_LO_R));
	reg_wr(COLOR_CB_IDX_REG, COLOR_OFS_R_INDEX); /* the index steps up per data byte */
	reg_wr(COLOR_CB_DATA_REG, REG_VFROM(r, COLOUR_OFS_HI_SHIFT));
	reg_wr(COLOR_CB_DATA_REG, REG_VFROM(g, COLOUR_OFS_HI_SHIFT));
	reg_wr(COLOR_CB_DATA_REG, REG_VFROM(b, COLOUR_OFS_HI_SHIFT));
	reg_wr(COLOR_CB_IDX_REG, COLOR_OFS_LO_INDEX);
	reg_wr(COLOR_CB_DATA_REG,
	       (uint8_t)(REG_VPUT(COLOR_OFS_LO_R, r) | REG_VPUT(COLOR_OFS_LO_G, g) |
			 REG_VPUT(COLOR_OFS_LO_B, b)));
}

/**
 * colour_stages() - gain and offset stages on or off
 * @gain: true = the gain codes apply
 * @offset: true = the offset codes apply
 *
 * The colour matrix bit of the same register keeps its value.
 *
 * Context: main.
 */
void colour_stages(bool8_t gain, bool8_t offset)
{
	reg_upd(COLOR_PROC_CTRL_REG,
		COLOR_PROC_CTRL_CTS_ENABLE_MASK | COLOR_PROC_CTRL_BRI_ENABLE_MASK,
		(gain ? COLOR_PROC_CTRL_CTS_ENABLE_ON : COLOR_PROC_CTRL_CTS_ENABLE_OFF) |
			(offset ? COLOR_PROC_CTRL_BRI_ENABLE_ON : COLOR_PROC_CTRL_BRI_ENABLE_OFF));
}
