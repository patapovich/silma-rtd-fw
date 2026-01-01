// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * CDR / EQ learning math (design:cdr-learning): score of a grid point and the pick. Score = PHY
 * errors per second over the data lanes + LEARN_W_BED x MAC bit errors per second
 * + LEARN_W_PROXY x proxy fraction + LEARN_W_ANOM per lock anomaly (the sweep-plan scoring plus the
 * MAC term). Pick = good points (score <= max(LEARN_GOOD_FACTOR x best, LEARN_FLOOR)), their
 * 4-connected regions, the largest region's point nearest its centre: a point inside the good
 * area, not the single best one at its edge. Ties go to the point nearest the default (the band
 * row value), then to the lower index, so the reference model gives the same answer.
 */
#include "lib/cdr_learn.h"
#include "lib/xcopy.h"

/* region label of a point outside the good set; labels of regions count from 1 */
#define LEARN_NOT_GOOD 0u
/* label of a good point no region has taken yet (type maximum, above every region label)
 */
#define LEARN_UNSEEN UINT8_MAX

/*
 * Scratch of the 32-bit sums. On the 8051 a 32-bit local of a longer calculation is spilled to
 * internal RAM, which the DEBUG+LAB image has no byte of left; a static XDATA member is worked on
 * in place and costs no spill byte (same pattern as lib/disp_plan.c; link of the LAB
 * image, "Could not get 4 consecutive bytes in internal RAM for area OSEG", 2026-12-11).
 * Nothing is kept between calls.
 */
static struct {
	/* learn_score(): copy of the window, so its pointer stays out of the registers */
	struct learn_window w;
	uint32_t sum;  /* learn_score(): the running score */
	uint32_t term; /* learn_score(): the term being added */
	uint16_t src;  /* learn_cache_index(): the key looked for */
	uint8_t row;   /* learn_cache_index(): the key looked for */
	uint8_t sr;    /* learn_centre(): sum of the region's rows */
	uint8_t sc;    /* learn_centre(): sum of the region's columns */
	uint8_t k;     /* learn_centre(): tie-break distance of the cell */
	uint8_t key;   /* learn_centre(): centre distance of the pick */
	uint8_t pick;  /* learn_centre(): the cell picked so far */
} XDATA lm;

/* the row and the column of a grid cell */
#define CELL_ROW(c) ((uint8_t)((c) / LEARN_GRID_SIDE))
#define CELL_COL(c) ((uint8_t)((c) % LEARN_GRID_SIDE))

static uint8_t learn_absdiff(uint8_t a, uint8_t b)
{
	return a > b ? (uint8_t)(a - b) : (uint8_t)(b - a);
}

/* grid steps between two cells (4-connected distance) */
static uint8_t learn_dist(uint8_t a, uint8_t b)
{
	return learn_absdiff(CELL_ROW(a), CELL_ROW(b)) + learn_absdiff(CELL_COL(a), CELL_COL(b));
}

/**
 * learn_score() - score of one grid point from the counts of its window
 * @w: the counts and the window length
 *
 * Lower is better; 0 = no error of any kind. A window of 0 ms scores LEARN_SCORE_MAX (not
 * measured). The sum saturates at LEARN_SCORE_MAX.
 *
 * Context: main only; not reentrant (the scratch lm and the 8051 locals are static).
 * Return: the score.
 */
uint16_t learn_score(const struct learn_window XDATA *w)
{
	if (w->window_ms == 0u)
		return LEARN_SCORE_MAX;
	XDATA_COPY(lm.w, *w);
	lm.sum = lm.w.phy_errors;
	lm.sum *= LEARN_MS_PER_S;
	lm.sum /= lm.w.window_ms;
	lm.term = lm.w.bed_errors;
	lm.term *= LEARN_W_BED * LEARN_MS_PER_S;
	lm.term /= lm.w.window_ms;
	lm.sum += lm.term;
	if (lm.w.polls != 0u) {
		lm.term = lm.w.proxy;
		lm.term *= LEARN_W_PROXY;
		lm.term /= lm.w.polls;
		lm.sum += lm.term;
	}
	lm.term = lm.w.anomalies;
	lm.term *= LEARN_W_ANOM;
	lm.sum += lm.term;
	if (lm.sum > LEARN_SCORE_MAX)
		return LEARN_SCORE_MAX;
	return (uint16_t)lm.sum;
}

