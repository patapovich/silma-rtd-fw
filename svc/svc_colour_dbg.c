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
#include "ip/colour/colour_matrices.h"
#include "ip/colour/colour_pipe.h"
#include "ip/colour/shp.h"
#include "ip/scaler/scaler.h"
#include "kernel/dbg_cmd.h"
#include "kernel/k.h"
#include "lib/settings_values.h"
#include "svc/svc.h"

STATIC_ASSERT(DBG_COLOUR_MAX - DBG_COLOUR_HDR_IN == 0u &&
		      DBG_COLOUR_HDR_IN - DBG_COLOUR_HDR_SET - 1u == 0u &&
		      DBG_COLOUR_HDR_SET - DBG_COLOUR_SAVE - 1u == 0u &&
		      DBG_COLOUR_SAVE - DBG_COLOUR_HUE - 1u == 0u &&
		      DBG_COLOUR_HUE - DBG_COLOUR_SAT - 1u == 0u &&
		      DBG_COLOUR_SAT - DBG_COLOUR_GAMMA - 1u == 0u &&
		      DBG_COLOUR_GAMMA - DBG_COLOUR_PRESET - 1u == 0u &&
		      DBG_COLOUR_PRESET - DBG_COLOUR_CONTRAST - 1u == 0u &&
		      DBG_COLOUR_CONTRAST - DBG_COLOUR_CB_BYTE - 1u == 0u &&
		      DBG_COLOUR_CB_BYTE - DBG_COLOUR_CB_IDX - 1u == 0u &&
		      DBG_COLOUR_CB_IDX - DBG_COLOUR_SHARP - 1u == 0u,
	      "the gain / offset port pair between the Sharpness and the Contrast setting");
STATIC_ASSERT(DBG_COLOUR_SHARP > DBG_COLOUR_HDR_LIN && DBG_COLOUR_HDR_LIN > DBG_COLOUR_HDR &&
		      DBG_COLOUR_HDR > DBG_COLOUR_SHP_GAIN,
	      "the HDR pair after the sharpness pair");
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
	      "the C5 49 08, 13 and 14 argument is the curve number");
/* the C5 49 COLOUR_IG argument of curve 0's linear-light table, inside this file only */
#define IG_ARG_LIN (COLOUR_IG_TABLES + 1u)
STATIC_ASSERT(IG_ARG_LIN + COLOUR_CURVES <= DBG_COLOUR_IG_DIAL,
	      "the linear-light tables between the proof tables and the dial");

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

/*
 * BL-255: the matrix and input gamma enables take effect at once, so a
 * write in the middle of a frame shows one torn frame (a horizontal stripe). C5 49 COLOUR_MATRIX
 * and COLOUR_IG load their tables at once (the matrix port holds them behind its apply flag) and
 * leave the enable writes to the vertical blank after the next display enable stop, sought by
 * EV_COLOUR_SYNC of the debug service; an input gamma table that is on is turned off there, loaded
 * in the next pass, and turned on in the next blank (no second buffer, one whole frame
 * without it, none torn). C5 49 COLOUR_HDR leaves the output gamma enable for the same blank as the
 * matrix enable. C5 49 COLOUR_HDR_LIN: all three enables in one blank, so while its input gamma
 * table still waits to be loaded the output gamma and matrix writes wait too. The gain and offset
 * codes with their stage enables, the output gamma enable after a table load and C5 49 COLOUR_OFF
 * wait for the blank as well (every byte acts at once); a table load turns
 * an output gamma that is on off at once. Any other operation first writes what is left at once.
 */
#define SYNC_NONE 0u /* nothing left for the blank */
#define SYNC_OFF  1u /* the stage off */
#define SYNC_ON   2u /* the stage on (matrix: the table in colour_sync.mxt) */
/* matrix: only the enable (the scale and the apply flag went with the load, stage off) */
#define SYNC_MX_ENABLE 5u
/* input gamma: off in the blank, then SYNC_IG_FILL */
#define SYNC_IG_LOAD 3u
/* input gamma: the table colour_sync.igv loaded in the next pass (no wait), then SYNC_ON */
#define SYNC_IG_FILL 4u
/* as svc_osd: the longest edge wait of one pass, under the 5 ms of a handler */
#define SYNC_EDGE_WAIT_MS 4u
/*
 * no display enable stop for this long (no display frames: nobody sees a torn one): the
 * writes at once; six frames at 30 Hz, as svc_osd OSD_MOVE_SEEK_MAX_MS
 */
