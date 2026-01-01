// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/phase_window: the delays the search took on the board, and
 * every sweep of one and of two windows against the rules written another way, over a whole list of
 * good steps instead of step by step.
 */
#include <string.h>

#include "lib/phase_window.h"
#include "tests/host/expect.h"

#define STEPS_MAX     256
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static unsigned char good[STEPS_MAX];
static int widest_mid, widest_len, last_from, first_from, first_to;

static void fill(int from, int to)
{
	memset(good + from, 1, (size_t)(to - from));
}

/* the same steps through the module, and what a list of them shows */
static void sweep(int n)
{
	int i;
	int from = -1;

	widest_mid = 0;
	widest_len = 0;
	last_from = -1;
	first_from = -1;
	first_to = n;
	phase_window_start();
	for (i = 0; i < n; i++)
		phase_window_add((uint8_t)i, good[i]);
	for (i = 0; i < n; i++) {
		if (!good[i])
			continue;
		from = i;
		while (i < n && good[i])
			i++;
		if (first_from < 0) {
			first_from = from;
			first_to = i;
		}
		if (i == n) {
			last_from = from;
		} else if (i - from > widest_len) {
			widest_len = i - from;
			widest_mid = (from + i) / 2;
		}
	}
}

static int open_mid(int end)
{
	if (last_from >= 0 && end - last_from > widest_mid)
		return (end + last_from) / 2;
	return widest_mid;
}

static void check(int n, const char *what, int a, int b)
{
	int half = n - 1;
	int mid;
	int want;

	sweep(n);
	want = first_from < 0 || good[0] ? 0 : (first_from + first_to) / 2;
	EXPECT(phase_window_clock((uint8_t)n) == want, "%s %d %d of %d: clock", what, a, b, n);
	if (widest_mid > half / 2 && widest_len > half / 2 + half / 4)
		want = widest_mid / 2;
	else
		want = good[0] ? 0 : widest_mid;
	EXPECT(phase_window_write((uint8_t)half) == want, "%s %d %d of %d: write", what, a, b, n);
	EXPECT(phase_window_gate((uint8_t)n) == open_mid(n) / 2, "%s %d %d of %d: gate", what, a, b,
	       n);
	mid = open_mid(half);
	want = mid >= half / 2 ? mid / 4 : mid / 2;
	EXPECT(phase_window_read((uint8_t)half) == want, "%s %d %d of %d: read", what, a, b, n);
}

static void test_board(void)
{
	memset(good, 0, sizeof(good));
	fill(0, 13);
	fill(68, 107);
	sweep(107);
	EXPECT(phase_window_clock(107u) == 0u, "clock of the board");
	memset(good, 0, sizeof(good));
	fill(0, 21);
	sweep(45);
	EXPECT(phase_window_write(44u) == 0u, "write strobes of the board");
	fill(0, 128);
	sweep(128);
	EXPECT(phase_window_gate(128u) == 32u, "gate of the board");
	sweep(40);
	EXPECT(phase_window_read(39u) == 4u, "read strobe, rising, of the board");
	sweep(46);
	EXPECT(phase_window_read(45u) == 5u, "read strobe, falling, of the board");
}

static void test_all(void)
{
	static const int len[] = { 2, 40, 46, 107, 128 };
	unsigned int k;
	int a;
	int b;

	for (k = 0; k < ARRAY_SIZE(len); k++) {
		memset(good, 0, sizeof(good));
		check(len[k], "none", 0, 0);
		for (a = 0; a < len[k]; a++) {
			for (b = a + 1; b <= len[k]; b++) {
				memset(good, 0, sizeof(good));
				fill(a, b);
				check(len[k], "one window", a, b);
				/* and a second one, two steps behind the first */
				if (b + 2 < len[k]) {
					fill(b + 2, len[k]);
					check(len[k], "two windows", a, b);
				}
			}
		}
	}
}

int main(void)
{
	test_board();
	test_all();
	return expect_summary("test_phase_window");
}
