// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display colour stage verbs (ip/colour/colour.h, design:colour). Number formats and table sizes
 * come from spec/colour/pipe.tsv (ip/colour/colour_pipe.h); the stage order of the chip is
 * gain, then offset (register text), the input gamma, then the colour matrix,
 * then the output gamma table, then the dither (the D CRC after the
 * dither sees all of them).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour.h"
#include "ip/colour/colour_curves.h"
#include "ip/colour/colour_pipe.h"

/* colour.curve: a 12-bit curve output code as a node value (14 bits): times 4 */
#define CURVE_OUT_SHIFT (COLOUR_GAMMA_OUT_BITS - COLOUR_GAMMA_IN_BITS)

/* colour.ig: the first node's low bits in the middle byte of a packed group (ig_split_bits)
 */
#define IG_A_LO_MASK ((1u << COLOUR_IG_SPLIT_BITS) - 1u)

/* the index-port register R is one of the CB port (data at COLOR_CB_DATA): a build error else */
#define CB_PORT_CHECK(R) REG_CONST_CHECK(R##_PORT_ADDR != COLOR_CB_DATA_REG)

/**
 * colour_gamma_off() - output gamma stage off (the table is not used)
 *
 * The table may be written only while the stage is off: it has no second buffer
 *.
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
 * colour_gamma_is_on() - is the output gamma stage on
 *
 * Context: main.
 * Return: true while the stage maps the picture.
 */