#define SYNC_SEEK_MAX_MS 200u

static struct {
	uint8_t mx;  /* SYNC_* of the matrix */
	uint8_t mxt; /* the table colour_matrix_load() loaded last */
	uint8_t ig;  /* SYNC_* of the input gamma */
	uint8_t igv; /* the C5 49 COLOUR_IG argument (or IG_ARG_LIN + curve) of a SYNC_IG_LOAD */
	uint8_t og;  /* SYNC_ON: the output gamma on (its table is loaded), SYNC_OFF: off */
	uint8_t cb;  /* SYNC_OFF: gain and offset stages off, or COLOUR_GAIN / OFFSET / BOTH */
	uint8_t cbv; /* the argument of that operation */
	uint16_t t0; /* k_now16() at the start of the seek */
} XDATA colour_sync;

/*
 * the input gamma table of C5 49 COLOUR_IG argument v (1 .. 8 or the dial) or the linear-light
 * table v - IG_ARG_LIN with the PCM mode it needs, the stage left off
 */
static void ig_load_arg(uint8_t v)
{
	if (v >= DBG_COLOUR_IG_DIAL) {
		colour_ig_fill_dial(v);
	} else if (v >= IG_ARG_LIN) {
		(void)colour_ig_lin((uint8_t)(v - IG_ARG_LIN));
		colour_pcm_mode(1u); /* the stage is off: no change in the picture */
	} else {
		(void)colour_ig_fill((uint8_t)(v - 1u));
	}
}

STATIC_ASSERT(DBG_COLOUR_GAIN > SYNC_ON && DBG_COLOUR_OFFSET > SYNC_ON && DBG_COLOUR_BOTH > SYNC_ON,
	      "colour_sync.cb: the operation codes apart from SYNC_*");

/* the gain / offset write of colour_sync.cb: the codes, then the stage enables */
static void cb_write(void)
{
	uint8_t op = colour_sync.cb;
	uint16_t code;

	if (op == DBG_COLOUR_GAIN) {
		code = (uint16_t)((uint16_t)colour_sync.cbv << ARG_GAIN_SHIFT);
		colour_set_gain(code, code, code);
		colour_stages(1u, 0u);
	} else if (op == SYNC_OFF) {
		colour_stages(0u, 0u);
	} else if (op != SYNC_NONE) {
		/* OF-COLOUR-GAINOFS: COLOUR_BOTH keeps the gain codes and turns both stages on */
		code = (uint16_t)((uint16_t)colour_sync.cbv << ARG_OFS_SHIFT);
		colour_set_offset(code, code, code);
		colour_stages(op == DBG_COLOUR_BOTH, 1u);
	}
	colour_sync.cb = SYNC_NONE;
}

/*
 * the writes left for the blank, in it or at once: the gain / offset codes and enables, the output
 * gamma enable, the matrix enable, the input gamma enable or the first half of its load; the second
 * half stays for the next blank
 */
static void sync_write(void)
{
	cb_write();
	/* C5 49 COLOUR_HDR_LIN: the output gamma and the matrix wait for the input gamma's on */
	if (colour_sync.og != SYNC_ON ||
	    (colour_sync.ig != SYNC_IG_LOAD && colour_sync.ig != SYNC_IG_FILL)) {
		if (colour_sync.og == SYNC_ON)
			colour_gamma_on();
		else if (colour_sync.og == SYNC_OFF)
			colour_gamma_off();
		colour_sync.og = SYNC_NONE;
		if (colour_sync.mx == SYNC_OFF) {
			colour_matrix_off();
		} else if (colour_sync.mx == SYNC_ON) {
			colour_matrix_commit(colour_sync.mxt);
			colour_matrix_on();
		} else if (colour_sync.mx == SYNC_MX_ENABLE) {
			colour_matrix_on();
		}
		colour_sync.mx = SYNC_NONE;
	}
	if (colour_sync.ig == SYNC_OFF) {
		colour_ig_off();
		colour_sync.ig = SYNC_NONE;
	} else if (colour_sync.ig == SYNC_ON) {
		colour_ig_on();
		colour_sync.ig = SYNC_NONE;
	} else if (colour_sync.ig == SYNC_IG_LOAD) {
		colour_ig_off(); /* the load gets a pass of its own */
		colour_sync.ig = SYNC_IG_FILL;
	} else if (colour_sync.ig == SYNC_IG_FILL) {
		ig_load_arg(colour_sync.igv);
		colour_sync.ig = SYNC_ON;
	}
}

