// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/key_event: short press at the release, long press at the long time, repeat at
 * the press and then at the repeat delay and period (repeats flagged), no catch-up burst after a
 * stalled sampler, plain keys at the press, one key at a time (a long key released while a second
 * key is held), release at exactly the long time, keys held at the start, clock wrap, bad key
 * sets; the board's generated table equals its key set.
 */
#include <stdio.h>
#include <string.h>

#include "lib/key_event.h"
#include "lib/key_timing.h"
#include "board/pcb800869/keys_cfg.h"
#include "tests/host/key_sets.h"
#include "tests/host/expect.h"

#define EXPECT_EQ(a, b)                                                       \
	do {                                                                  \
		unsigned long got_ = (unsigned long)(a);                      \
		unsigned long want_ = (unsigned long)(b);                     \
		EXPECT(got_ == want_, "%s = %lu, want %lu", #a, got_, want_); \
	} while (0)

/* rocker3 bits: up repeats, down repeats, press = OK / long BACK */
#define ROCKER3_UP    (1u << 0u)
#define ROCKER3_DOWN  (1u << 1u)
#define ROCKER3_PRESS (1u << 2u)

static const struct key_set *set_named(const char *name)
{
	size_t i;

	for (i = 0u; i < ARRAY_LEN(key_sets); i++) {
		if (!strcmp(key_sets[i].name, name))
			return &key_sets[i];
	}
	EXPECT(0, "key set %s missing", name);
	return &key_sets[0];
}

static void begin(const char *name)
{
	const struct key_set *ks = set_named(name);

	EXPECT_EQ(key_event_begin(ks->keys, ks->count), E_OK);
	EXPECT_EQ(key_event_step(0u, 0u), KEV_NONE); /* all keys up once */
}

static void test_short_long(void)
{
	begin("rocker3");
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 1000u), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 1000u + KEY_LONG_MS - 1u), KEV_NONE);
	EXPECT_EQ(key_event_step(0u, 1000u + KEY_LONG_MS - 1u), KEV_OK);
	EXPECT_EQ(key_event_step(0u, 2000u), KEV_NONE);
	/* long: at the long time, while still held; nothing at the release */
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 3000u), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 3000u + KEY_LONG_MS), KEV_BACK);
	/* held on: the whole menu closes at its time, once */
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 3000u + KEY_MENU_CLOSE_MS - 1u), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 3000u + KEY_MENU_CLOSE_MS), KEV_CLOSE);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 3000u + KEY_MENU_CLOSE_MS * 2u), KEV_NONE);
	EXPECT_EQ(key_event_step(0u, 3000u + KEY_MENU_CLOSE_MS * 2u), KEV_NONE);
	/* let go between the two: the long event only, and the next press starts anew */
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 20000u), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 20000u + KEY_LONG_MS), KEV_BACK);
	EXPECT_EQ(key_event_step(0u, 20000u + KEY_MENU_CLOSE_MS), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 23000u), KEV_NONE);
	EXPECT_EQ(key_event_step(0u, 23100u), KEV_OK);
	/* the release seen first at exactly the long time is a short press */
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 6000u), KEV_NONE);
	EXPECT_EQ(key_event_step(0u, 6000u + KEY_LONG_MS), KEV_OK);
	EXPECT_EQ(key_event_step(0u, 6000u + KEY_LONG_MS * 2u), KEV_NONE);
	/* a long key released beside a second held key: short event, then nothing until all up */
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 8000u), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS | ROCKER3_UP, 8100u), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_UP, 8200u), KEV_OK);
	EXPECT_EQ(key_event_step(ROCKER3_UP, 8200u + KEY_LONG_MS), KEV_NONE);
	EXPECT_EQ(key_event_step(0u, 9500u), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_UP, 9600u), KEV_UP);
}