/* mark the good cells LEARN_UNSEEN, the others LEARN_NOT_GOOD */
static void learn_good(const uint16_t XDATA *score, uint8_t XDATA *label)
{
	uint16_t limit = LEARN_SCORE_MAX;
	uint8_t c;

	for (c = 0u; c < LEARN_CELLS; c++)
		if (score[c] < limit)
			limit = score[c];
	/* 16-bit on purpose (no 32-bit spill): a product past LEARN_SCORE_MAX takes every score */
	if (limit > LEARN_SCORE_MAX / LEARN_GOOD_FACTOR)
		limit = LEARN_SCORE_MAX;
	else
		limit *= LEARN_GOOD_FACTOR;
	if (limit < LEARN_FLOOR)
		limit = LEARN_FLOOR;
	for (c = 0u; c < LEARN_CELLS; c++) {
		label[c] = LEARN_NOT_GOOD;
		if (score[c] <= limit)
			label[c] = LEARN_UNSEEN;
	}
}

/* @c joins region @n when it is good and unseen: pushed on @stack at @sp; the new depth */
static uint8_t learn_take(uint8_t XDATA *label, uint8_t XDATA *stack, uint8_t sp, uint8_t c,
			  uint8_t n)
{
	if (label[c] != LEARN_UNSEEN)
		return sp;
	label[c] = n;
	stack[sp] = c;
	return sp + 1u;
}

/* give the region of @seed the label @n (flood fill over the 4 neighbours); its size */
static uint8_t learn_fill(uint8_t XDATA *label, uint8_t seed, uint8_t n)
{
	uint8_t XDATA stack[LEARN_CELLS];
	uint8_t sp;
	uint8_t size = 0u;
	uint8_t c;

	sp = learn_take(label, stack, 0u, seed, n);
	while (sp != 0u) {
		c = stack[--sp];
		size++;
		if (c >= LEARN_GRID_SIDE)
			sp = learn_take(label, stack, sp, c - LEARN_GRID_SIDE, n);
		if (c + LEARN_GRID_SIDE < LEARN_CELLS)
			sp = learn_take(label, stack, sp, c + LEARN_GRID_SIDE, n);
		if (CELL_COL(c) != 0u)
			sp = learn_take(label, stack, sp, c - 1u, n);
		if (CELL_COL(c) + 1u < LEARN_GRID_SIDE)
			sp = learn_take(label, stack, sp, c + 1u, n);
	}
	return size;
}

/*
 * distance of cell @c from the centre of the region in lm.sr / lm.sc, scaled by the region @size;
 * a leaf without calls, so the 8051 build needs no spill byte for the sum of the two terms
 */
static uint8_t learn_cdist(uint8_t c, uint8_t size)
{
	uint8_t r = (uint8_t)(CELL_ROW(c) * size);
	uint8_t k = (uint8_t)(CELL_COL(c) * size);

	r = r > lm.sr ? r - lm.sr : lm.sr - r;
	k = k > lm.sc ? k - lm.sc : lm.sc - k;
	return r + k;
}

/* the cell of region @n nearest its centre (ties: nearest @def, then the lower index) */
static uint8_t learn_centre(const uint8_t XDATA *label, uint8_t n, uint8_t size, uint8_t def)
{
	uint8_t c;
	uint8_t k;

	lm.pick = LEARN_CELLS;
	lm.sr = 0u;
	lm.sc = 0u;
	for (c = 0u; c < LEARN_CELLS; c++) {
		if (label[c] != n)
			continue;
		lm.sr += CELL_ROW(c);
		lm.sc += CELL_COL(c);
	}
	/* centre distance scaled by the region size: integer, same order as the true centre */
	for (c = 0u; c < LEARN_CELLS; c++) {
		if (label[c] != n)
			continue;
		k = learn_cdist(c, size);
		if (lm.pick == LEARN_CELLS || k < lm.key) {
			lm.pick = c;
			lm.key = k;
			continue;
		}
		if (k != lm.key)
			continue;
		lm.k = learn_dist(c, def); /* in XDATA: no spill byte across the second call */
		if (lm.k < learn_dist(lm.pick, def))
			lm.pick = c;
	}
	return lm.pick;
}

