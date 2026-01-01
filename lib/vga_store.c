// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The modes an analog input keeps (lib/vga_store.h). A mode in bytes: line rate 7:0, line rate 11:8
 * and lines 11:8, lines 7:0, polarity and phase, clocks of a line 7:0, clocks 11:8 and H start
 * 11:8, H start 7:0, V start.
 */
#include "lib/vga_store.h"

/* two measures of one line rate differ by less than this, in 100 Hz */
#define HF_NEAR 2u

/* bits and bytes of an entry (spec/vga/README.md) */
#define NIBBLE       4u
#define NIBBLE_LOW   0x0Fu
#define NIBBLE_HIGH  0xF0u
#define BYTE         8u
#define PHASE_BITS   6u
#define PHASE_MASK   0x3Fu
#define NONE         0xFFu
#define E_HF         0u
#define E_HF_LINES   1u
#define E_LINES      2u
#define E_SIGN_PHASE 3u
#define E_TOTAL      4u
#define E_TOTAL_H    5u
#define E_H          6u
#define E_V          7u

struct vga_store XDATA vga_store;
uint8_t XDATA vga_store_gen;

static struct {
	uint8_t e[VGA_STORE_ENTRY];
	uint8_t i;
	uint8_t k;
	uint16_t hf;
} XDATA vs;

/**
 * vga_store_clear() - nothing is known
 *
 * Context: main.
 * Return: 1: something was.
 */
uint8_t vga_store_clear(void) BANKED
{
	uint8_t i;

	/* bytes that were never written read 0: a line rate of 0 is no mode either */
	vs.k = vga_store.level_ok == VGA_STORE_LEVELS_OK ? 1u : 0u;
	i = vga_store.mode[0][E_LINES];
	if (i != NONE && i != 0u)
		vs.k = 1u;
	vga_store_gen++;
	for (i = 0u; i < sizeof(vga_store); i++)
		((uint8_t XDATA *)&vga_store)[i] = NONE;
	return vs.k;
}

/* the place of the mode, VGA_STORE_MODES: it is not there */
static uint8_t at(const struct vga_meas XDATA *m)
{
	uint8_t XDATA *e = vga_store.mode[0];
	uint8_t i;

	for (i = 0u; i < VGA_STORE_MODES; i++, e += VGA_STORE_ENTRY) {
		if (e[E_LINES] != (uint8_t)m->lines ||
		    (e[E_HF_LINES] & NIBBLE_LOW) != (uint8_t)(m->lines >> BYTE) ||
		    e[E_SIGN_PHASE] >> PHASE_BITS != m->polarity)
			continue;
		vs.hf = (uint16_t)(e[E_HF_LINES] >> NIBBLE) << BYTE | e[E_HF];
		if ((uint16_t)(vs.hf + HF_NEAR - m->hf) <= HF_NEAR + HF_NEAR)
			break;
	}
	return i;
}

/* the modes before place @i one place back, vs.e in front */
static void to_front(uint8_t i)
{
	vga_store_gen++;
	for (; i != 0u; i--)
		for (vs.k = 0u; vs.k < VGA_STORE_ENTRY; vs.k++)
			vga_store.mode[i][vs.k] = vga_store.mode[i - 1u][vs.k];
	for (vs.k = 0u; vs.k < VGA_STORE_ENTRY; vs.k++)
		vga_store.mode[0][vs.k] = vs.e[vs.k];
}

/**
 * vga_store_find() - how a mode was sampled the last time
 * @m: what its syncs say
 * @t: out: the values
 *
 * A mode that is found is the last one to give way. That order alone is not worth a save.
 * Context: main.
 * Return: 1, 0: not known, @t is as it was.
 */
uint8_t vga_store_find(const struct vga_meas XDATA *m, struct vga_tune XDATA *t) BANKED
{
	vs.i = at(m);
	if (vs.i == VGA_STORE_MODES)
		return 0u;
	for (vs.k = 0u; vs.k < VGA_STORE_ENTRY; vs.k++)
		vs.e[vs.k] = vga_store.mode[vs.i][vs.k];
	to_front(vs.i);
	t->h_total = (uint16_t)(vs.e[E_TOTAL_H] >> NIBBLE) << BYTE | vs.e[E_TOTAL];
	t->h_start = (uint16_t)(vs.e[E_TOTAL_H] & NIBBLE_LOW) << BYTE | vs.e[E_H];
	t->v_start = vs.e[E_V];
	t->phase = vs.e[E_SIGN_PHASE] & PHASE_MASK;
	return 1u;
}

/**
 * vga_store_put() - the values of a mode are kept
 * @m: what its syncs say
 * @t: its values
 *
 * Context: main.
 */
void vga_store_put(const struct vga_meas XDATA *m, const struct vga_tune XDATA *t) BANKED
{
	vs.i = at(m);
	if (vs.i == VGA_STORE_MODES)
		vs.i--;
	vs.e[E_HF] = (uint8_t)m->hf;
	vs.e[E_HF_LINES] = ((uint8_t)(m->hf >> NIBBLE) & NIBBLE_HIGH) |
			   ((uint8_t)(m->lines >> BYTE) & NIBBLE_LOW);
	vs.e[E_LINES] = (uint8_t)m->lines;
	vs.e[E_SIGN_PHASE] = (uint8_t)(m->polarity << PHASE_BITS) | (t->phase & PHASE_MASK);
	vs.e[E_TOTAL] = (uint8_t)t->h_total;
	vs.e[E_TOTAL_H] = ((uint8_t)(t->h_total >> NIBBLE) & NIBBLE_HIGH) |
			  ((uint8_t)(t->h_start >> BYTE) & NIBBLE_LOW);
	vs.e[E_H] = (uint8_t)t->h_start;
	vs.e[E_V] = t->v_start;
	to_front(vs.i);
}
