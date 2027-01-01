/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The display clock and timing that go with a picture at the input (spec/first.md "The display
 * side"): the whole panel shows the whole picture, a display frame lasts as long as an input frame
 * and both read their active lines in the same time, for there is no memory between them. Pure.
 */
#ifndef SILMA_FIRST_DPLAN_H
#define SILMA_FIRST_DPLAN_H

#include <stdbool.h>
#include <stdint.h>

#include "port/compiler.h"

/* the panel (hw/panels/097l1jy12a.conf) */
#define DPLAN_WIDTH   2048u
#define DPLAN_HEIGHT  1536u
#define DPLAN_H_SYNC  4u
#define DPLAN_H_START 48u
#define DPLAN_V_SYNC  2u
#define DPLAN_V_START 6u

/* the offset counts in 1 / 32768, 2^15; it has 12 bits */
#define DPLAN_OFFSET_BITS 15u
#define DPLAN_OFFSET_ONE  32768u
#define DPLAN_OFFSET_MAX  4095u

/**
 * struct first_dplan_in - the picture as measured and searched
 * @clock: count of the TMDS clock, 26.984 kHz each
 * @h_total: clocks of a line
 * @v_total: lines of a frame
 * @width: active pixels
 * @height: active lines
 * @h_start: active start after the H sync, clocks
 * @v_start: active start after the V sync, lines
 */
struct first_dplan_in {
	uint16_t clock;
	uint16_t h_total;
	uint16_t v_total;
	uint16_t width;
	uint16_t height;
	uint16_t h_start;
	uint16_t v_start;
};

/**
 * struct first_dplan - display clock, timing and delay
 * @frame: display clocks of a frame wanted, the last line is short
 * @dh: display clocks of a line
 * @dv: lines of a frame, the short one too
 * @lines: V sync delay from the input to the display, whole input lines
 * @rest: and the input clocks beyond them
 * @shift: display lines all windows lie lower, for the delay not to pass the capture start
 * @offset: display clock below the PLL, of DPLAN_OFFSET_ONE
 * @m: PLL register M, two less than the factor
 * @loop: PLL register of the loop
 * @div: the PLL divided by 2 to the power of it
 */
struct first_dplan {
	uint32_t frame;
	uint16_t dh;
	uint16_t dv;
	uint16_t lines;
	uint16_t rest;
	uint16_t shift;
	uint16_t offset;
	uint8_t m;
	uint8_t loop;
	uint8_t div;
};

/* one picture and its plan: static, 32-bit sums through a pointer take twice the code */
extern struct first_dplan_in XDATA first_dplan_in;
extern struct first_dplan XDATA first_dplan;

/**
 * first_dplan_make() - plan the display for the picture in first_dplan_in; the plan goes to
 * first_dplan, whole when true is returned
 *
 * Return: false when the panel cannot show it: more pixels than the panel's, a line rate out of
 * its range, or no plan.
 */
bool first_dplan_make(void);

/**
 * first_dplan_want() - how long the active part of a display frame has to last
 * @count: measured length of the active part of an input frame, below 2 to the power of 22
 *
 * Return: the length in the same unit.
 */
uint32_t first_dplan_want(uint32_t count);

/**
 * first_dplan_trim() - correct the offset by the measured length
 * @count: length of the active part of a display frame
 * @want: what first_dplan_want() gave
 *
 * Return: false when it is too far off or the offset has no room; the plan stays as it was.
 */
bool first_dplan_trim(uint32_t count, uint32_t want);

#endif /* SILMA_FIRST_DPLAN_H */
