/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The delay to take from a sweep over a delay line (frame memory, ip/mem/frame_mem.h): each step of
 * the sweep is good or bad, the good ones make windows, and each kind of delay line has a rule of
 * its own for the place in its window. Pure, main context only; the callers are in its bank.
 */
#ifndef SILMA_LIB_PHASE_WINDOW_H
#define SILMA_LIB_PHASE_WINDOW_H

#include "port/compiler.h"

#define PHASE_NONE 0xFFu /* no window open; a sweep ends below this step */

/**
 * struct phase_window - what a sweep has shown so far
 * @from: first step of the window that is open, PHASE_NONE: none is
 * @lo: first step of the widest window that has ended
 * @len: its steps, 0: no window has ended
 * @first_lo: first step of the first window
 * @first_end: step behind it, 0: it has not ended
 * @zero: 1: a delay of 0 is good
 */
struct phase_window {
	uint8_t from;
	uint8_t lo;
	uint8_t len;
	uint8_t first_lo;
	uint8_t first_end;
	uint8_t zero;
};

extern struct phase_window XDATA phase_window;

void phase_window_start(void);
void phase_window_add(uint8_t at, uint8_t good);
uint8_t phase_window_clock(uint8_t end);
uint8_t phase_window_write(uint8_t half);
uint8_t phase_window_gate(uint8_t end);
uint8_t phase_window_read(uint8_t half);

#endif /* SILMA_LIB_PHASE_WINDOW_H */
