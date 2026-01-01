// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The sums of the automatic adjustment (lib/vga_adj.h). No registers.
 */
#include "lib/vga_adj.h"

/* belief: the gain falls with code + this */
#define GAIN_BASE 252u
#define GAIN_LAST (GAIN_BASE + U8_MAX)

/* a phase is as good as the best one while its sum is within an eighth of it */
#define GOOD_SHIFT 3u

/* scratch in XDATA: locals would spill into internal RAM */
static struct {
	uint32_t l;
	uint8_t limit;
	uint8_t at;   /* start of the longest run of good phases */
	uint8_t len;  /* its length */
	uint8_t from; /* start of the running one */
	uint8_t run;
	uint8_t i;
} XDATA adj;

/**
 * vga_adj_total() - clocks of a line at which the picture is as wide as it should be
 * @h_total: clocks of the line now
 * @width: pixels of the picture
 * @seen: its width now, in clocks, not 0
 *
 * Context: main.
 * Return: an even number: no source counts its line in odd ones.
 */
uint16_t vga_adj_total(uint16_t h_total, uint16_t width, uint16_t seen) BANKED
{
	adj.l = (uint32_t)h_total * width + seen;
	adj.l /= seen;
	return (uint16_t)adj.l & (uint16_t)~1u;
}

/**
 * vga_adj_place() - where the window has to start for the picture seen
 * @start: its start now
 * @size: its size
 * @first: first lit clock or line
 * @last: last one
 *
 * A picture as large as the window, or larger, starts where it is lit. A smaller one has dark
 * edges that nobody can see: the window moves only as far as it cuts something off.
 * Context: main.
 * Return: the start.
 */
uint16_t vga_adj_place(uint16_t start, uint16_t size, uint16_t first, uint16_t last) BANKED
{
	if (last - first + 1u >= size || first < start)
		return first;
	if (last - start >= size)
		return last - size + 1u;
	return start;
}

/**
 * vga_adj_phase() - the best sampling phase
 * @sums: sharpness at every phase, VGA_ADJ_PHASES of them, VGA_ADJ_STEP apart
 *
 * The step between two pixels takes a part of the clock; everywhere else the picture is equally
 * sharp. The middle of that part is the furthest from the step. The phases are a circle.
 * Context: main.
 * Return: the phase, 0 ... 63.
 */
uint8_t vga_adj_phase(const uint8_t XDATA *sums) BANKED
{
	adj.limit = 0u;
	for (adj.i = 0u; adj.i < VGA_ADJ_PHASES; adj.i++)
		if (sums[adj.i] > adj.limit)
			adj.limit = sums[adj.i];
	adj.limit -= adj.limit >> GOOD_SHIFT;
	adj.at = 0u;
	adj.len = 0u;
	adj.run = 0u;
	adj.from = 0u;
	/* twice round: a run over the end is found whole */
	for (adj.i = 0u; adj.i < VGA_ADJ_PHASES << 1; adj.i++) {
		if (sums[adj.i % VGA_ADJ_PHASES] < adj.limit) {
			adj.run = 0u;
			continue;
		}
		if (adj.run == 0u)
			adj.from = adj.i;
		if (adj.run < VGA_ADJ_PHASES)
			adj.run++;
		if (adj.run > adj.len) {
			adj.len = adj.run;
			adj.at = adj.from;
		}
	}
	/* the middle, in single phases */
	return (uint8_t)((adj.at * VGA_ADJ_STEP + adj.len - 1u) % (VGA_ADJ_PHASES * VGA_ADJ_STEP));
}

/**
 * vga_adj_gain() - the gain code that makes white VGA_ADJ_WHITE
 * @code: the code now
 * @white: the brightest value it gives
 *
 * Context: main.
 * Return: the code; a smaller one is a larger gain.
 */
uint8_t vga_adj_gain(uint8_t code, uint8_t white) BANKED
{
	uint16_t n = (uint16_t)code + GAIN_BASE;

	adj.l = (uint32_t)n * white + (VGA_ADJ_WHITE >> 1);
	adj.l /= VGA_ADJ_WHITE;
	n = (uint16_t)adj.l;
	if (n > GAIN_LAST)
		return U8_MAX;
	return n < GAIN_BASE ? 0u : (uint8_t)(n - GAIN_BASE);
}
