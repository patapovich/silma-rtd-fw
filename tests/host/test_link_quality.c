// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/link_quality: INIT span, CLEAN after a clean span, BAD after two windows at
 * the bad proxy count, reason bits without a class, and the level-2 limiter (gap, re-arm).
 */
#include <stdio.h>
#include <string.h>

#include "lib/link_quality.h"
#include "lib/lq_limits.h"
#include "tests/host/expect.h"

/* both sides evaluated once: the calls under test change the state */
#define EXPECT_EQ(a, b)                                                       \
	do {                                                                  \
		unsigned long got_ = (unsigned long)(a);                      \
		unsigned long want_ = (unsigned long)(b);                     \
		EXPECT(got_ == want_, "%s = %lu, want %lu", #a, got_, want_); \
	} while (0)

static struct lq_state st;

static uint8_t window(uint8_t proxy, uint8_t bed)
{
	struct lq_sample w;

	w.proxy = proxy;
	w.bed_errors = bed;
	return lq_window(&st, &w);
}

static void test_classes(void)
{
	unsigned int i;

	memset(&st, 0, sizeof(st));
	lq_begin(&st);
	for (i = 1u; i < LQ_INIT_S; i++)
		EXPECT_EQ(window(0u, 0u), LQ_INIT);
	EXPECT_EQ(window(0u, 0u), LQ_CLEAN);
	EXPECT_EQ(window(1u, 0u), LQ_MARGINAL);
	EXPECT_EQ(window(LQ_BAD_PROXY_POLLS, 0u), LQ_MARGINAL);
	EXPECT_EQ(st.reason, LQ_REASON_PROXY);
	EXPECT_EQ(window(LQ_BAD_PROXY_POLLS, 0u), LQ_BAD);
	EXPECT_EQ(st.bad_run, LQ_BAD_WINDOWS);
	EXPECT_EQ(window(LQ_BAD_PROXY_POLLS - 1u, 0u), LQ_MARGINAL);
	/* MAC count: a reason bit only, never BAD */
	for (i = 0u; i < LQ_CLEAN_SPAN_S; i++)
		EXPECT_EQ(window(0u, 200u), LQ_MARGINAL);
	EXPECT_EQ(st.reason, LQ_REASON_BED);
	for (i = 1u; i < LQ_CLEAN_SPAN_S; i++)
		EXPECT_EQ(window(0u, 0u), LQ_MARGINAL);
	EXPECT_EQ(window(0u, 0u), LQ_CLEAN);
	EXPECT_EQ(st.reason, 0u);
	/* a suspension starts INIT again */
	lq_begin(&st);
	EXPECT_EQ(window(LQ_BAD_PROXY_POLLS, 0u), LQ_INIT);
}

static void test_limiter(void)
{
	uint16_t t = 0xFFF0u; /* the seconds counter wraps inside the test */
	unsigned int i;

	memset(&st, 0, sizeof(st));
	EXPECT_EQ(lq_action(&st, LQ_MARGINAL, t), LQ_ACT_NONE);
	EXPECT_EQ(lq_action(&st, LQ_BAD, t), LQ_ACT_LEVEL2);
	for (i = 1u; i < LQ_TRY_GAP_S; i++)
		EXPECT_EQ(lq_action(&st, LQ_BAD, (uint16_t)(t + i)), LQ_ACT_NONE);
	EXPECT_EQ(lq_action(&st, LQ_BAD, (uint16_t)(t + LQ_TRY_GAP_S)), LQ_ACT_LEVEL2);
	/* CLEAN re-arms: the next BAD may try at once */
	EXPECT_EQ(lq_action(&st, LQ_CLEAN, (uint16_t)(t + LQ_TRY_GAP_S + 1u)), LQ_ACT_NONE);
	EXPECT_EQ(lq_action(&st, LQ_BAD, (uint16_t)(t + LQ_TRY_GAP_S + 2u)), LQ_ACT_LEVEL2);
	/* never more than LQ_TRY_PER_MIN inside one span */
	memset(&st, 0, sizeof(st));
	for (i = 0u; i < LQ_TRY_SPAN_S; i++)
		(void)lq_action(&st, LQ_BAD, (uint16_t)(t + i));
	EXPECT(st.span_tries <= LQ_TRY_PER_MIN, "span tries %u", st.span_tries);
}

static void test_level1(void)
{
	uint16_t t = 0xFFF8u; /* the seconds counter wraps inside the test */
	unsigned int i;

	/* off (the shipped lq_limits level1_enable = 0): MARGINAL asks for nothing */
	memset(&st, 0, sizeof(st));
	EXPECT_EQ(lq_action(&st, LQ_MARGINAL, t), LQ_ACT_NONE);
	/* on: MARGINAL asks for level 1, once per LQ_TRY_GAP_S; BAD still asks for level 2 */
	st.level1 = true;
	EXPECT_EQ(lq_action(&st, LQ_MARGINAL, t), LQ_ACT_LEVEL1);
	for (i = 1u; i < LQ_TRY_GAP_S; i++)
		EXPECT_EQ(lq_action(&st, LQ_MARGINAL, (uint16_t)(t + i)), LQ_ACT_NONE);
	EXPECT_EQ(lq_action(&st, LQ_BAD, (uint16_t)(t + 1u)), LQ_ACT_LEVEL2);
	EXPECT_EQ(lq_action(&st, LQ_MARGINAL, (uint16_t)(t + LQ_TRY_GAP_S)), LQ_ACT_LEVEL1);
	/* CLEAN re-arms level 1 too */
	EXPECT_EQ(lq_action(&st, LQ_CLEAN, (uint16_t)(t + LQ_TRY_GAP_S + 1u)), LQ_ACT_NONE);
	EXPECT_EQ(lq_action(&st, LQ_MARGINAL, (uint16_t)(t + LQ_TRY_GAP_S + 2u)), LQ_ACT_LEVEL1);
}

int main(void)
{
	test_classes();
	test_limiter();
	test_level1();
	return expect_summary("test_link_quality");
}
