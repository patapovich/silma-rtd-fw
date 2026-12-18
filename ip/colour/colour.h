/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Display colour stages (spec/chip/rl6492/regs.tsv COLOR_*, number formats spec/colour/pipe.tsv,
 * design:colour): per-channel gain and offset of the whole frame, the output gamma table
 * (computed proof tables, the tone-map curves of design:hdr), its latch and the PCM mode bit
 * (computed proof tables, OF-PCM-MODE / OF-PCM-LATCH) and the input gamma table of the PCM
 * chain (computed proof tables, OF-PCM-IGNODES), and the 3x3 colour matrix (computed proof
 * tables). The other stages of the chain (dither, conversions) stay at their
 * reset or boot values. The verbs write registers only; which stage is on and with what values is
 * the caller's choice. Owner: none in the image yet (host tests and the DEBUG proof command; the
 * colour service comes later).
 */
#ifndef SILMA_IP_COLOUR_COLOUR_H
#define SILMA_IP_COLOUR_COLOUR_H

#include "port/compiler.h"

/* gamma table channels: the field values of COLOR_GAMMA_CTRL gamma_channel_ctrl */
enum colour_channel {
	COLOUR_RED,
	COLOUR_GREEN,
	COLOUR_BLUE,
	COLOUR_ALL,
};

/* the computed proof tables of colour_gamma_fill() */
enum colour_table {
	COLOUR_TABLE_IDENTITY, /* node k = k x COLOUR_GAMMA_IDENTITY_STEP: output = input */
	COLOUR_TABLE_INVERT,   /* an 8-bit v comes out as 255 - v */
	COLOUR_TABLES,
};

/* the table load forms of colour_gamma_open_probe */
enum colour_form {
	COLOUR_FORM_TWO_STEP,  /* the port opens, then address mode */
	COLOUR_FORM_ONE_WRITE, /* the port opens in address mode in the same control write */
	COLOUR_FORM_NO_ADDR,   /* no address bytes: the form of colour_gamma_open() */
	COLOUR_FORMS,
};

/*
 * the computed input gamma proof tables of colour_ig_fill (pipe.tsv ig_*):
 * the end node stands at input COLOUR_IG_END_INPUT with its value as stored, so in the last
 * segment the identity is not exact (white, input 4080, gives 4078)
 */
enum colour_ig_table {
	COLOUR_IG_IDENTITY,   /* output = input below 4064, thresholds ig_bypass_lo / _hi */
	COLOUR_IG_RESCALED,   /* as the identity, thresholds ig_rescaled_lo / _hi */
	COLOUR_IG_KINK,       /* identity + ig_kink_codes on one node per division */
	COLOUR_IG_HALF,       /* identity + half a code on a fine and a middle node */
	COLOUR_IG_FRAC,       /* identity + sixteenths on the fine nodes, a quarter on one */
	COLOUR_IG_FINE2,      /* identity + an eighth of a code on the fine nodes but node 0 */
	COLOUR_IG_LATCH_END,  /* codes 0 .. 15 on latch words 58 .. 73, identity from node 9 */
	COLOUR_IG_LATCH_ENDH, /* the latch end table + half a code: between the words */
	COLOUR_IG_TABLES,
};

/*
 * the computed latch tables of colour_latch_fill() (the PCM form of the output gamma: the dark end
 * below COLOUR_PCM_LATCH_END while the input gamma is on; OF-PCM-LATCH)
 */
enum colour_latch {
	COLOUR_LATCH_ZERO, /* every word 0 (the reading of a latch never written) */
	COLOUR_LATCH_RAMP, /* word j = (j + 1) x COLOUR_PCM_LATCH_RAMP_STEP: a read names its word
			    */
	COLOUR_LATCHES,
};

/*
 * the computed colour matrix proof tables of colour_matrix_fill() (pipe.tsv matrix_*,
 *): each with its scale and an effect on every pixel the D CRC model computes
 */
enum colour_matrix {
	COLOUR_MATRIX_ZERO,     /* every coefficient and offset 0: the picture unchanged */
	COLOUR_MATRIX_SWAP_RB,  /* red and blue exchanged (1.0 terms at the scale s1.10) */
	COLOUR_MATRIX_HALF,     /* each channel times 1/2 */
	COLOUR_MATRIX_MINUS1,   /* the diagonal one code below 1.0: sign form, negative rounding */
	COLOUR_MATRIX_PLUS1,    /* the diagonal one code above 1.0: positive rounding */
	COLOUR_MATRIX_PAIR,     /* one code on the diagonal and on the next channel: sum rounding */
	COLOUR_MATRIX_G_HALF_R, /* green plus red / 2: an off-diagonal term, the clamp at the top */
	COLOUR_MATRIX_G_MINUS_R, /* green minus red: the most negative code, the clamp at 0 */
	COLOUR_MATRIX_DOUBLE,    /* each channel times 2 at the scale s2.9 */
	COLOUR_MATRIX_SHIFT0,    /* each channel times 5/4 at the reset scale s0.011 */
	COLOUR_MATRIX_OFS_R,     /* red + 256 codes */
	COLOUR_MATRIX_OFS_G_NEG, /* green - 3840 codes */
	COLOUR_MATRIXES,
};

void colour_gamma_off(void);
void colour_gamma_on(void);
bool8_t colour_gamma_is_on(void);
void colour_gamma_open(uint8_t channel);
void colour_gamma_open_probe(uint8_t form, uint16_t start);
void colour_gamma_node(uint16_t v);
void colour_gamma_close(void);
uint16_t colour_table_node(uint8_t table, uint16_t k);
bool8_t colour_gamma_fill(uint8_t channel, uint8_t table);
bool8_t colour_gamma_curve(uint8_t channel, uint8_t curve);
void colour_set_gain(uint16_t r, uint16_t g, uint16_t b);
void colour_set_offset(uint16_t r, uint16_t g, uint16_t b);
void colour_stages(bool8_t gain, bool8_t offset);
uint8_t colour_ig_ctrl(void);
void colour_ig_off(void);
void colour_ig_on(void);
uint8_t colour_ig_lo(uint8_t table);
uint8_t colour_ig_hi(uint8_t table);
uint16_t colour_ig_node(uint8_t table, uint8_t i);
bool8_t colour_ig_fill(uint8_t table);
void colour_ig_fill_dial(uint8_t node1);
void colour_pcm_mode(bool8_t on);
uint16_t colour_latch_node(uint8_t table, uint8_t j);
bool8_t colour_latch_fill(uint8_t table);
void colour_matrix_off(void);
uint16_t colour_matrix_coef(uint8_t table, uint8_t row, uint8_t col);
uint16_t colour_matrix_ofs(uint8_t table, uint8_t ch);
uint8_t colour_matrix_scale(uint8_t table);
bool8_t colour_matrix_fill(uint8_t table);

#endif /* SILMA_IP_COLOUR_COLOUR_H */
