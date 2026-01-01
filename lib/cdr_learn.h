/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * CDR / EQ learning math (design:cdr-learning): the score of one grid point from the counts of its
 * window and the pick over the scored grid (centre of the largest good region). Pure integer math,
 * no state, no hardware; host-tested against the reference of tools/gen_learn_vectors.py.
 */
#ifndef SILMA_LIB_CDR_LEARN_H
#define SILMA_LIB_CDR_LEARN_H

#include <limits.h> /* CHAR_BIT */
#include "port/compiler.h"
#include "lib/records.h" /* bool */
#include "lib/learn_limits.h"

/* cells of the square learning grid, row-major (index = row x side + column) */
#define LEARN_CELLS (LEARN_GRID_SIDE * LEARN_GRID_SIDE)

/* type maximum of the 16-bit score; also the mark of a cell that was not measured */
#define LEARN_SCORE_MAX UINT16_MAX

/* bit width of the 16-bit score, the largest learn_score_bits result */
#define LEARN_SCORE_BITS (sizeof(uint16_t) * CHAR_BIT)

/* counts of one score window of one grid point */
struct learn_window {
	uint16_t window_ms;  /* length of the window */
	uint16_t phy_errors; /* PHY lane count sum (saturated): LAB C5 3C export, not scored */
	uint8_t bed_errors;  /* MAC bit errors, sum of the window's samples */
	uint8_t proxy;       /* proxy samples that read set */
	uint8_t polls;       /* proxy samples taken */
	uint8_t anomalies;   /* lock anomalies seen */
};

uint16_t learn_score(const struct learn_window XDATA *w);
uint8_t learn_pick(const uint16_t XDATA *score, uint8_t def);
uint8_t learn_score_bits(uint16_t score);

/* cache index that marks "no entry" (one past the last entry) */
#define LEARN_CACHE_NONE LEARN_CACHE_ENTRIES

/* one learned entry: key (source id, band row with its CDR path; design:cdr-learning) + cell */
struct learn_entry {
	uint16_t src; /* source id (AVI / SPD bytes and measured timing hashed by the caller) */
	uint8_t row; /* band row; the caller may mark the CDR path in a high bit (whole-byte key) */
	uint8_t cell;     /* picked grid cell */
	uint8_t age;      /* uses of other entries since this one was used (LRU, saturating) */
	uint8_t retunes;  /* level-2 re-tunes since t_first_s */
	uint16_t t_first; /* monitor second of the first re-tune of the current drop span */
	bool used;        /* the entry holds a learned cell */
};

/* the RAM cache of design:cdr-learning (the settings sector comes in M3) */
struct learn_cache {
	struct learn_entry e[LEARN_CACHE_ENTRIES];
};

void learn_cache_clear(struct learn_cache XDATA *c);
uint8_t learn_cache_find(struct learn_cache XDATA *c, uint16_t src, uint8_t row);
uint8_t learn_cache_put(struct learn_cache XDATA *c, uint16_t src, uint8_t row, uint8_t cell);
bool learn_cache_retune(struct learn_cache XDATA *c, uint8_t i, uint16_t now_s);
uint8_t learn_cache_count(const struct learn_cache XDATA *c);

#endif /* SILMA_LIB_CDR_LEARN_H */