static void test_repeat(uint16_t t0)
{
	uint16_t t = t0;
	unsigned int i;

	begin("rocker3");
	EXPECT_EQ(key_event_step(ROCKER3_UP, t), KEV_UP);
	EXPECT_EQ(key_event_step(ROCKER3_UP, (uint16_t)(t + KEY_REPEAT_DELAY_MS - 1u)), KEV_NONE);
	t = (uint16_t)(t + KEY_REPEAT_DELAY_MS);
	EXPECT_EQ(key_event_step(ROCKER3_UP, t), KEV_UP | KEV_REPEAT);
	for (i = 0u; i < 3u; i++) {
		EXPECT_EQ(key_event_step(ROCKER3_UP, (uint16_t)(t + KEY_REPEAT_PERIOD_MS - 1u)),
			  KEV_NONE);
		t = (uint16_t)(t + KEY_REPEAT_PERIOD_MS);
		EXPECT_EQ(key_event_step(ROCKER3_UP, t), KEV_UP | KEV_REPEAT);
	}
	EXPECT_EQ(key_event_step(0u, t), KEV_NONE);
}

/* a held key sampled after a gap of many repeat periods: one repeat, the next a period later */
static void test_stall(void)
{
	uint16_t t = 2000u;

	begin("rocker3");
	EXPECT_EQ(key_event_step(ROCKER3_UP, t), KEV_UP);
	t = (uint16_t)(t + KEY_REPEAT_DELAY_MS + KEY_REPEAT_PERIOD_MS * 8u);
	EXPECT_EQ(key_event_step(ROCKER3_UP, t), KEV_UP | KEV_REPEAT);
	EXPECT_EQ(key_event_step(ROCKER3_UP, (uint16_t)(t + 5u)), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_UP, (uint16_t)(t + KEY_REPEAT_PERIOD_MS - 1u)), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_UP, (uint16_t)(t + KEY_REPEAT_PERIOD_MS)),
		  KEV_UP | KEV_REPEAT);
	EXPECT_EQ(key_event_step(0u, (uint16_t)(t + KEY_REPEAT_PERIOD_MS)), KEV_NONE);
}

static void test_plain_and_one_key(void)
{
	/* buttons5 bit 0 = power: its event at the press, nothing while held or at the release */
	begin("buttons5");
	EXPECT_EQ(key_event_step(1u, 10u), KEV_POWER);
	EXPECT_EQ(key_event_step(1u, 10u + KEY_LONG_MS * 2u), KEV_NONE);
	EXPECT_EQ(key_event_step(0u, 10u + KEY_LONG_MS * 2u), KEV_NONE);

	/* a second key while one is held: ignored until all keys are up */
	begin("rocker3");
	EXPECT_EQ(key_event_step(ROCKER3_UP, 100u), KEV_UP);
	EXPECT_EQ(key_event_step(ROCKER3_UP | ROCKER3_DOWN, 110u), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_DOWN, 120u), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_DOWN, 120u + KEY_REPEAT_DELAY_MS), KEV_NONE);
	EXPECT_EQ(key_event_step(0u, 130u + KEY_REPEAT_DELAY_MS), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_DOWN, 140u + KEY_REPEAT_DELAY_MS), KEV_DOWN);

	/* a key held at the start gives nothing until all keys are up */
	EXPECT_EQ(key_event_begin(set_named("rocker3")->keys, set_named("rocker3")->count), E_OK);
	EXPECT_EQ(key_event_step(ROCKER3_UP, 0u), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_UP, KEY_REPEAT_DELAY_MS), KEV_NONE);
	EXPECT_EQ(key_event_step(0u, KEY_REPEAT_DELAY_MS), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_UP, KEY_REPEAT_DELAY_MS * 2u), KEV_UP);
}

static void test_bad_sets(void)
{
	static const struct key_def both[] = { { KEV_UP, KEV_BACK, true } };
	static const struct key_def nine[KEY_SET_MAX + 1u] = { { KEV_UP, KEV_NONE, false } };
	static const struct key_def bad_short[] = { { KEV_COUNT, KEV_NONE, false } };
	static const struct key_def bad_long[] = { { KEV_OK, KEV_COUNT, false } };

	EXPECT_EQ(key_event_begin(both, 1u), E_ARG);
	EXPECT_EQ(key_event_begin(nine, (uint8_t)ARRAY_LEN(nine)), E_ARG);
	EXPECT_EQ(key_event_begin(0, 1u), E_ARG);
	EXPECT_EQ(key_event_begin(nine, 0u), E_ARG);
	EXPECT_EQ(key_event_begin(bad_short, 1u), E_ARG);
	EXPECT_EQ(key_event_begin(bad_long, 1u), E_ARG);
	EXPECT_EQ(key_event_begin(nine, 1u), E_OK);
	EXPECT_EQ(key_event_begin(bad_long, 1u), E_ARG);
	EXPECT_EQ(key_event_step(1u, 0u), KEV_NONE); /* no set: no events */
}