/**
 * learn_pick() - the grid point to keep after a search
 * @score: LEARN_CELLS scores, row-major; LEARN_SCORE_MAX = not measured
 * @def: cell of the default (band-row) values, the tie-break anchor
 *
 * Context: main only; not reentrant (the scratch lm and the 8051 locals are static).
 * Return: the picked cell index (0 .. LEARN_CELLS - 1).
 */
uint8_t learn_pick(const uint16_t XDATA *score, uint8_t def)
{
	uint8_t XDATA label[LEARN_CELLS];
	uint8_t XDATA size[LEARN_CELLS + 1u];
	uint8_t regions = 0u;
	uint8_t top = 0u;
	uint8_t pick = LEARN_CELLS;
	uint8_t c;
	uint8_t n;

	learn_good(score, label);
	for (c = 0u; c < LEARN_CELLS; c++) {
		if (label[c] != LEARN_UNSEEN)
			continue;
		regions++;
		size[regions] = learn_fill(label, c, regions);
		if (size[regions] > top)
			top = size[regions];
	}
	for (n = 1u; n <= regions; n++) {
		if (size[n] != top)
			continue;
		c = learn_centre(label, n, top, def);
		if (pick == LEARN_CELLS || learn_dist(c, def) < learn_dist(pick, def) ||
		    (learn_dist(c, def) == learn_dist(pick, def) && c < pick))
			pick = c;
	}
	return pick;
}

/* saturation value of the 8-bit LRU age (type maximum) */
#define LEARN_AGE_MAX UINT8_MAX

/**
 * learn_cache_clear() - empty the cache
 * @c: the cache
 *
 * Context: main only; not reentrant (the scratch lm and the 8051 locals are static).
 */
void learn_cache_clear(struct learn_cache XDATA *c)
{
	uint8_t i;

	for (i = 0u; i < LEARN_CACHE_ENTRIES; i++)
		c->e[i].used = false;
}

/* mark entry i as the most recently used one: every other used entry grows one older */
static void learn_cache_touch(struct learn_cache XDATA *c, uint8_t i)
{
	uint8_t j;

	for (j = 0u; j < LEARN_CACHE_ENTRIES; j++) {
		if (c->e[j].used && c->e[j].age != LEARN_AGE_MAX)
			c->e[j].age++;
	}
	c->e[i].age = 0u;
}

/* the entry of a key, or LEARN_CACHE_NONE (a leaf: its temporaries share the overlay RAM) */
static uint8_t learn_cache_index(const struct learn_cache XDATA *c, uint16_t src, uint8_t row)
{
	const struct learn_entry XDATA *e = c->e;
	uint8_t i;

	lm.src = src;
	lm.row = row;
	for (i = 0u; i < LEARN_CACHE_ENTRIES; i++, e++) {
		if (e->used && e->src == lm.src && e->row == lm.row)
			return i;
	}
	return LEARN_CACHE_NONE;
}

/**
 * learn_cache_find() - look a key up and mark its entry used
 * @c: the cache
 * @src: source id
 * @row: band row with its CDR-path bit
 *
 * Context: main only; not reentrant (the scratch lm and the 8051 locals are static).
 * Return: the entry index, or LEARN_CACHE_NONE when the key is not cached.
 */
uint8_t learn_cache_find(struct learn_cache XDATA *c, uint16_t src, uint8_t row)
{
	uint8_t i = learn_cache_index(c, src, row);

	if (i != LEARN_CACHE_NONE)
		learn_cache_touch(c, i);
	return i;
}

