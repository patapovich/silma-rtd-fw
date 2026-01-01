// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the peek allowlist check of the INT1 handler (kernel/int1_peek.h, BL-157): the
 * check with its last-hit entry tried first accepts and refuses exactly the ranges a full scan of
 * the table accepts, for every entry boundary, burst length, address step, gate set and last hit,
 * and over a long random command sequence. The handler's scratch statics are plain variables here;
 * the table is a synthetic one with adjacent, overlapping, nested and gated entries and the
 * 0000 / FFFF ends (dbg_tables.h is generated per build).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "port/compiler.h"
#include "tests/host/expect.h"

#define BURST_E_PARAM   0xE1u /* kernel/isr_exint1.c */
#define BURST_E_REFUSED 0xE3u
#define BURST_MAX       13u
#define GATE_SETS       16u /* GA 0x01, TX 0x02, DCLK 0x04, TC 0x08 (DEBUG DP) */

#define PEEK_ENTRY_SIZE 5u
#define PEEK_ENTRIES    10u
#define PEEK_FIRST_HI   0u /* the entry byte offsets dbg_tables.h gives */
#define PEEK_FIRST_LO   1u
#define PEEK_LAST_HI    2u
#define PEEK_LAST_LO    3u
#define PEEK_GATES      4u
/* test vector: one entry per row, laid out by hand */
/* clang-format off */
const uint8_t peek_tab[PEEK_ENTRIES * PEEK_ENTRY_SIZE] = {
	0x00u, 0x00u, 0x00u, 0x0Fu, 0x00u, /* 0000-000F at the bottom end */
	0x10u, 0x00u, 0x10u, 0x1Fu, 0x00u, /* 1000-101F */
	0x10u, 0x20u, 0x10u, 0x3Fu, 0x00u, /* 1020-103F adjacent: a range over both refused */
	0x20u, 0x00u, 0x20u, 0xFFu, 0x01u, /* 2000-20FF GA */
	0x20u, 0x80u, 0x21u, 0x7Fu, 0x02u, /* 2080-217F TX, overlaps the GA entry */
	0x30u, 0x00u, 0x30u, 0x00u, 0x07u, /* 3000 one byte, every gate */
	0xD7u, 0x00u, 0xDFu, 0xFFu, 0x00u, /* D700-DFFF the status RAM row */
	0xD8u, 0x00u, 0xD8u, 0x3Fu, 0x04u, /* D800-D83F nested, DCLK */
	0xFFu, 0xF0u, 0xFFu, 0xFFu, 0x00u, /* FFF0-FFFF at the top end */
	0x66u, 0x10u, 0x66u, 0x25u, 0x08u, /* 6610-6625 TC (DEBUG DP), after the top end */
};

/* clang-format on */

/* the handler's scratch (kernel/isr_exint1.c): not static, the check is a plain C99 inline */
uint16_t s_a;
uint16_t s_e;
uint8_t s_n;
uint8_t s_inc;
uint8_t s_err;
uint8_t s_g;
uint8_t s_j;
const uint8_t *s_p;
const uint8_t *s_hit;

#include "tests/host/int1_peek_host.h"
#include "kernel/int1_peek.h"

static uint16_t first_of(uint8_t k)
{
	return U16(peek_tab[k * PEEK_ENTRY_SIZE + PEEK_FIRST_HI],
		   peek_tab[k * PEEK_ENTRY_SIZE + PEEK_FIRST_LO]);
}

static uint16_t last_of(uint8_t k)
{
	return U16(peek_tab[k * PEEK_ENTRY_SIZE + PEEK_LAST_HI],
		   peek_tab[k * PEEK_ENTRY_SIZE + PEEK_LAST_LO]);
}

/* the reference: a full scan, written apart from the check under test */
static bool full_scan(uint16_t a, uint8_t n, uint8_t inc, uint8_t g)
{
	uint32_t e = inc ? (uint32_t)a + n - 1u : a;
	uint8_t k;

	if (e > U16_MAX)
		return false;
	for (k = 0u; k < PEEK_ENTRIES; k++)
		if (a >= first_of(k) && e <= last_of(k) &&
		    (peek_tab[k * PEEK_ENTRY_SIZE + PEEK_GATES] & (uint8_t)~g) == 0u)
			return true;
	return false;
}

/* hit = the entry index of the last hit, PEEK_ENTRIES for none; runs the check, true = accepted */
static bool check(uint16_t a, uint8_t n, uint8_t inc, uint8_t g, uint8_t hit)
{
	s_a = a;
	s_n = n;
	s_inc = inc;
	s_g = g;
	s_err = 0u;
	s_hit = hit < PEEK_ENTRIES ? &peek_tab[hit * PEEK_ENTRY_SIZE] : 0;
	int1_peek_check();
	return s_err == 0u;
}

/* s_hit is 0 or the start of an entry (after an accept the caller checks it holds the range) */
static bool hit_valid(void)
{
	uint8_t k;

	if (s_hit == 0)
		return true;
	for (k = 0u; k < PEEK_ENTRIES; k++)
		if (s_hit == &peek_tab[k * PEEK_ENTRY_SIZE])
			return true;
	return false;
}