/* everything left written at once (before an operation that is not synced) */
static void sync_flush(void)
{
	sync_write();
	sync_write();
	sync_write();
}

/* a write is left for the blank: seek the next display enable stop */
static void sync_start(void)
{
	colour_sync.t0 = k_now16();
	k_post(SVC_DBG, EV_COLOUR_SYNC);
}

void svc_colour_sync(void) BANKED
{
	if (colour_sync.mx == SYNC_NONE && colour_sync.ig == SYNC_NONE &&
	    colour_sync.og == SYNC_NONE && colour_sync.cb == SYNC_NONE)
		return;
	if (colour_sync.ig == SYNC_IG_FILL) {
		sync_write(); /* the table, stage off: no edge needed; the on in the next blank */
		sync_start();
		return;
	}
	if ((uint16_t)(k_now16() - colour_sync.t0) < SYNC_SEEK_MAX_MS &&
	    !scaler_blank_enter(SYNC_EDGE_WAIT_MS)) {
		k_post(SVC_DBG, EV_COLOUR_SYNC); /* the next pass, the next window */
		return;
	}
	scaler_blank_show();
	sync_write();
	scaler_blank_leave();
	if (colour_sync.ig != SYNC_NONE)
		sync_start(); /* the input gamma on in the next blank */
}

/* the output gamma table is loaded: its enable left for the blank */
static void gamma_on_sync(void)
{
	colour_sync.og = SYNC_ON;
	sync_start();
}