/* the entry a new key takes: the first free one, else the least recently used */
static uint8_t learn_cache_slot(const struct learn_cache XDATA *c)
{
	uint8_t i;
	uint8_t pick = 0u;

	for (i = 0u; i < LEARN_CACHE_ENTRIES; i++) {
		if (!c->e[i].used)
			return i;
		if (c->e[i].age > c->e[pick].age)
			pick = i;
	}
	return pick;
}

/**
 * learn_cache_put() - keep the picked cell of a key (design:cdr-learning: LRU over the RAM entries)
 * @c: the cache
 * @src: source id
 * @row: band row with its CDR-path bit
 * @cell: picked grid cell
 *
 * A new entry starts without re-tunes; a put over a cached key keeps its re-tune count, so
 * the drop span of learn_cache_retune() runs across the searches of that key (design:cdr-learning).
 *
 * Context: main only; not reentrant (the scratch lm and the 8051 locals are static).
 * Return: the entry index.
 */
uint8_t learn_cache_put(struct learn_cache XDATA *c, uint16_t src, uint8_t row, uint8_t cell)
{
	uint8_t i = learn_cache_index(c, src, row);

	if (i == LEARN_CACHE_NONE) {
		i = learn_cache_slot(c);
		c->e[i].src = src;
		c->e[i].row = row;
		c->e[i].retunes = 0u;
		c->e[i].used = true;
	}
	c->e[i].cell = cell;
	learn_cache_touch(c, i);
	return i;
}

/**
 * learn_cache_retune() - count a level-2 re-tune of a cached entry
 * @c: the cache
 * @i: entry index from learn_cache_find() / learn_cache_put()
 * @now_s: monitor seconds (wrapping 16-bit clock)
 *
 * design:cdr-learning: an entry is dropped after LEARN_DROP_RETUNES level-2 re-tunes within
 * LEARN_DROP_SPAN_S, counted from the first re-tune of the span.
 *
 * Context: main only; not reentrant (the scratch lm and the 8051 locals are static).
 * Return: true when the entry was dropped.
 */
bool learn_cache_retune(struct learn_cache XDATA *c, uint8_t i, uint16_t now_s)
{
	struct learn_entry XDATA *e = &c->e[i];

	if (i >= LEARN_CACHE_ENTRIES || !e->used)
		return false;
	if (e->retunes == 0u || (uint16_t)(now_s - e->t_first) > LEARN_DROP_SPAN_S) {
		e->retunes = 0u;
		e->t_first = now_s;
	}
	e->retunes++;
	if (e->retunes < LEARN_DROP_RETUNES)
		return false;
	e->used = false;
	return true;
}

STATIC_ASSERT(LEARN_SCORE_MAX == UINT16_MAX, "LEARN_SCORE_BITS is the width of the uint16_t score");

/**
 * learn_score_bits() - bit length of a score, the log2 form of the HR2 learning export
 * @score: score of learn_score()
 *
 * design:cdr-learning HR2 export (spec/video/hr2.tsv learn_score, score_map): 0 for 0, else the
 * number of the highest set bit plus one (1 -> 1, 2..3 -> 2, ..., LEARN_SCORE_MAX ->
 * LEARN_SCORE_BITS).
 *
 * Context: any (pure).
 * Return: 0..LEARN_SCORE_BITS.
 */
uint8_t learn_score_bits(uint16_t score)
{
	uint8_t n = 0u;

	while (score) {
		score >>= 1;
		n++;
	}
	return n;
}

/**
 * learn_cache_count() - entries in use (HR2 cache_entries)
 * @c: the cache
 *
 * Context: main only; not reentrant (the scratch lm and the 8051 locals are static).
 * Return: 0 .. LEARN_CACHE_ENTRIES.
 */
uint8_t learn_cache_count(const struct learn_cache XDATA *c)
{
	uint8_t i;
	uint8_t n = 0u;

	for (i = 0u; i < LEARN_CACHE_ENTRIES; i++) {
		if (c->e[i].used)
			n++;
	}
	return n;
}
