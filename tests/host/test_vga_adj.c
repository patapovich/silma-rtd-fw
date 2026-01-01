// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/vga_adj: the clocks of a line from the width seen, the place of a picture that
 * fills its frame or does not, the middle of the sharp phases wherever they lie on the circle, and
 * the gain that brings a white to its code from any start.
 */
#include <string.h>

#include "lib/vga_adj.h"
#include "tests/host/expect.h"

static void test_total(void)
{
	unsigned int ht, now, seen;

	EXPECT(vga_adj_total(1344u, 1024u, 1024u) == 1344u, "right as it is");
	/* every line within 5 %: one round comes to within a pixel of the width */
	for (ht = 1280u; ht <= 1408u; ht += 2u) {
		now = 1344u;
		seen = (1024u * now + ht / 2u) / ht;
		now = vga_adj_total((uint16_t)now, 1024u, (uint16_t)seen);
		EXPECT(now + 2u >= ht && now <= ht + 2u, "%u: %u", ht, now);
		EXPECT((now & 1u) == 0u, "even");
	}
}

static void test_place(void)
{
	EXPECT(vga_adj_place(296u, 1024u, 296u, 1319u) == 296u, "in place");
	EXPECT(vga_adj_place(296u, 1024u, 290u, 1313u) == 290u, "a full one to the left");
	EXPECT(vga_adj_place(296u, 1024u, 301u, 1324u) == 301u, "and to the right");
	EXPECT(vga_adj_place(296u, 1024u, 280u, 1330u) == 280u, "a larger one from its start");
	EXPECT(vga_adj_place(296u, 1024u, 400u, 900u) == 296u, "dark edges: nothing to see");
	EXPECT(vga_adj_place(296u, 1024u, 291u, 900u) == 291u, "cut off on the left");
	EXPECT(vga_adj_place(296u, 1024u, 400u, 1325u) == 302u, "cut off on the right");
}

/* the step takes the phases from @from on, @len of them: is the middle of the rest found */
static void test_phase(void)
{
	uint8_t s[VGA_ADJ_PHASES];
	unsigned int from, len, i;

	for (len = 2u; len < 24u; len++)
		for (from = 0u; from < VGA_ADJ_PHASES; from++) {
			unsigned int mid, got, off;

			memset(s, 200, sizeof(s));
			for (i = 0u; i < len; i++)
				s[(from + i) % VGA_ADJ_PHASES] = (uint8_t)(170u - 5u * i);
			mid = (2u * (from + len) + VGA_ADJ_PHASES - len - 1u) % 64u;
			got = vga_adj_phase(s);
			off = (got + 64u - mid) % 64u;
			EXPECT(got < 64u && (off <= 1u || off == 63u), "step %u+%u: %u, not %u",
			       from, len, got, mid);
		}
	memset(s, 0, sizeof(s));
	EXPECT(vga_adj_phase(s) < 64u, "no detail at all: some phase");
	memset(s, 255, sizeof(s));
	EXPECT(vga_adj_phase(s) < 64u, "all the same: some phase");
}

static void test_gain(void)
{
	unsigned int right, code, i, v;

	/* @right is the code at which the source's white is VGA_ADJ_WHITE */
	for (right = 0u; right <= 255u; right += 5u) {
		code = 255u;
		for (i = 0u; i < 3u; i++) {
			v = (right + 252u) * VGA_ADJ_WHITE / (code + 252u);
			if (v > 255u)
				v = 255u;
			code = vga_adj_gain((uint8_t)code, (uint8_t)v);
		}
		EXPECT(code + 2u >= right && code <= right + 2u, "%u: %u", right, code);
	}
	EXPECT(vga_adj_gain(255u, 255u) == 255u, "no less gain than the least");
	EXPECT(vga_adj_gain(0u, 60u) == 0u, "no more than the most");
}

int main(void)
{
	test_total();
	test_place();
	test_phase();
	test_gain();
	return expect_summary("vga_adj");
}