/* one case against the full scan; an accept leaves a hit that holds the range */
static void one_case(uint16_t a, uint8_t n, uint8_t inc, uint8_t g, uint8_t hit)
{
	bool ok = check(a, n, inc, g, hit);

	EXPECT(ok == full_scan(a, n, inc, g), "%04X n %u inc %u gates %u hit %u: %s", a, n, inc, g,
	       hit, ok ? "accepted" : "refused");
	EXPECT(hit_valid(), "hit pointer stays an entry");
	if (ok)
		EXPECT(s_hit != 0 && PEEK_IN_ENTRY(s_hit), "the hit entry holds the range");
}

/* every entry boundary +-1, burst lengths, steps, gate sets and last hits */
static void test_boundaries(void)
{
	static const uint8_t lens[] = { 1u, 2u, 3u, 16u, BURST_MAX };
	uint16_t edge[4];
	uint8_t k, b, li, inc, g, hit;
	uint16_t a;
	unsigned int cases = 0u;

	for (k = 0u; k < PEEK_ENTRIES; k++) {
		edge[0] = first_of(k);
		edge[1] = last_of(k);
		edge[2] = (uint16_t)(first_of(k) - BURST_MAX);
		edge[3] = (uint16_t)(last_of(k) - BURST_MAX);
		for (b = 0u; b < 4u; b++)
			for (a = edge[b] - 2u; a != (uint16_t)(edge[b] + BURST_MAX + 3u); a++)
				for (li = 0u; li < sizeof(lens); li++)
					for (inc = 0u; inc <= 1u; inc++)
						for (g = 0u; g < GATE_SETS; g++)
							for (hit = 0u; hit <= PEEK_ENTRIES; hit++) {
								one_case(a, lens[li], inc, g, hit);
								cases++;
							}
	}
	printf("boundaries: %u cases\n", cases);
}

/* the fast path: the same range again takes the hit entry only (the scan index is not touched) */
static void test_fast_path(void)
{
	EXPECT(check(0xD700u, BURST_MAX, 1u, 0u, PEEK_ENTRIES), "status RAM by the scan");
	EXPECT(s_hit == &peek_tab[6u * PEEK_ENTRY_SIZE], "hit = the status RAM entry");
	s_j = 0xAAu;
	s_err = 0u;
	s_a = 0xD70Du;
	int1_peek_check();
	EXPECT(s_err == 0u && s_j == 0u, "next block by the hit entry at try 0, no scan");
	/* a gate that closed since the hit: the nested DCLK entry misses, the scan takes the row */
	EXPECT(check(0xD800u, 1u, 0u, 0x04u, PEEK_ENTRIES), "D800 by DCLK");
	EXPECT(check(0xD800u, 2u, 1u, 0x00u, 7u), "DCLK closed: D800 by the scan");
	EXPECT(s_hit == &peek_tab[6u * PEEK_ENTRY_SIZE], "hit moves to the status RAM entry");
	EXPECT(!check(0x2000u, 1u, 0u, 0x00u, 3u), "GA closed: refused with the GA entry as hit");
	EXPECT(s_hit == &peek_tab[3u * PEEK_ENTRY_SIZE], "a refusal keeps the hit");
	/* an earlier error is kept and nothing is checked */
	s_hit = 0;
	s_err = BURST_E_PARAM;
	s_a = 0xD700u;
	s_n = 1u;
	s_inc = 0u;
	int1_peek_check();
	EXPECT(s_err == BURST_E_PARAM && s_hit == 0, "parameter error kept");
	/* a range past FFFF never */
	EXPECT(!check(0xFFFEu, 3u, 1u, 0x07u, 8u), "wrap past FFFF refused");
	EXPECT(check(0xFFFDu, 3u, 1u, 0x07u, 8u), "FFFD-FFFF taken");
}

/*
 * a long random sequence with the hit carried over between commands, as on the target; n is 1..13
 * (the parse refuses 0 before the check)
 */
static void test_sequence(void)
{
	uint32_t x = 0x1F2E3D4Cu;
	uint32_t i;
	uint16_t a;
	uint8_t n, inc, g;
	bool want;
	bool took;

	s_hit = 0;
	for (i = 0u; i < 200000u; i++) {
		x = x * 1103515245u + 12345u;
		/* most addresses near an entry: pick an entry, then an offset around it */
		a = (uint16_t)(first_of((uint8_t)((x >> 8) % PEEK_ENTRIES)) +
			       (uint16_t)((x >> 16) % 0x120u) - 0x10u);
		n = (uint8_t)(1u + (x >> 4) % BURST_MAX);
		inc = (uint8_t)((x >> 28) & 1u);
		g = (uint8_t)((x >> 24) & 0x0Fu);
		want = full_scan(a, n, inc, g);
		s_a = a;
		s_n = n;
		s_inc = inc;
		s_g = g;
		s_err = 0u;
		int1_peek_check();
		took = s_err == 0u;
		if (want != took || !hit_valid()) {
			EXPECT(false, "step %u: %04X n %u inc %u gates %u", (unsigned int)i, a, n,
			       inc, g);
			break;
		}
	}
}

int main(void)
{
	test_boundaries();
	test_fast_path();
	test_sequence();
	return expect_summary("int1_peek");
}