/* the gamma table: the computed table on every channel, then the stage on */
static void table_on(uint8_t table)
{
	if (colour_gamma_fill(COLOUR_ALL, table))
		gamma_on_sync();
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

/* the control byte as the first input gamma operation found it, for the bench (OF-PCM-MODE) */
static void ig_save_found(void)
{
	if (colour_ig_found[0] != DBG_COLOUR_IG_FOUND) {
		colour_ig_found[1] = colour_ig_ctrl();
		colour_ig_found[0] = DBG_COLOUR_IG_FOUND;
	}
}

/* the table of ig_load_arg() argument v, its enable (and an off before it) left for the blank */
static void ig_request(uint8_t v)
{
	if (colour_sync.ig == SYNC_IG_LOAD || colour_sync.ig == SYNC_IG_FILL || colour_ig_is_on()) {
		colour_sync.igv = v; /* on now: off in the blank, then the load */
		colour_sync.ig = SYNC_IG_LOAD;
	} else {
		ig_load_arg(v); /* off now (or a load left for the blank): load at once */
		colour_sync.ig = SYNC_ON;
	}
}

/*
 * C5 49 COLOUR_IG v (OF-PCM-IGNODES): v = 0 the input gamma stage off, v = 1 .. 8 the proof table
 * v - 1 loaded and the stage on, v = COLOUR_IG_DIAL or higher the identity with node 1 stored as v
 * (OF-PCM-LATCH) and the stage on, any other v nothing done; the output gamma, matrix, gain and
 * offset stages are the caller's (C5 49 COLOUR_OFF first). The first call saves the control byte
 * it finds. The enable writes wait for the blank (colour_sync).
 */
static void input_gamma(uint8_t v)
{
	ig_save_found();
	if (v == DBG_COLOUR_IG_OFF)
		colour_sync.ig = SYNC_OFF;
	else if (v >= DBG_COLOUR_IG_DIAL || v <= COLOUR_IG_TABLES)
		ig_request(v);
	else
		return; /* an unknown table: nothing done */
	sync_start();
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
 * a setting of the picture: the live value of the store as DDC/CI sets it, not saved; before the
 * store is loaded (SL.ARM) the display service alone. A value out of range: nothing done. A plain
 * function as below
 */
static void setting(uint8_t id, uint8_t v)
{
	if (svc_set_put(id, v, SV_SRC_DDC) == E_BUSY)
		svc_disp_setting(id, v);
}

/* C5 49 COLOUR_SAVE v: the live value v (SV_*) as a key change: it is saved. A plain function */
static void save(uint8_t v)
{
	(void)svc_set_put(v, svc_set_get(v), SV_SRC_KEY);
}

/*
 * C5 49 COLOUR_SHP / COLOUR_SHP_GAIN (OF-COLOUR-SHP): the sharpness block in HICODE;
 * COLOUR_SHARP: the Sharpness setting itself (svc/svc_disp_pic.c). Plain functions: a BANKED
 * function must not end with a BANKED call (docs/banking.md, sdcc_banked_jump).
 */
static void sharpness(uint8_t op, uint8_t v)
{
	if (op == DBG_COLOUR_SHP)
		colour_shp_set(v);
	else if (op == DBG_COLOUR_SHP_GAIN)
		colour_shp_gain(v);
	else
		setting(SV_SHARPNESS, v);
}

/*
 * C5 49 COLOUR_MATRIX v: 0 off, else proof table v - 1 loaded at once (the load
 * refuses a higher v); the enable waits for the blank (colour_sync), the scale and the apply flag
 * too while the stage is on (taken a frame later: a clean frame of the old table, then the new)
 */
static void matrix(uint8_t v)
{
	if (v == DBG_COLOUR_MATRIX_OFF) {
		colour_sync.mx = SYNC_OFF;
	} else if (colour_matrix_load((uint8_t)(v - 1u))) {
		colour_matrix_res = DBG_COLOUR_MATRIX_LOADED;
		colour_sync.mxt = (uint8_t)(v - 1u);
		colour_sync.mx = SYNC_ON;
		if (!colour_matrix_is_on()) {
			/* off: the values first */
			colour_matrix_commit(colour_sync.mxt);
			colour_sync.mx = SYNC_MX_ENABLE;
		}
	} else {
		colour_matrix_res = DBG_COLOUR_MATRIX_REFUSED;
		return;
	}
	sync_start();
}

/*
 * C5 49 COLOUR_HDR v (design:hdr first stage, USER US-005 plan a): the tone-map curve v with the
 * output gamma stage left off (its table has no second buffer), then the half BT.2020 preset
 * matrix as C5 49 COLOUR_MATRIX loads it; the output gamma enable waits for the blank of the
 * matrix enable (both stages change in one frame). A curve v the load refuses: nothing done.
 */
static void hdr_first(uint8_t v)
{
	if (!colour_gamma_curve(COLOUR_ALL, v))
		return;
	colour_sync.og = SYNC_ON;
	matrix((uint8_t)(DBG_COLOUR_MATRIX_PRESET + COLOUR_MATRIX_PRESET_UHD_HALF));
	if (colour_matrix_res == DBG_COLOUR_MATRIX_REFUSED)
		sync_start(); /* the matrix port did not answer: the curve alone in the blank */
}

/*
 * C5 49 COLOUR_HDR_LIN v (design:hdr linear-light chain, USER US-005 plan a): the output gamma of
 * curve v (tone map and panel encoding from linear light) with its stage left off, the input gamma
 * table of curve v (signal code to linear light, PCM mode on) and the full BT.2020 preset matrix;
 * the three enables go in one blank. The caller turns the input gamma off again with C5 49
 * COLOUR_IG 0 (COLOUR_OFF leaves it). A curve v the load refuses: nothing done.
 */
static void hdr_lin(uint8_t v)
{
	if (!colour_gamma_lin(v))
		return;
	colour_sync.og = SYNC_ON;
	ig_save_found();
	ig_request((uint8_t)(IG_ARG_LIN + v));
	matrix((uint8_t)(DBG_COLOUR_MATRIX_PRESET + COLOUR_MATRIX_PRESET_UHD));
	if (colour_matrix_res == DBG_COLOUR_MATRIX_REFUSED)
		sync_start(); /* the matrix port did not answer: the two curves in the blank */
}

/*
 * C5 49 COLOUR_HDR_IN v (design:hdr "Proofs"): the published transfer function by hand, the path
 * from there on is that of a source. A plain function
 */
static void hdr_in(uint8_t v)
{
	svc_in.hdr_held = 0u;
	if (v == DBG_COLOUR_HDR_IN_FREE)
		v = SVC_HDR_NONE;
	else if (v <= SVC_HDR_HLG)
		svc_in.hdr_held = 1u;
	else
		return;
	svc_in.hdr = v;
	k_post(SVC_SET, EV_SET_PICTURE);
}

void svc_colour_dbg(uint8_t op, uint8_t v) BANKED
{
	if (op == DBG_COLOUR_IG) {
		input_gamma(v);
		return;
	}
	if (op == DBG_COLOUR_MATRIX) {
		matrix(v);
		return;
	}
	sync_flush();
	if (op == DBG_COLOUR_OFF) {
		colour_sync.og = SYNC_OFF;
		colour_sync.cb = SYNC_OFF;
		colour_sync.mx = SYNC_OFF;
		sync_start();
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
			gamma_on_sync();
	} else if (op == DBG_COLOUR_GAIN || op == DBG_COLOUR_OFFSET || op == DBG_COLOUR_BOTH) {
		colour_sync.cbv = v;
		colour_sync.cb = op;
		sync_start();
	} else if (op == DBG_COLOUR_PROBE) {
		probe(v);
	} else if (op == DBG_COLOUR_BG) {
		background(v);
	} else if (op == DBG_COLOUR_CURVE) {
		/* design:hdr: the tone-map curve as a table, so the D CRC model predicts it */
		if (colour_gamma_curve(COLOUR_ALL, v))
			gamma_on_sync();
	} else if (op == DBG_COLOUR_PCM) {
		pcm(v);
	} else if (op == DBG_COLOUR_PG) {
		/* OF-COLOUR-DPG: 0 off, else pattern v - 1 (the fill refuses a higher v) */
		if (v == DBG_COLOUR_PG_OFF)
			colour_pg_off();
		else
			(void)colour_pg_fill((uint8_t)(v - 1u));
	} else if (op == DBG_COLOUR_CONTRAST) {
		setting(SV_CONTRAST, v);
	} else if (op == DBG_COLOUR_PRESET) {
		setting(SV_COLOUR, v);
	} else if (op == DBG_COLOUR_GAMMA) {
		setting(SV_GAMMA, v);
	} else if (op == DBG_COLOUR_SAT) {
		setting(SV_SATURATION, v);
	} else if (op == DBG_COLOUR_HUE) {
		setting(SV_HUE, v);
	} else if (op == DBG_COLOUR_SAVE) {
		save(v);
	} else if (op == DBG_COLOUR_HDR_SET) {
		setting(SV_HDR, v);
	} else if (op == DBG_COLOUR_HDR_IN) {
		hdr_in(v);
	} else if (op >= DBG_COLOUR_CB_IDX) {
		/* OF-COLOUR-CB-ORDER: one byte of the gain / offset port, at once */
		if (op == DBG_COLOUR_CB_IDX)
			colour_cb_index(v);
		else
			colour_cb_byte(v);
	} else if (op == DBG_COLOUR_HDR) {
		hdr_first(v);
	} else if (op == DBG_COLOUR_HDR_LIN) {
		hdr_lin(v);
	} else if (op >= DBG_COLOUR_SHP) {
		sharpness(op, v);
	} else if (op >= DBG_COLOUR_PG_LEVEL_R) {
		colour_pg_level((uint8_t)(op - DBG_COLOUR_PG_LEVEL_R),
				(uint16_t)((uint16_t)v << COLOUR_PG_LEVEL_SHIFT));
	}
}
