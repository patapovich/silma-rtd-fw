/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Display colour stages (spec/chip/rl6492/regs.tsv COLOR_*, number formats spec/colour/pipe.tsv,
 * design:colour): per-channel gain and offset of the whole frame, the output gamma table
 * (computed proof tables, the tone-map curves of design:hdr) and the input gamma table of the PCM
 * chain (computed proof tables, OF-PCM-IGNODES). The other stages of the chain
 * (matrix, dither, conversions) stay at their reset or boot values. The verbs write registers
 * only; which stage is on and with what values is the caller's choice. Owner: none in the image
 * yet (host tests and the DEBUG proof command; the colour service comes later).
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
	COLOUR_IG_IDENTITY, /* output = input below 4064, thresholds ig_bypass_lo / _hi */
	COLOUR_IG_RESCALED, /* as the identity, thresholds ig_rescaled_lo / _hi */
	COLOUR_IG_KINK,     /* identity + ig_kink_codes on one node per division */
	COLOUR_IG_HALF,     /* identity + half a code on a fine and a middle node */
	COLOUR_IG_FRAC,     /* identity + sixteenths on the fine nodes, a quarter on one */
	COLOUR_IG_TABLES,
};

void colour_gamma_off(void);
void colour_gamma_on(void);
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

#endif /* SILMA_IP_COLOUR_COLOUR_H */
