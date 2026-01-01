// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/key_scan on the board's generated windows (spec/keys/adc_ladder.tsv): idle,
 * a side after its 4 samples, the centre after its 8, release ramps that cross the other side's
 * window for a sample (no key), a side press that brushes the centre (no centre
 * key), one-sample spikes never count, the release after the idle samples, the whole
 * chain into lib/key_event (one UP per side press, OK at the centre's release), bad tables.
 */
#include <stdio.h>

#include "lib/key_scan.h"
#include "lib/key_event.h"
#include "lib/key_timing.h"
#include "board/pcb800869/keys_cfg.h"
#include "tests/host/expect.h"

#define EXPECT_EQ(a, b)                                                       \
	do {                                                                  \
		unsigned long got_ = (unsigned long)(a);                      \
		unsigned long want_ = (unsigned long)(b);                     \
		EXPECT(got_ == want_, "%s = %lu, want %lu", #a, got_, want_); \
	} while (0)

#define IDLE   0xF8u /* nominal samples */
#define CENTRE 0x10u
#define SIDE_A 0x28u
#define SIDE_B 0x40u

/*
 * rocker3: up, down, press; the board option mirror (spec/keys/boards.tsv) swaps the keys of the
 * two side windows, so the bit a side window gives depends on it (UP_BIT = the bit of window
 * SIDE_A)
 */
#if BOARD_KEY_MIRROR
#define UP_BIT   0x02u
#define DOWN_BIT 0x01u
#else
#define UP_BIT   0x01u
#define DOWN_BIT 0x02u
#endif
#define PRESS_BIT 0x04u

static void begin(void)
{
	EXPECT_EQ(key_scan_begin(board_key_wins, board_key_win_count, BOARD_KEY_IDLE_SAMPLES),
		  E_OK);
}

/* @n samples of @v; return the stable mask after the last */
static uint8_t feed(uint8_t v, unsigned int n)
{
	uint8_t m = 0u;

	while (n--)
		m = key_scan_step(v);
	return m;
}

static void test_counts(void)
{
	begin();
	EXPECT_EQ(feed(IDLE, 20u), 0u);
	EXPECT(!key_scan_in_window(), "idle is in no window");
	/* a side: 3 samples nothing, the 4th counts */
	EXPECT_EQ(feed(SIDE_A, 3u), 0u);
	EXPECT(key_scan_in_window(), "a side sample is in a window");
	EXPECT_EQ(feed(SIDE_A, 1u), UP_BIT);
	/* release: 3 idle samples keep the key, the 4th releases */
	EXPECT_EQ(feed(IDLE, 3u), UP_BIT);
	EXPECT_EQ(feed(IDLE, 1u), 0u);
	/* the centre: 7 samples nothing, the 8th counts */
	EXPECT_EQ(feed(CENTRE, 7u), 0u);
	EXPECT_EQ(feed(CENTRE, 1u), PRESS_BIT);
	EXPECT_EQ(feed(IDLE, 4u), 0u);
	EXPECT_EQ(feed(SIDE_B, 4u), DOWN_BIT);
	EXPECT_EQ(feed(IDLE, 4u), 0u);
	/* window edges are inclusive; the gaps between windows are idle */
	EXPECT_EQ(feed(0x20u, 4u), UP_BIT);
	EXPECT_EQ(feed(0x30u, 4u), UP_BIT);
	EXPECT_EQ(feed(0x34u, 4u), 0u);
	EXPECT_EQ(feed(0x48u, 4u), DOWN_BIT);
	EXPECT_EQ(feed(0x49u, 4u), 0u);
	EXPECT_EQ(feed(0x07u, 8u), 0u);
	EXPECT_EQ(feed(0x1Cu, 8u), PRESS_BIT);
}

static void test_ramps_and_brush(void)
{
	unsigned int i;
	unsigned int changes = 0u;
	uint8_t m;
	uint8_t last;

	begin();
	/* side A held, released through the side B window for one sample (a 40-60 ms ramp) */
	EXPECT_EQ(feed(SIDE_A, 6u), UP_BIT);
	EXPECT_EQ(feed(SIDE_B, 1u), UP_BIT);
	EXPECT_EQ(feed(0x70u, 1u), UP_BIT);
	EXPECT_EQ(feed(IDLE, 4u), 0u);
	/* side B released: the ramp is above every window; two samples in it change nothing */
	EXPECT_EQ(feed(SIDE_B, 6u), DOWN_BIT);
	EXPECT_EQ(feed(0x60u, 2u), DOWN_BIT);
	EXPECT_EQ(feed(IDLE, 4u), 0u);
	/* a side press that brushes the centre for up to 7 samples gives no centre key */
	EXPECT_EQ(feed(SIDE_A, 2u), 0u);
	EXPECT_EQ(feed(CENTRE, 7u), 0u);
	EXPECT_EQ(feed(SIDE_A, 4u), UP_BIT);
	EXPECT_EQ(feed(CENTRE, 7u), UP_BIT);
	EXPECT_EQ(feed(SIDE_A, 1u), UP_BIT);
	EXPECT_EQ(feed(IDLE, 4u), 0u);
	/* one-sample spikes into every window, idle between: the mask never changes */
	last = 0u;
	for (i = 0u; i < 300u; i++) {
		static const uint8_t spikes[] = { CENTRE, SIDE_A, SIDE_B, 0x1Cu, 0x20u, 0x48u };

		m = key_scan_step(i % 2u ? spikes[(i / 2u) % ARRAY_LEN(spikes)] : IDLE);
		changes += m != last;
		last = m;
	}
	EXPECT_EQ(changes, 0u);
	EXPECT_EQ(feed(IDLE, 1u), 0u);
	/* three-sample bursts of a side: still nothing (4 needed) */
	for (i = 0u; i < 20u; i++) {
		EXPECT_EQ(feed(i % 2u ? SIDE_A : SIDE_B, 3u), 0u);
		EXPECT_EQ(feed(IDLE, 1u), 0u);
	}
}

static void test_chain(void)
{
	uint16_t now = 1000u;
	unsigned int up = 0u;
	unsigned int ok = 0u;
	unsigned int other = 0u;
	unsigned int i;
	uint8_t ev;

	begin();
	EXPECT_EQ(key_event_begin(board_keys, board_key_count), E_OK);
	/* 3 short side presses (100 ms each) and one centre press, 10 ms samples, idle between */
	for (i = 0u; i < 400u; i++, now += KEY_DEBOUNCE_PERIOD_MS) {
		uint8_t s = IDLE;
		unsigned int t = i % 100u;

		if (i < 300u && t >= 10u && t < 20u)
			s = SIDE_A;
		else if (i < 300u && t == 20u)
			s = SIDE_B; /* the release ramp crosses side B once */
		else if (i >= 300u && t >= 10u && t < 30u)
			s = CENTRE;
		ev = key_event_step(key_scan_step(s), now);
		if (ev == (BOARD_KEY_MIRROR ? KEV_DOWN : KEV_UP)) /* the key of window SIDE_A */
			up++;
		else if (ev == KEV_OK)
			ok++;
		else if (ev != KEV_NONE)
			other++;
	}
	EXPECT_EQ(up, 3u);
	EXPECT_EQ(ok, 1u);
	EXPECT_EQ(other, 0u);
}

static void test_bad(void)
{
	static const struct key_win bad_lo[] = { { 0x30u, 0x20u, 1u, 4u } };
	static const struct key_win bad_n[] = { { 0x20u, 0x30u, 1u, 0u } };

	EXPECT_EQ(key_scan_begin(0, 1u, 4u), E_ARG);
	EXPECT_EQ(key_scan_begin(board_key_wins, 0u, 4u), E_ARG);
	EXPECT_EQ(key_scan_begin(board_key_wins, board_key_win_count, 0u), E_ARG);
	EXPECT_EQ(key_scan_begin(bad_lo, 1u, 4u), E_ARG);
	EXPECT_EQ(key_scan_begin(bad_n, 1u, 4u), E_ARG);
	/* after a failed begin no sample gives a key */
	EXPECT_EQ(feed(SIDE_A, 10u), 0u);
	EXPECT(!key_scan_in_window(), "no table, no window");
}

int main(void)
{
	EXPECT_EQ(BOARD_KEY_ADC_LINE, 1u);
	EXPECT(BOARD_KEY_MIRROR <= 1u, "%s", "mirror is 0 or 1");
	test_counts();
	test_ramps_and_brush();
	test_chain();
	test_bad();
	return expect_summary("test_key_scan");
}
