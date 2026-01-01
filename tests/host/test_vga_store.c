// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/vga_store: what goes in comes out for the whole range of every field, the last
 * used modes stay and the oldest one goes, a line rate measured one step off is the same mode, and
 * an empty store, erased or never written, knows none.
 */
#include <stdlib.h>
#include <string.h>

#include "lib/vga_store.h"
#include "tests/host/expect.h"

static struct vga_meas m;
static struct vga_tune t;

static void mode(unsigned int hf, unsigned int lines, unsigned int polarity)
{
	m.hf = (uint16_t)hf;
	m.lines = (uint16_t)lines;
	m.polarity = (uint8_t)polarity;
}

static void put(unsigned int total, unsigned int h, unsigned int v, unsigned int phase)
{
	t.h_total = (uint16_t)total;
	t.h_start = (uint16_t)h;
	t.v_start = (uint8_t)v;
	t.phase = (uint8_t)phase;
	vga_store_put(&m, &t);
	memset(&t, 0, sizeof(t));
}

static bool has(unsigned int total, unsigned int h, unsigned int v, unsigned int phase)
{
	return vga_store_find(&m, &t) == 1u && t.h_total == total && t.h_start == h &&
	       t.v_start == v && t.phase == phase;
}

static void test_fields(void)
{
	unsigned int i;

	srand(585);
	for (i = 0u; i < 20000u; i++) {
		unsigned int total = (unsigned int)rand() % 4096u, h = (unsigned int)rand() % 4096u;
		unsigned int v = (unsigned int)rand() % 256u, p = (unsigned int)rand() % 64u;

		mode(130u + (unsigned int)rand() % 1000u, 200u + (unsigned int)rand() % 2000u,
		     (unsigned int)rand() % 4u);
		put(total, h, v, p);
		EXPECT(has(total, h, v, p), "%u lines %u: %u %u %u %u", m.hf, m.lines, t.h_total,
		       t.h_start, t.v_start, t.phase);
	}
}

static void test_order(void)
{
	unsigned int i;
	uint8_t gen;

	EXPECT(vga_store_clear() == 1u && vga_store_clear() == 0u, "something was, then nothing");
	mode(484u, 806u, 0u);
	EXPECT(vga_store_find(&m, &t) == 0u, "an erased store knows none");
	for (i = 0u; i < VGA_STORE_MODES; i++) {
		mode(300u + 10u * i, 500u + i, 0u);
		put(1000u + i, 100u, 30u, i);
	}
	/* the first one is used again: the second one is the oldest now */
	mode(300u, 500u, 0u);
	EXPECT(has(1000u, 100u, 30u, 0u), "all of them are there");
	mode(700u, 900u, 3u);
	put(2000u, 200u, 40u, 63u);
	EXPECT(has(2000u, 200u, 40u, 63u), "the new one");
	mode(300u, 500u, 0u);
	EXPECT(has(1000u, 100u, 30u, 0u), "the used one stays");
	mode(310u, 501u, 0u);
	EXPECT(vga_store_find(&m, &t) == 0u, "the oldest one went");
	/* a mode again: its one place, not a second one */
	gen = vga_store_gen;
	mode(320u, 502u, 0u);
	put(1111u, 1u, 2u, 3u);
	put(1112u, 1u, 2u, 3u);
	EXPECT(vga_store_gen != gen, "a change is told");
	mode(370u, 507u, 0u);
	EXPECT(has(1007u, 100u, 30u, 7u), "none was pushed out by it");
}

static void test_key(void)
{
	(void)vga_store_clear();
	mode(484u, 806u, 2u);
	put(1344u, 296u, 35u, 9u);
	mode(485u, 806u, 2u);
	EXPECT(has(1344u, 296u, 35u, 9u), "a step of the line rate off");
	mode(482u, 806u, 2u);
	EXPECT(has(1344u, 296u, 35u, 9u), "two");
	mode(487u, 806u, 2u);
	EXPECT(vga_store_find(&m, &t) == 0u, "three is another mode");
	mode(484u, 806u, 1u);
	EXPECT(vga_store_find(&m, &t) == 0u, "other signs");
	mode(484u, 807u, 2u);
	EXPECT(vga_store_find(&m, &t) == 0u, "other lines");
	memset(&vga_store, 0, sizeof(vga_store));
	EXPECT(vga_store_find(&m, &t) == 0u && vga_store_clear() == 0u, "never written: empty");
}

int main(void)
{
	test_fields();
	test_order();
	test_key();
	return expect_summary("vga_store");
}
