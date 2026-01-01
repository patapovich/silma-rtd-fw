// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/cdr_learn against the reference score and pick model: vectors of
 * tests/host/learn_vectors.h (tools/gen_learn_vectors.py). Bit-exact on the score and the cell.
 */
#include <stdio.h>
#include <string.h>

#include "lib/cdr_learn.h"
#include "tests/host/expect.h"

struct learn_score_vector {
	unsigned int ms, phy, bed, proxy, polls, anom, expect;
};

struct learn_pick_vector {
	unsigned int score[LEARN_CELLS];
	unsigned int def, expect;
};

#include "tests/host/learn_vectors.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static void check_scores(void)
{
	const struct learn_score_vector *v;
	struct learn_window w;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(learn_score_vectors); i++) {
		v = &learn_score_vectors[i];
		w.window_ms = (uint16_t)v->ms;
		w.phy_errors = (uint16_t)v->phy;
		w.bed_errors = (uint8_t)v->bed;
		w.proxy = (uint8_t)v->proxy;
		w.polls = (uint8_t)v->polls;
		w.anomalies = (uint8_t)v->anom;
		EXPECT(learn_score(&w) == v->expect, "score vector %zu: %u, expected %u", i,
		       (unsigned int)learn_score(&w), v->expect);
	}
}

static void check_picks(void)
{
	const struct learn_pick_vector *v;
	uint16_t score[LEARN_CELLS];
	size_t i;
	size_t c;

	for (i = 0; i < ARRAY_SIZE(learn_pick_vectors); i++) {
		v = &learn_pick_vectors[i];
		for (c = 0; c < LEARN_CELLS; c++)
			score[c] = (uint16_t)v->score[c];
		EXPECT(learn_pick(score, (uint8_t)v->def) == v->expect,
		       "pick vector %zu: %u, expected %u", i,
		       (unsigned int)learn_pick(score, (uint8_t)v->def), v->expect);
	}
}

/* design:cdr-learning cache: LRU of LEARN_CACHE_ENTRIES, drop after LEARN_DROP_RETUNES */
static void check_cache(void)
{
	static struct learn_cache c;
	uint8_t i;
	uint8_t k;

	learn_cache_clear(&c);
	EXPECT(learn_cache_count(&c) == 0u, "empty cache counts %u", learn_cache_count(&c));
	EXPECT(learn_cache_find(&c, 1u, 2u) == LEARN_CACHE_NONE, "miss on an empty cache");
	for (k = 0u; k < LEARN_CACHE_ENTRIES; k++)
		(void)learn_cache_put(&c, (uint16_t)(100u + k), k, k);
	EXPECT(learn_cache_count(&c) == LEARN_CACHE_ENTRIES, "full cache counts %u",
	       learn_cache_count(&c));
	/* use the oldest key, so the second oldest is the LRU victim */
	i = learn_cache_find(&c, 100u, 0u);
	EXPECT(i != LEARN_CACHE_NONE && c.e[i].cell == 0u, "hit of the first key");
	(void)learn_cache_put(&c, 999u, 0x80u, 4u);
	EXPECT(learn_cache_find(&c, 101u, 1u) == LEARN_CACHE_NONE, "LRU victim gone");
	EXPECT(learn_cache_find(&c, 100u, 0u) != LEARN_CACHE_NONE, "recently used key kept");
	i = learn_cache_find(&c, 999u, 0x80u);
	EXPECT(i != LEARN_CACHE_NONE && c.e[i].cell == 4u, "new key cached");
	/* same key again: updates in place */
	EXPECT(learn_cache_put(&c, 999u, 0x80u, 5u) == i && c.e[i].cell == 5u,
	       "put of a cached key");
	/* re-tunes: two within the span drop; spaced wider than the span do not */
	EXPECT(!learn_cache_retune(&c, i, 65530u), "first re-tune keeps");
	EXPECT(!learn_cache_retune(&c, i, (uint16_t)(65530u + LEARN_DROP_SPAN_S + 1u)),
	       "late re-tune restarts");
	EXPECT(learn_cache_retune(&c, i, (uint16_t)(65530u + LEARN_DROP_SPAN_S + 2u)),
	       "second in span drops");
	EXPECT(learn_cache_find(&c, 999u, 0x80u) == LEARN_CACHE_NONE, "dropped entry gone");
	EXPECT(!learn_cache_retune(&c, i, 0u), "re-tune of a free entry");
	/* a search puts its pick over the key: the re-tune count of the span stays */
	i = learn_cache_put(&c, 999u, 0x80u, 6u);
	EXPECT(!learn_cache_retune(&c, i, 10u), "re-tune of a new key keeps");
	EXPECT(learn_cache_put(&c, 999u, 0x80u, 7u) == i && c.e[i].retunes == 1u,
	       "put over the key keeps %u re-tunes", c.e[i].retunes);
	EXPECT(learn_cache_retune(&c, i, (uint16_t)(10u + LEARN_DROP_SPAN_S)),
	       "second re-tune at the span edge drops");
	EXPECT(!learn_cache_retune(&c, LEARN_CACHE_NONE, 0u), "re-tune of no entry");
	EXPECT(learn_cache_count(&c) == LEARN_CACHE_ENTRIES - 1u, "count after LRU + drop %u",
	       learn_cache_count(&c));
}

static void check_bits(void)
{
	EXPECT(learn_score_bits(0u) == 0u, "bits of 0");
	EXPECT(learn_score_bits(1u) == 1u, "bits of 1");
	EXPECT(learn_score_bits(3u) == 2u, "bits of 3");
	EXPECT(learn_score_bits(4u) == 3u, "bits of 4");
	EXPECT(learn_score_bits(LEARN_SCORE_MAX) == 16u, "bits of the maximum");
}

int main(void)
{
	check_bits();
	check_scores();
	check_picks();
	check_cache();
	return expect_summary("cdr_learn");
}
