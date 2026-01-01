// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/rate_window: events stay for the window, leave bucket by bucket, a long gap
 * empties the window, the tick time may wrap, and the count saturates.
 */
#include <stdio.h>

#include "lib/rate_window.h"
#include "tests/host/expect.h"

/* both sides evaluated once: the calls under test change the state */
#define EXPECT_EQ(a, b)                                                       \
	do {                                                                  \
		unsigned long got_ = (unsigned long)(a);                      \
		unsigned long want_ = (unsigned long)(b);                     \
		EXPECT(got_ == want_, "%s = %lu, want %lu", #a, got_, want_); \
	} while (0)

#define WIN_MS (LQ_RATE_WINDOW_S * RW_MS_PER_S)

static struct rate_window w;

static void test_slide(uint32_t t0)
{
	rate_window_begin(&w, t0);
	EXPECT_EQ(rate_window_tick(&w, t0), 0u);
	EXPECT_EQ(rate_window_add(&w, t0 + 1u), 1u);
	EXPECT_EQ(rate_window_add(&w, t0 + RW_BUCKET_MS), 2u);
	EXPECT_EQ(rate_window_add(&w, t0 + RW_BUCKET_MS + 1u), 3u);
	/* the first event leaves one whole window after its bucket began */
	EXPECT_EQ(rate_window_tick(&w, t0 + WIN_MS - 1u), 3u);
	EXPECT_EQ(rate_window_tick(&w, t0 + WIN_MS), 2u);
	EXPECT_EQ(rate_window_tick(&w, t0 + WIN_MS + RW_BUCKET_MS), 0u);
	EXPECT_EQ(rate_window_add(&w, t0 + 3u * WIN_MS), 1u);
	EXPECT_EQ(rate_window_tick(&w, t0 + 3u * WIN_MS + WIN_MS / 2u), 1u);
}

int main(void)
{
	uint16_t i;

	test_slide(0u);
	test_slide(UINT32_MAX - RW_BUCKET_MS / 2u); /* tick time wraps inside the window */
	rate_window_begin(&w, 0u);
	for (i = 0u; i < 300u; i++)
		rate_window_add(&w, i);
	EXPECT_EQ(rate_window_tick(&w, 300u), UINT8_MAX);
	return expect_summary("test_rate_window");
}