static void test_board_table(void)
{
	const struct key_set *ks = set_named(BOARD_KEY_SET_NAME);

	EXPECT_EQ(board_key_count, ks->count);
	EXPECT(!memcmp(board_keys, ks->keys, sizeof(board_keys[0]) * ks->count), "board_keys != %s",
	       BOARD_KEY_SET_NAME);
	EXPECT(!strcmp(board_key_hint_list, ks->hint_list), "board hint differs");
}

/* key_event_early(): the short event at the press, then nothing for that press */
static void test_early(void)
{
	begin("rocker3");
	key_event_early(KEY_EARLY_ALL);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 1000u), KEV_OK);
	/* the menu is open now: the press that opened it gives neither its long event nor a second
	 */
	key_event_early(KEY_EARLY_NO);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 1000u + KEY_LONG_MS), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 1000u + KEY_MENU_CLOSE_MS), KEV_NONE);
	EXPECT_EQ(key_event_step(0u, 1000u + 2u * KEY_MENU_CLOSE_MS), KEV_NONE);
	/* the next press: short at the release, long at its time, as ever */
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 9000u), KEV_NONE);
	EXPECT_EQ(key_event_step(0u, 9100u), KEV_OK);
	/* set during a press: that press goes on as it began */
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 10000u), KEV_NONE);
	key_event_early(KEY_EARLY_ALL);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 10000u + KEY_LONG_MS), KEV_BACK);
	EXPECT_EQ(key_event_step(0u, 12000u), KEV_NONE);
	/* a key without a long event repeats as before */
	EXPECT_EQ(key_event_step(ROCKER3_UP, 13000u), KEV_UP);
	EXPECT_EQ(key_event_step(ROCKER3_UP, 13000u + KEY_REPEAT_DELAY_MS), KEV_UP | KEV_REPEAT);
	EXPECT_EQ(key_event_step(0u, 15000u), KEV_NONE);
	/* a row that goes back: at the press, nothing at the long time, out of the menu held on */
	key_event_early(KEY_EARLY_BACK);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 16000u), KEV_OK);
	EXPECT_EQ(key_event_waits(), 0u);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 16000u + KEY_LONG_MS), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 16000u + KEY_MENU_CLOSE_MS), KEV_CLOSE);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 16000u + 2u * KEY_MENU_CLOSE_MS), KEV_NONE);
	EXPECT_EQ(key_event_step(0u, 22000u), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 23000u), KEV_OK);
	EXPECT_EQ(key_event_step(0u, 23100u), KEV_NONE);
	/* a new set starts without it */
	begin("rocker3");
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 1000u), KEV_NONE);
	EXPECT_EQ(key_event_step(0u, 1100u), KEV_OK);
	/* key_event_waits(): from the press to the release or the long event */
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 2000u), KEV_NONE);
	EXPECT_EQ(key_event_waits(), 1u);
	EXPECT_EQ(key_event_step(0u, 2100u), KEV_OK);
	EXPECT_EQ(key_event_waits(), 0u);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 3000u), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_PRESS, 3000u + KEY_LONG_MS), KEV_BACK);
	EXPECT_EQ(key_event_waits(), 0u);
	EXPECT_EQ(key_event_step(0u, 6000u), KEV_NONE);
	EXPECT_EQ(key_event_step(ROCKER3_UP, 7000u), KEV_UP);
	EXPECT_EQ(key_event_waits(), 0u);
}

int main(void)
{
	test_short_long();
	test_early();
	test_repeat(1000u);
	/* the clock wraps inside the hold */
	test_repeat((uint16_t)(U16_MAX - KEY_REPEAT_DELAY_MS / 2u));
	test_stall();
	test_plain_and_one_key();
	test_bad_sets();
	test_board_table();
	return expect_summary("test_key_event");
}