bool8_t colour_gamma_is_on(void)
{
	/* constant returns: a returned compare takes an internal RAM temporary */
	if (reg_rd(COLOR_GAMMA_CTRL_REG) & COLOR_GAMMA_CTRL_GAMMA_ENABLE_MASK)
		return 1u;
	return 0u;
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

/*
 * @n stored knot-to-knot steps from the knot @knot (12-bit output code): @nodes nodes a step, the
 * linear interpolation rounded to the nearest code, each node the code times 4; the knot reached
 * is not written. Returns that knot.
 */
static uint16_t curve_nodes(const uint8_t CODE *step, uint16_t knot, uint16_t n, uint8_t nodes)
{
	uint8_t f;
	uint8_t d;
	uint16_t v;

	for (; n != 0u; n--) {
		d = *step++;
		for (f = 0u; f < nodes; f++) {
			v = (uint16_t)d * f + (nodes >> 1);
			v = knot + v / nodes;
			colour_gamma_node((uint16_t)(v << CURVE_OUT_SHIFT));
		}
		knot += d;
	}
	return knot;
}

/**
 * colour_gamma_curve() - write a computed tone-map curve to one channel or all three
 * @channel: COLOUR_RED, COLOUR_GREEN, COLOUR_BLUE or COLOUR_ALL
 * @curve: COLOUR_CURVE_PQ or COLOUR_CURVE_HLG (ip/colour/colour_curves.h, spec/colour/curves.tsv)
 *
 * The stored curve keeps one knot every COLOUR_CURVE_KNOT_STEP nodes as its step from the knot
 * before; the nodes between two knots are the linear interpolation, rounded to the nearest code
 * (as tools/gen_colour_curves.py computes them). Each node is the 12-bit output code times 4.
 * Turns the stage off first and leaves it off.
 *
 * Context: main (COLOUR_GAMMA_NODES node writes: a few ms).
 * Return: true when written; false for an unknown @channel or @curve (nothing written).
 */
bool8_t colour_gamma_curve(uint8_t channel, uint8_t curve)
{
	const uint8_t CODE *step;
	uint16_t knot;

	if (channel > COLOUR_ALL || curve >= COLOUR_CURVES)
		return 0u;
	step = colour_curve_steps[curve];
	colour_gamma_off();
	colour_gamma_open(channel);
	/* the first byte is the knot of node 0 */
	knot = curve_nodes(step + 1, step[0], COLOUR_CURVE_KNOTS - 1u, COLOUR_CURVE_KNOT_STEP);
	colour_gamma_node((uint16_t)(knot << CURVE_OUT_SHIFT));
	colour_gamma_close();
	return 1u;
}

/* the output gamma port opened on the latch of all channels, stage off */
static void latch_open(void)
{
	reg_wr(COLOR_GAMMA_CTRL_REG,
	       COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_ON | COLOR_GAMMA_CTRL_GAMMA_SRAM_LATCH_SEL_LATCH |
		       REG_VPUT(COLOR_GAMMA_CTRL_GAMMA_CHANNEL_CTRL, COLOUR_ALL));
}

/* the port closed, the table SRAM selected again (its reset value) */
static void latch_close(void)
{
	reg_upd(COLOR_GAMMA_CTRL_REG,
		COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_MASK |
			COLOR_GAMMA_CTRL_GAMMA_SRAM_LATCH_SEL_MASK,
		COLOR_GAMMA_CTRL_GAMMA_ACCESS_PORT_OFF |
			COLOR_GAMMA_CTRL_GAMMA_SRAM_LATCH_SEL_SRAM);
}

/**
 * colour_gamma_lin() - write the output gamma of a linear-light chain to all three channels
 * @curve: COLOUR_CURVE_PQ or COLOUR_CURVE_HLG (ip/colour/colour_curves.h, design:hdr)
 *
 * Linear light to the panel code (tone map and panel encoding) in the PCM form: the table nodes,
 * those below COLOUR_LIN_FIRST_NODE 0, then the latch words, which serve the inputs below
 * COLOUR_PCM_LATCH_END while the input gamma is on in PCM mode. The nodes
 * come from the stored knots as in colour_gamma_curve(), the first ones COLOUR_LIN_KNOT_STEP
 * nodes apart. Turns the stage off first and leaves it off.
 *
 * Context: main (COLOUR_GAMMA_NODES node writes: a few ms).
 * Return: true when written; false for an unknown @curve (nothing written).
 */
bool8_t colour_gamma_lin(uint8_t curve)
{
	const uint8_t CODE *step;
	uint16_t knot;
	uint8_t j;

	if (curve >= COLOUR_CURVES)
		return 0u;
	step = colour_lin_steps[curve];
	colour_gamma_off();
	colour_gamma_open(COLOUR_ALL);
	for (j = 0u; j < COLOUR_LIN_FIRST_NODE; j++)
		colour_gamma_node(0u);
	knot = curve_nodes(step, colour_lin_first[curve], COLOUR_LIN_STEPS_LO,
			   COLOUR_LIN_KNOT_STEP);
	knot = curve_nodes(step + COLOUR_LIN_STEPS_LO, knot, COLOUR_LIN_STEPS - COLOUR_LIN_STEPS_LO,
			   COLOUR_CURVE_KNOT_STEP);
	colour_gamma_node((uint16_t)(knot << CURVE_OUT_SHIFT));
	colour_gamma_close();
	latch_open();
	for (j = 0u; j < COLOUR_PCM_LATCH_NODES; j++)
		colour_gamma_node(colour_lin_latch[curve][j]);
	latch_close();
	return 1u;
}

/**
 * colour_set_gain() - whole-frame gain codes of the three channels
 * @r: red gain code, 0..COLOUR_GAIN_MAX (COLOUR_GAIN_UNITY = unchanged); larger values clamp
 * @g: green gain code
 * @b: blue gain code
 *
 * High bytes (bits 11:4) at their indices, then the low nibbles. While the
 * stage is on (colour_stages) every byte acts at the next pixel: with a
 * picture shown, call it in the vertical blank.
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
	/* the index steps up per data byte */
	reg_wr(COLOR_CB_IDX_REG, COLOR_GAIN_R_INDEX);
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
 * High bytes (bits 9:2) at their indices, then the packed low bits. Every byte
 * acts at once, as in colour_set_gain().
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

/**
 * colour_cb_index() - index of the next gain / offset port byte
 * @idx: port index (COLOR_GAIN_R_INDEX, ...)
 *
 * With colour_cb_byte() the DEBUG access to single bytes of the codes (OF-COLOUR-CB-ORDER).
 *
 * Context: main.
 */
void colour_cb_index(uint8_t idx)
{
	reg_wr(COLOR_CB_IDX_REG, idx);
}

/**
 * colour_cb_byte() - one byte to the gain / offset port, no other write
 * @v: the byte at the index, which then steps up
 *
 * Context: main.
 */
void colour_cb_byte(uint8_t v)
{
	reg_wr(COLOR_CB_DATA_REG, v);
}

/**
 * colour_ig_ctrl() - the input gamma control byte as it is (OF-PCM-MODE: the PCM mode bit)
 *
 * Context: main.
 * Return: the byte of COLOR_IG_CTRL.
 */
uint8_t colour_ig_ctrl(void)
{
	return reg_rd(COLOR_IG_CTRL_REG);
}

/**
 * colour_ig_off() - input gamma stage off (the stage passes its input unchanged)
 *
 * Context: main.
 */
void colour_ig_off(void)
{
	reg_upd(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_IG_ENABLE_MASK, COLOR_IG_CTRL_IG_ENABLE_OFF);
}

/**
 * colour_ig_is_on() - is the input gamma stage on
 *
 * Context: main.
 * Return: true while the stage maps the picture.
 */
bool8_t colour_ig_is_on(void)
{
	/* constant returns, as colour_gamma_is_on() */
	if (reg_rd(COLOR_IG_CTRL_REG) & COLOR_IG_CTRL_IG_ENABLE_MASK)
		return 1u;
	return 0u;
}

/**
 * colour_ig_on() - input gamma stage on with the table written last
 *
 * The stage's clock gate opens first, then the stage turns on (as run in).
 *
 * Context: main, after colour_ig_fill().
 */
void colour_ig_on(void)
{
	reg_upd(CLK_DCLK_GATE1_IGMA_CLKEN_REG, CLK_DCLK_GATE1_IGMA_CLKEN_MASK,
		CLK_DCLK_GATE1_IGMA_CLKEN_MASK);
	reg_upd(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_IG_ENABLE_MASK, COLOR_IG_CTRL_IG_ENABLE_ON);
}

/**
 * colour_ig_lo() - low threshold of an input gamma proof table
 * @table: COLOUR_IG_IDENTITY .. COLOUR_IG_LATCH_ENDH
 *
 * Context: any (pure).
 * Return: the last node index that holds the output times COLOUR_IG_SCALE_FINE.
 */
uint8_t colour_ig_lo(uint8_t table)
{
	return (table == COLOUR_IG_RESCALED) ? COLOUR_IG_RESCALED_LO : COLOUR_IG_BYPASS_LO;
}

/**
 * colour_ig_hi() - high threshold of an input gamma proof table
 * @table: COLOUR_IG_IDENTITY .. COLOUR_IG_LATCH_ENDH
 *
 * Context: any (pure).
 * Return: the last node index that holds the output times COLOUR_IG_SCALE_MID.
 */
uint8_t colour_ig_hi(uint8_t table)
{
	return (table == COLOUR_IG_RESCALED) ? COLOUR_IG_RESCALED_HI : COLOUR_IG_BYPASS_HI;
}

/*
 * node i (up to the first middle node) of the latch end table or of the half latch end table; both
 * use the bypass thresholds (colour_ig_lo())
 */
static uint16_t latch_end_node(uint8_t table, uint8_t i)
{
	uint16_t v = COLOUR_IG_LATCH_END_MID;
	uint16_t add = COLOUR_IG_LATCH_ENDH_MID_ADD;

	if (i <= COLOUR_IG_BYPASS_LO) {
		v = i;
		v *= COLOUR_IG_LATCH_END_STEP;
		v += COLOUR_IG_LATCH_END_FINE0;
		add = COLOUR_IG_LATCH_ENDH_ADD;
	}
	if (table == COLOUR_IG_LATCH_ENDH)
		v += add;
	return v;
}

/**
 * colour_ig_node() - stored value of node i of an input gamma proof table
 * @table: COLOUR_IG_IDENTITY .. COLOUR_IG_LATCH_ENDH
 * @i: node 0..COLOUR_IG_NODES (the last one is the pad node)
 *
 * The identity (spec/colour/pipe.tsv ig_*): node i sits at the input
 * i x COLOUR_IG_GRID_STEP and stores that input times COLOUR_IG_SCALE_FINE up to the low
 * threshold, times COLOUR_IG_SCALE_MID up to the high threshold and as it is after; the end node
 * stores COLOUR_IG_END_VALUE at the input COLOUR_IG_END_INPUT (white, input 4080, comes out
 * 4078) and the pad node 0. The kink and half tables add their values to the identity's nodes;
 * the frac table (OF-PCM-IGOUT) adds i x COLOUR_IG_FRAC_FINE_ADD to fine node i and a quarter
 * code to one middle node; the fine2 table (OF-PCM-LATCH) adds COLOUR_IG_FINE2_ADD to the fine
 * nodes but node 0 (each fits 12 bits). The latch end table (OF-PCM-LATCH, the latch words the
 * identity and the dial cannot reach) stores COLOUR_IG_LATCH_END_FINE0 plus k steps of
 * COLOUR_IG_LATCH_END_STEP on fine node k and COLOUR_IG_LATCH_END_MID on the first middle node,
 * the identity after it; the half latch end table adds half a code to those nodes.
 *
 * Context: any (pure).
 * Return: the 12-bit stored node value.
 */
uint16_t colour_ig_node(uint8_t table, uint8_t i)
{
	uint16_t v;

	if (i >= COLOUR_IG_NODES)
		return 0u;
	if (i == COLOUR_IG_NODES - 1u)
		return COLOUR_IG_END_VALUE;
	if (table >= COLOUR_IG_LATCH_END && i <= COLOUR_IG_BYPASS_LO + 1u)
		return latch_end_node(table, i);
	v = (uint16_t)((uint16_t)i * COLOUR_IG_GRID_STEP);
	if (i <= colour_ig_lo(table))
		v *= COLOUR_IG_SCALE_FINE;
	else if (i <= colour_ig_hi(table))
		v *= COLOUR_IG_SCALE_MID;
	if (table == COLOUR_IG_KINK) {
		if (i == COLOUR_IG_KINK_FINE_NODE)
			v += COLOUR_IG_KINK_FINE_ADD;
		else if (i == COLOUR_IG_KINK_MID_NODE)
			v += COLOUR_IG_KINK_MID_ADD;
		else if (i == COLOUR_IG_KINK_COARSE_NODE)
			v += COLOUR_IG_KINK_COARSE_ADD;
	} else if (table == COLOUR_IG_HALF) {
		if (i == COLOUR_IG_HALF_FINE_NODE)
			v += COLOUR_IG_HALF_FINE_ADD;
		else if (i == COLOUR_IG_HALF_MID_NODE)
			v += COLOUR_IG_HALF_MID_ADD;
	} else if (table == COLOUR_IG_FRAC) {
		if (i <= colour_ig_lo(table))
			v += (uint16_t)((uint16_t)i * COLOUR_IG_FRAC_FINE_ADD);
		else if (i == COLOUR_IG_FRAC_MID_NODE)
			v += COLOUR_IG_FRAC_MID_ADD;
	} else if (table == COLOUR_IG_FINE2) {
		if (i != 0u && i <= colour_ig_lo(table))
			v += COLOUR_IG_FINE2_ADD;
	}
	return v;
}

/*
 * the start of an input gamma load: the stage off, the port opened in the
 * one-table mode (the red channel and threshold ports, PCM mode bit kept)
 */
static void ig_open(void)
{
	colour_ig_off();
	reg_upd(COLOR_IG_CTRL_REG,
		COLOR_IG_CTRL_IG_ACCESS_PORT_MASK | COLOR_IG_CTRL_IG_CHANNEL_CTRL_MASK |
			COLOR_IG_CTRL_IG_MODE_SEL_MASK,
		COLOR_IG_CTRL_IG_ACCESS_PORT_ON | COLOR_IG_CTRL_IG_CHANNEL_CTRL_RED |
			COLOR_IG_CTRL_IG_MODE_SEL_ONE);
}

/* its end: the two thresholds to their own ports, the port closed */
static void ig_close(uint8_t lo, uint8_t hi)
{
	reg_wr(COLOR_IG_LO_R_REG, lo);
	reg_wr(COLOR_IG_HI_R_REG, hi);
	reg_upd(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_IG_ACCESS_PORT_MASK,
		COLOR_IG_CTRL_IG_ACCESS_PORT_OFF);
}

/*
 * the input gamma load of colour_ig_fill(): between ig_open() and ig_close() the nodes of @table
 * packed two to three bytes (node 1 stored as @node1 unless it is 0)
 */
static void ig_load(uint8_t table, uint8_t node1)
{
	uint16_t a;
	uint16_t b;
	uint8_t i;

	ig_open();
	for (i = 0u; i < COLOUR_IG_NODES + COLOUR_IG_PAD_NODES; i += COLOUR_IG_PACK_NODES) {
		a = colour_ig_node(table, i);
		b = colour_ig_node(table, (uint8_t)(i + 1u));
		if (i == 0u && node1 != 0u)
			b = node1;
		reg_wr(COLOR_IG_DATA_REG, (uint8_t)(a >> COLOUR_IG_SPLIT_BITS));
		reg_wr(COLOR_IG_DATA_REG,
		       (uint8_t)(((uint8_t)(a & IG_A_LO_MASK) << COLOUR_IG_SPLIT_BITS) | HI8(b)));
		reg_wr(COLOR_IG_DATA_REG, LO8(b));
	}
	ig_close(colour_ig_lo(table), colour_ig_hi(table));
}

/**
 * colour_ig_fill() - write an input gamma proof table, one table for all three channels
 * @table: COLOUR_IG_IDENTITY .. COLOUR_IG_LATCH_ENDH
 *
 * Turns the stage off first and leaves it off. The load the port opens in the
 * one-table mode (the red channel and threshold ports, PCM mode bit kept), the nodes go to the
 * data port packed two to three bytes, then the two thresholds to their own ports, then the port
 * closes.
 *
 * Context: main (COLOUR_IG_NODES + 1 nodes: well under a ms).
 * Return: true when written; false for an unknown @table (nothing written).
 */
bool8_t colour_ig_fill(uint8_t table)
{
	if (table >= COLOUR_IG_TABLES)
		return 0u;
	ig_load(table, 0u);
	return 1u;
}

/**
 * colour_ig_fill_dial() - write the identity input gamma table with node 1 stored as @node1
 * @node1: the stored value of node 1 (the fine scale: @node1 / 16 of a 12-bit code at input 32,
 *         half of it at input 16); 0 keeps the identity's own value
 *
 * OF-PCM-LATCH: puts the input gamma output of the inputs below node 2 on chosen fine values, so
 * the bench reads which latch word each one meets. Turns the stage off first and leaves it off,
 * as colour_ig_fill().
 *
 * Context: main.
 */
void colour_ig_fill_dial(uint8_t node1)
{
	ig_load(COLOUR_IG_IDENTITY, node1);
}

/**
 * colour_ig_lin() - write the input gamma table of a linear-light chain (signal code to light)
 * @curve: COLOUR_CURVE_PQ or COLOUR_CURVE_HLG (ip/colour/colour_curves.h, design:hdr)
 *
 * The stored stream bytes as they are (two nodes in three bytes, tools/gen_colour_curves.py), then
 * the two thresholds. Turns the stage off first and leaves it off, as colour_ig_fill().
 *
 * Context: main (well under a ms).
 * Return: true when written; false for an unknown @curve (nothing written).
 */
bool8_t colour_ig_lin(uint8_t curve)
{
	const uint8_t CODE *p;
	uint8_t i;

	if (curve >= COLOUR_CURVES)
		return 0u;
	p = colour_lin_ig[curve];
	ig_open();
	for (i = 0u; i < COLOUR_LIN_IG_STREAM; i++)
		reg_wr(COLOR_IG_DATA_REG, p[i]);
	ig_close(p[COLOUR_LIN_IG_STREAM], p[COLOUR_LIN_IG_STREAM + 1u]);
	return 1u;
}

/**
 * colour_pcm_mode() - the PCM mode bit of the input gamma control (OF-PCM-MODE)
 * @on: true = set (its reset value), false = clear
 *
 * Set, an input gamma that is on and the latch of the PCM form are in the path; clear, both are
 * out and the output gamma maps the plain input from its table SRAM. With
 * the input gamma off the bit changes nothing.
 *
 * Context: main.
 */
void colour_pcm_mode(bool8_t on)
{
	reg_upd(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_PCM_MODE_MASK,
		on ? COLOR_IG_CTRL_PCM_MODE_ON : COLOR_IG_CTRL_PCM_MODE_OFF);
}

/**
 * colour_latch_node() - word j of a computed latch table
 * @table: COLOUR_LATCH_ZERO or COLOUR_LATCH_RAMP
 * @j: word 0..COLOUR_PCM_LATCH_NODES - 1
 *
 * Context: any (pure).
 * Return: the 14-bit word (0 for the zero table, (j + 1) x COLOUR_PCM_LATCH_RAMP_STEP for the
 * ramp).
 */
uint16_t colour_latch_node(uint8_t table, uint8_t j)
{
	if (table != COLOUR_LATCH_RAMP)
		return 0u;
	return (uint16_t)(((uint16_t)j + 1u) * COLOUR_PCM_LATCH_RAMP_STEP);
}

/**
 * colour_latch_fill() - write a computed latch table to all three channels
 * @table: COLOUR_LATCH_ZERO or COLOUR_LATCH_RAMP
 *
 * The latch of the PCM form of the output gamma (it serves the output gamma
 * inputs below COLOUR_PCM_LATCH_END while the input gamma is on). The form:
 * the port opened with the latch selected, COLOUR_PCM_LATCH_NODES words of two bytes, high byte
 * first; no address bytes and no pad word (the last word lands without one,
 *). The port closes with the table SRAM selected again (its reset value).
 * Turns the stage off first and leaves it off (the latch shares the table port, which is written
 * only while the stage is off).
 *
 * Context: main.
 * Return: true when written; false for an unknown @table (nothing written).
 */
bool8_t colour_latch_fill(uint8_t table)
{
	uint8_t j;

	if (table >= COLOUR_LATCHES)
		return 0u;
	colour_gamma_off();
	latch_open();
	for (j = 0u; j < COLOUR_PCM_LATCH_NODES; j++)
		colour_gamma_node(colour_latch_node(table, j));
	latch_close();
	return 1u;
}

/**
 * colour_matrix_off() - colour matrix stage off (the stage passes its input unchanged)
 *
 * Context: main.
 */
void colour_matrix_off(void)
{
	reg_upd(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_ENABLE_MASK,
		COLOR_PROC_CTRL_SRGB_ENABLE_OFF);
}

/**
 * colour_matrix_coef() - one coefficient of a computed matrix proof table or preset matrix
 * @table: enum colour_matrix
 * @row: output channel (COLOUR_RED, COLOUR_GREEN, COLOUR_BLUE)
 * @col: input channel
 *
 * The coefficient is the change from the identity: the diagonal term is 1.0 plus it.
 *
 * Context: any.
 * Return: the coefficient code as a 16-bit two's complement value (12 bits used,
 * COLOUR_MATRIX_COEF_SIGN), 0 for a table or position the table leaves at the identity.
 */
uint16_t colour_matrix_coef(uint8_t table, uint8_t row, uint8_t col)
{
	if (table >= COLOUR_MATRIX_PRESET) {
		if (table >= COLOUR_MATRIXES)
			return 0u;
		return colour_matrix_preset_coef[table - COLOUR_MATRIX_PRESET]
						[row * COLOUR_ALL + col];
	}
	if (row == col) {
		if (table == COLOUR_MATRIX_SWAP_RB && row != COLOUR_GREEN)
			return (uint16_t)(0u - COLOUR_MATRIX_ONE_SHIFT2);
		if (table == COLOUR_MATRIX_HALF)
			return (uint16_t)(0u - COLOUR_MATRIX_PROOF_HALF);
		if (table == COLOUR_MATRIX_MINUS1)
			return (uint16_t)(0u - COLOUR_MATRIX_PROOF_LSB);
		if (table == COLOUR_MATRIX_PLUS1 || table == COLOUR_MATRIX_PAIR)
			return COLOUR_MATRIX_PROOF_LSB;
		if (table == COLOUR_MATRIX_DOUBLE)
			return COLOUR_MATRIX_PROOF_DOUBLE;
		if (table == COLOUR_MATRIX_SHIFT0)
			return COLOUR_MATRIX_PROOF_SHIFT0;
		return 0u;
	}
	if (table == COLOUR_MATRIX_SWAP_RB && row != COLOUR_GREEN && col != COLOUR_GREEN)
		return COLOUR_MATRIX_ONE_SHIFT2;
	/* the next channel of the row: red takes green, green blue, blue red */
	if (table == COLOUR_MATRIX_PAIR &&
	    (col == row + 1u || (row == COLOUR_BLUE && col == COLOUR_RED)))
		return COLOUR_MATRIX_PROOF_LSB;
	if (row == COLOUR_GREEN && col == COLOUR_RED) {
		if (table == COLOUR_MATRIX_G_HALF_R)
			return COLOUR_MATRIX_PROOF_HALF;
		if (table == COLOUR_MATRIX_G_MINUS_R)
			return (uint16_t)(0u - COLOUR_MATRIX_PROOF_MIN);
	}
	return 0u;
}

/**
 * colour_matrix_ofs() - one offset of a computed matrix table, as the port takes it
 * @table: enum colour_matrix
 * @ch: COLOUR_RED, COLOUR_GREEN or COLOUR_BLUE
 *
 * The offset word: a 13-bit two's complement offset in whole 12-bit codes in bits 12:0, added to
 * the matrix result before the clamp (spec/colour/pipe.tsv
 * matrix_ofs_mask).
 *
 * Context: any.
 * Return: the 16-bit offset word, 0 for no offset (every preset matrix).
 */
uint16_t colour_matrix_ofs(uint8_t table, uint8_t ch)
{
	if (table == COLOUR_MATRIX_OFS_R && ch == COLOUR_RED)
		return COLOUR_MATRIX_PROOF_OFS & COLOUR_MATRIX_OFS_MASK;
	if (table == COLOUR_MATRIX_OFS_G_NEG && ch == COLOUR_GREEN)
		return (uint16_t)(0u - COLOUR_MATRIX_PROOF_OFS_NEG) & COLOUR_MATRIX_OFS_MASK;
	return 0u;
}

/**
 * colour_matrix_scale() - the coefficient scale of a computed matrix proof table or preset
 * @table: enum colour_matrix
 *
 * Context: any.
 * Return: the srgb_preci field value (COLOR_MATRIX_SCALE_SRGB_PRECI_*), s0.11 for the tables
 * without a scale of their own.
 */
uint8_t colour_matrix_scale(uint8_t table)
{
	if (table >= COLOUR_MATRIX_PRESET && table < COLOUR_MATRIXES)
		return colour_matrix_preset_scale[table - COLOUR_MATRIX_PRESET];
	if (table == COLOUR_MATRIX_SWAP_RB)
		return COLOR_MATRIX_SCALE_SRGB_PRECI_S1_10;
	if (table == COLOUR_MATRIX_DOUBLE)
		return COLOR_MATRIX_SCALE_SRGB_PRECI_S2_9;
	if (table == COLOUR_MATRIX_SHIFT0)
		return COLOR_MATRIX_SCALE_SRGB_PRECI_S0_011;
	return COLOR_MATRIX_SCALE_SRGB_PRECI_S0_11;
}

/**
 * colour_matrix_load() - write a computed matrix proof table or preset to the port, apply later
 * @table: enum colour_matrix
 *
 * The first part of the load apply flag cleared, the port pointer reset
 * (a self-clearing bit, read back up to COLOUR_MATRIX_RESET_READS times), auto increment, the nine
 * coefficients (sign bit in bit 0 of the high byte with bits 2:0 in its bits 7:5, bits 10:3 in
 * the low byte) and the three offset words, high byte first, then the stage clock. The stage on
 * or off, its scale and the values it uses stay as they are until colour_matrix_commit(): the
 * port holds the new values behind the apply flag (OF-COLOUR-MATRIX).
 *
 * Context: main.
 * Return: false for an unknown table or a port reset that does not clear (nothing written to
 * the port), true when loaded.
 */
bool8_t colour_matrix_load(uint8_t table)
{
	uint8_t row, col, n, hi;
	uint16_t c;

	if (table >= COLOUR_MATRIXES)
		return 0u;
	reg_upd(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_WR_READY_MASK,
		COLOR_PROC_CTRL_SRGB_WR_READY_IDLE);
	reg_upd(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_PORT_RESET_MASK,
		COLOR_PROC_CTRL_SRGB_PORT_RESET_MASK);
	for (n = 0u; n < COLOUR_MATRIX_RESET_READS; n++) {
		if (reg_ftest(COLOR_PROC_CTRL_SRGB_PORT_RESET) == 0u)
			break;
	}
	if (n == COLOUR_MATRIX_RESET_READS)
		return 0u;
	reg_upd(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_COEF_WR_ENABLE_MASK,
		COLOR_PROC_CTRL_SRGB_COEF_WR_ENABLE_AUTO);
	for (row = 0u; row < COLOUR_ALL; row++) {
		for (col = 0u; col < COLOUR_ALL; col++) {
			c = colour_matrix_coef(table, row, col);
			hi = (uint8_t)((c & COLOUR_MATRIX_COEF_HI_MASK)
				       << COLOUR_MATRIX_COEF_HI_POS);
			if (c & COLOUR_MATRIX_COEF_SIGN)
				hi |= 1u; /* the sign in bit 0 */
			reg_wr(COLOR_MATRIX_DATA_REG, hi);
			reg_wr(COLOR_MATRIX_DATA_REG, (uint8_t)(c >> COLOUR_MATRIX_COEF_LO_SHIFT));
		}
	}
	for (row = 0u; row < COLOUR_ALL; row++) {
		c = colour_matrix_ofs(table, row);
		reg_wr(COLOR_MATRIX_DATA_REG, HI8(c));
		reg_wr(COLOR_MATRIX_DATA_REG, LO8(c));
	}
	reg_upd(CLK_DCLK_GATE1_SRGB_CLKEN_REG, CLK_DCLK_GATE1_SRGB_CLKEN_MASK,
		CLK_DCLK_GATE1_SRGB_CLKEN_MASK);
	return 1u;
}

/**
 * colour_matrix_commit() - the loaded matrix's scale and the apply flag
 * @table: the table colour_matrix_load() loaded last (its scale)
 *
 * The flag is taken at the next display enable stop: one set in the vertical blank after a stop
 * acts one frame later, so with the stage off it is set at once and only the
 * enable waits for the blank. The scale acts at once, with the input gamma on the port values too
 *: a proof table of another scale shows one mixed frame.
 *
 * Context: main, after a true colour_matrix_load(@table).
 */
void colour_matrix_commit(uint8_t table)
{
	reg_upd(COLOR_MATRIX_SCALE_SRGB_PRECI_REG, COLOR_MATRIX_SCALE_SRGB_PRECI_MASK,
		colour_matrix_scale(table));
	reg_upd(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_WR_READY_MASK,
		COLOR_PROC_CTRL_SRGB_WR_READY_APPLY);
}

/**
 * colour_matrix_on() - colour matrix stage on
 *
 * Takes effect at once, in the middle of a frame when written there (one
 * torn frame per write): written in the vertical blank after a display enable stop (BL-255).
 *
 * Context: main, after colour_matrix_commit().
 */
void colour_matrix_on(void)
{
	reg_upd(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_ENABLE_MASK,
		COLOR_PROC_CTRL_SRGB_ENABLE_ON);
}

/**
 * colour_matrix_is_on() - is the colour matrix stage on
 *
 * Context: main.
 * Return: true while the stage maps the picture.
 */
bool8_t colour_matrix_is_on(void)
{
	/* constant returns, as colour_gamma_is_on() */
	if (reg_rd(COLOR_PROC_CTRL_REG) & COLOR_PROC_CTRL_SRGB_ENABLE_MASK)
		return 1u;
	return 0u;
}

/**
 * colour_matrix_fill() - load a computed matrix proof table or preset and turn the stage on
 * @table: enum colour_matrix
 *
 * colour_matrix_load(), colour_matrix_commit() and colour_matrix_on() at once. The stage then gives
 * R' = R + the sum of the three products + the offset, clamped to 0 .. 4095: with the input gamma
 * off the sum rounded half up to the 12-bit code, with it in the path the
 * exact sum rounded half up to the power-of-four step that keeps it a
 * COLOUR_MATRIX_IG_COUNT_BITS-bit count, never finer than 1 / COLOUR_MATRIX_IG_MIN_STEP code
 *.
 *
 * Context: main.
 * Return: as colour_matrix_load().
 */
bool8_t colour_matrix_fill(uint8_t table)
{
	if (!colour_matrix_load(table))
		return 0u;
	colour_matrix_commit(table);
	colour_matrix_on();
	return 1u;
}

/* the three channel control registers share the layout of bits 5:0; the start registers follow */
STATIC_ASSERT(COLOR_DPG_G_CTRL_REG - COLOR_DPG_R_CTRL_REG - 1u == 0u &&
		      COLOR_DPG_B_CTRL_REG - COLOR_DPG_G_CTRL_REG - 1u == 0u &&
		      COLOR_DPG_G_INIT_REG - COLOR_DPG_R_INIT_REG - 1u == 0u &&
		      COLOR_DPG_B_INIT_REG - COLOR_DPG_G_INIT_REG - 1u == 0u,
	      "pattern generator channel registers in R, G, B order");
#define PG_SAME(g, b, r) (((g) ^ (r)) | ((b) ^ (r)))
STATIC_ASSERT(PG_SAME(COLOR_DPG_G_CTRL_PIXEL_G_INC_EN_MASK, COLOR_DPG_B_CTRL_PIXEL_B_INC_EN_MASK,
		      COLOR_DPG_R_CTRL_PIXEL_R_INC_EN_MASK) == 0u,
	      "pattern generator pixel increment bit alike");
STATIC_ASSERT(PG_SAME(COLOR_DPG_G_CTRL_LINE_G_INC_EN_MASK, COLOR_DPG_B_CTRL_LINE_B_INC_EN_MASK,
		      COLOR_DPG_R_CTRL_LINE_R_INC_EN_MASK) == 0u,
	      "pattern generator line increment bit alike");
STATIC_ASSERT(PG_SAME(COLOR_DPG_G_CTRL_PG_G_CLAMP_EN_MASK, COLOR_DPG_B_CTRL_PG_B_CLAMP_EN_MASK,
		      COLOR_DPG_R_CTRL_PG_R_CLAMP_EN_MASK) == 0u,
	      "pattern generator clamp bit alike");

/* the channel bits of a control register: inversion, clamp, toggles and increments */
#define PG_CH_MASK                                                                    \
	(COLOR_DPG_R_CTRL_PG_ROUT_INV_EN_MASK | COLOR_DPG_R_CTRL_PG_R_CLAMP_EN_MASK | \
	 COLOR_DPG_R_CTRL_LINE_R_TOG_EN_MASK | COLOR_DPG_R_CTRL_LINE_R_INC_EN_MASK |  \
	 COLOR_DPG_R_CTRL_PIXEL_R_TOG_EN_MASK | COLOR_DPG_R_CTRL_PIXEL_R_INC_EN_MASK)

/**
 * colour_pg_off() - display pattern generator off (the display path shows its input again)
 *
 * Context: main.
 */
void colour_pg_off(void)
{
	reg_upd(COLOR_DPG_R_CTRL_REG, COLOR_DPG_R_CTRL_PG_ENABLE_MASK,
		COLOR_DPG_R_CTRL_PG_ENABLE_OFF);
}

/**
 * colour_pg_init() - the start value of one channel of a computed pattern
 * @pat: enum colour_pg
 * @ch: COLOUR_RED, COLOUR_GREEN or COLOUR_BLUE
 *
 * Context: any.
 * Return: the 12-bit start value, 0 for an unknown pattern.
 */
uint16_t colour_pg_init(uint8_t pat, uint8_t ch)
{
	if (pat == COLOUR_PG_WHITE)
		return COLOUR_PG_CODE_WHITE;
	if (pat == COLOUR_PG_GREY)
		return COLOUR_PG_CODE_GREY;
	if ((pat == COLOUR_PG_RED && ch == COLOUR_RED) ||
	    (pat == COLOUR_PG_GREEN && ch == COLOUR_GREEN) ||
	    (pat == COLOUR_PG_BLUE && ch == COLOUR_BLUE))
		return COLOUR_PG_CODE_WHITE;
	if (pat == COLOUR_PG_MIX && ch == COLOUR_BLUE)
		return COLOUR_PG_CODE_GREY;
	return 0u;
}

/**
 * colour_pg_mode() - how one channel of a computed pattern changes over the picture
 * @pat: enum colour_pg
 * @ch: COLOUR_RED, COLOUR_GREEN or COLOUR_BLUE
 *
 * Context: any.
 * Return: enum colour_pg_mode (COLOUR_PG_SOLID for an unknown pattern).
 */
uint8_t colour_pg_mode(uint8_t pat, uint8_t ch)
{
	if (pat == COLOUR_PG_HRAMP || pat == COLOUR_PG_FINE || pat == COLOUR_PG_FINE10)
		return COLOUR_PG_PIXEL;
	if (pat == COLOUR_PG_VRAMP)
		return COLOUR_PG_LINE;
	if (pat == COLOUR_PG_MIX && ch == COLOUR_RED)
		return COLOUR_PG_PIXEL;
	if (pat == COLOUR_PG_MIX && ch == COLOUR_GREEN)
		return COLOUR_PG_LINE;
	return COLOUR_PG_SOLID;
}

/**
 * colour_pg_pdelta() - the pixel delta of a computed pattern
 * @pat: enum colour_pg
 *
 * Context: any.
 * Return: the delta in 12-bit codes (in the 10-bit form bits 1:0 are a fraction), 0 for none.
 */
uint16_t colour_pg_pdelta(uint8_t pat)
{
	if (pat == COLOUR_PG_HRAMP || pat == COLOUR_PG_MIX)
		return COLOUR_PG_RAMP_DELTA;
	if (pat == COLOUR_PG_FINE || pat == COLOUR_PG_FINE10)
		return COLOUR_PG_FINE_DELTA;
	return 0u;
}

/**
 * colour_pg_pstep() - the pixel step of a computed pattern
 * @pat: enum colour_pg
 *
 * Context: any.
 * Return: the step in whole pixels (never 0: the step registers refuse 0).
 */
uint8_t colour_pg_pstep(uint8_t pat)
{
	if (pat == COLOUR_PG_HRAMP || pat == COLOUR_PG_MIX)
		return COLOUR_PG_HRAMP_STEP;
	return COLOUR_PG_FINE_STEP;
}

/**
 * colour_pg_ldelta() - the line delta of a computed pattern
 * @pat: enum colour_pg
 *
 * Context: any.
 * Return: the delta in 12-bit codes, 0 for none.
 */
uint16_t colour_pg_ldelta(uint8_t pat)
{
	if (pat == COLOUR_PG_VRAMP || pat == COLOUR_PG_MIX)
		return COLOUR_PG_RAMP_DELTA;
	return 0u;
}

/**
 * colour_pg_lstep() - the line step of a computed pattern
 * @pat: enum colour_pg
 *
 * Context: any.
 * Return: the step in whole lines (never 0).
 */
uint8_t colour_pg_lstep(uint8_t pat)
{
	if (pat == COLOUR_PG_VRAMP || pat == COLOUR_PG_MIX)
		return COLOUR_PG_VRAMP_STEP;
	return COLOUR_PG_FINE_STEP;
}

/* colour_pg_fill() values: the start values (R, G, B), deltas and steps (eighths), a register byte
 */
static uint16_t pg_in[COLOUR_ALL];
static uint16_t pg_pd, pg_ld, pg_ps, pg_ls;
static uint8_t pg_acc;

/* the channel bits of control register ch for the computed pattern pat */
static uint8_t pg_ctrl(uint8_t pat, uint8_t ch)
{
	uint8_t m = colour_pg_mode(pat, ch);

	if (m == COLOUR_PG_PIXEL)
		return COLOR_DPG_R_CTRL_PIXEL_R_INC_EN_ON | COLOR_DPG_R_CTRL_PG_R_CLAMP_EN_ON;
	if (m == COLOUR_PG_LINE)
		return COLOR_DPG_R_CTRL_LINE_R_INC_EN_ON | COLOR_DPG_R_CTRL_PG_R_CLAMP_EN_ON;
	return 0u;
}

/**
 * colour_pg_fill() - load a computed pattern into the display pattern generator and turn it on
 * @pat: enum colour_pg
 *
 * The form the generator held off while the three control registers, the
 * start values (bits 11:4 in each channel's register, bits 3:2 and 1:0 in the two shared ones), the
 * pixel and line deltas (bits 9:2, 11:10, 1:0) and steps (eighths of a pixel or line: bits 10:3,
 * 2:1, 0, 11) and the restart count (every frame: a still picture) are written; then the enable
 * bit. Every pattern but COLOUR_PG_FINE10 in the 12-bit form; the pseudo-random generator off.
 *
 * Context: main.
 * Return: false for an unknown pattern (nothing written), true when loaded and on.
 */
bool8_t colour_pg_fill(uint8_t pat)
{
	uint8_t ch;

	if (pat >= COLOUR_PGS)
		return 0u;
	/* file-scope values and one term per statement: no IRAM spill temporaries (DEBUG IRAM) */
	for (ch = 0u; ch < COLOUR_ALL; ch++)
		pg_in[ch] = colour_pg_init(pat, ch);
	pg_pd = colour_pg_pdelta(pat);
	pg_ld = colour_pg_ldelta(pat);
	pg_ps = (uint16_t)((uint16_t)colour_pg_pstep(pat) << COLOUR_PG_STEP_FRAC_BITS);
	pg_ls = (uint16_t)((uint16_t)colour_pg_lstep(pat) << COLOUR_PG_STEP_FRAC_BITS);
	reg_wr(COLOR_DPG_R_CTRL_REG, COLOR_DPG_R_CTRL_PG_ENABLE_OFF |
					     COLOR_DPG_R_CTRL_PG_MODE_PATTERN |
					     pg_ctrl(pat, COLOUR_RED));
	reg_wr(COLOR_DPG_G_CTRL_REG, pg_ctrl(pat, COLOUR_GREEN));
	reg_wr(COLOR_DPG_B_CTRL_REG, pg_ctrl(pat, COLOUR_BLUE));
	for (ch = 0u; ch < COLOUR_ALL; ch++)
		reg_wr((uint16_t)(COLOR_DPG_R_INIT_REG + ch),
		       (uint8_t)(pg_in[ch] >> COLOUR_PG_INIT_HI_POS));
	reg_wr(COLOR_DPG_PDELTA_REG, (uint8_t)(pg_pd >> COLOUR_PG_DELTA_MID_POS));
	reg_wr(COLOR_DPG_LDELTA_REG, (uint8_t)(pg_ld >> COLOUR_PG_DELTA_MID_POS));
	reg_wr(COLOR_DPG_PSTEP_REG, (uint8_t)(pg_ps >> COLOUR_PG_STEP_FRAC_BITS));
	reg_wr(COLOR_DPG_LSTEP_REG, (uint8_t)(pg_ls >> COLOUR_PG_STEP_FRAC_BITS));
	pg_acc = REG_VPUT(COLOR_DPG_HI_BITS_PG_PIXEL_DELTA, pg_pd >> COLOUR_PG_DELTA_HI_POS);
	pg_acc |= REG_VPUT(COLOR_DPG_HI_BITS_PIXEL_STEP, pg_ps >> 1);
	pg_acc |= REG_VPUT(COLOR_DPG_HI_BITS_PG_LINE_DELTA, pg_ld >> COLOUR_PG_DELTA_HI_POS);
	pg_acc |= REG_VPUT(COLOR_DPG_HI_BITS_LINE_STEP, pg_ls >> 1);
	reg_wr(COLOR_DPG_HI_BITS_REG, pg_acc);
	pg_acc = COLOR_DPG_CTRL0_RANDOM_FORMULA_GREY;
	pg_acc |= REG_VPUT(COLOR_DPG_CTRL0_PIXEL_STEP, pg_ps);
	pg_acc |= REG_VPUT(COLOR_DPG_CTRL0_LINE_STEP, pg_ls);
	reg_wr(COLOR_DPG_CTRL0_REG, pg_acc);
	pg_acc = REG_VPUT(COLOR_DPG_INIT_MID_PIXEL_STEP, pg_ps >> COLOUR_PG_STEP_HI_POS);
	pg_acc |= REG_VPUT(COLOR_DPG_INIT_MID_LINE_STEP, pg_ls >> COLOUR_PG_STEP_HI_POS);
	pg_acc |=
		REG_VPUT(COLOR_DPG_INIT_MID_PG_R_INIT, pg_in[COLOUR_RED] >> COLOUR_PG_INIT_MID_POS);
	pg_acc |= REG_VPUT(COLOR_DPG_INIT_MID_PG_G_INIT,
			   pg_in[COLOUR_GREEN] >> COLOUR_PG_INIT_MID_POS);
	pg_acc |= REG_VPUT(COLOR_DPG_INIT_MID_PG_B_INIT,
			   pg_in[COLOUR_BLUE] >> COLOUR_PG_INIT_MID_POS);
	reg_wr(COLOR_DPG_INIT_MID_REG, pg_acc);
	pg_acc = COLOR_DPG_INIT_LO_BIT_NUM_BITS12;
	if (pat == COLOUR_PG_FINE10)
		pg_acc = COLOR_DPG_INIT_LO_BIT_NUM_BITS10;
	pg_acc |= REG_VPUT(COLOR_DPG_INIT_LO_PG_R_INIT, pg_in[COLOUR_RED]);
	pg_acc |= REG_VPUT(COLOR_DPG_INIT_LO_PG_G_INIT, pg_in[COLOUR_GREEN]);
	pg_acc |= REG_VPUT(COLOR_DPG_INIT_LO_PG_B_INIT, pg_in[COLOUR_BLUE]);
	reg_wr(COLOR_DPG_INIT_LO_REG, pg_acc | COLOR_DPG_INIT_LO_SEED_CHANGE_OFF);
	pg_acc = REG_VPUT(COLOR_DPG_DELTA_LO_PG_PIXEL_DELTA, pg_pd);
	pg_acc |= REG_VPUT(COLOR_DPG_DELTA_LO_PG_LINE_DELTA, pg_ld);
	reg_wr(COLOR_DPG_DELTA_LO_REG, pg_acc);
	reg_wr(COLOR_DPG_RESET_REG, COLOR_DPG_RESET_FRAME_NUM_EVERY);
	reg_upd(COLOR_DPG_R_CTRL_REG, COLOR_DPG_R_CTRL_PG_ENABLE_MASK,
		COLOR_DPG_R_CTRL_PG_ENABLE_ON);
	return 1u;
}

/**
 * colour_pg_level() - one channel of the display pattern generator a solid patch level
 * @ch: COLOUR_RED, COLOUR_GREEN or COLOUR_BLUE (any other: nothing done)
 * @v: the 12-bit level
 *
 * The channel's control bits cleared (no step, no toggle, no inversion) and its start value v
 * written, the 12-bit form, the pattern generator on; the other two channels keep what they had
 * (a patch of three levels is three calls; between them a frame may show two of the three).
 *
 * Context: main.
 */
void colour_pg_level(uint8_t ch, uint16_t v)
{
	uint8_t mid, low;

	if (ch >= COLOUR_ALL)
		return;
	reg_clr((uint16_t)(COLOR_DPG_R_CTRL_REG + ch), PG_CH_MASK);
	reg_wr((uint16_t)(COLOR_DPG_R_INIT_REG + ch), (uint8_t)(v >> COLOUR_PG_INIT_HI_POS));
	if (ch == COLOUR_RED) {
		mid = COLOR_DPG_INIT_MID_PG_R_INIT_MASK;
		low = COLOR_DPG_INIT_LO_PG_R_INIT_MASK;
	} else if (ch == COLOUR_GREEN) {
		mid = COLOR_DPG_INIT_MID_PG_G_INIT_MASK;
		low = COLOR_DPG_INIT_LO_PG_G_INIT_MASK;
	} else {
		mid = COLOR_DPG_INIT_MID_PG_B_INIT_MASK;
		low = COLOR_DPG_INIT_LO_PG_B_INIT_MASK;
	}
	/* the two low bit pairs of v repeated into every channel's place, then masked to this one
	 */
	reg_upd(COLOR_DPG_INIT_MID_REG, mid,
		(uint8_t)(((v >> COLOUR_PG_INIT_MID_POS) & COLOR_DPG_INIT_MID_PG_B_INIT_MASK) *
			  COLOUR_PG_PAIR_SPREAD));
	reg_upd(COLOR_DPG_INIT_LO_REG, (uint8_t)(low | COLOR_DPG_INIT_LO_BIT_NUM_MASK),
		(uint8_t)((v & COLOR_DPG_INIT_LO_PG_B_INIT_MASK) * COLOUR_PG_PAIR_SPREAD) |
			COLOR_DPG_INIT_LO_BIT_NUM_BITS12);
	reg_upd(COLOR_DPG_R_CTRL_REG,
		COLOR_DPG_R_CTRL_PG_ENABLE_MASK | COLOR_DPG_R_CTRL_PG_MODE_MASK,
		COLOR_DPG_R_CTRL_PG_ENABLE_ON | COLOR_DPG_R_CTRL_PG_MODE_PATTERN);
}
