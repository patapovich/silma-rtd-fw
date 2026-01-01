// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * test_svc_start.c - the cards of the first start (svc/svc_start.c): when they come, what a key
 * does on each, how often they come without an answer
 */
#include <string.h>
#include "tests/host/expect.h"
#include "svc/svc_start.c"

#define EXPECT_EQ(a, b) EXPECT((a) == (b), "%s == %s", #a, #b)

static uint16_t now;
static uint8_t store[SV_COUNT];
static bool loaded, pic, lit, rest;
static uint8_t page;   /* the last svc_osd_start() */
static uint8_t values; /* EV_OSD_VALUES posted */

uint16_t k_now16(void)
{
	return now;
}

void k_post(uint8_t svc, uint8_t ev)
{
	if (svc == SVC_OSD && ev == EV_OSD_VALUES)
		values++;
}

uint8_t svc_set_get(uint8_t id)
{
	return store[id];
}

uint8_t svc_set_put(uint8_t id, uint8_t v, uint8_t src)
{
	EXPECT_EQ(src, SV_SRC_KEY); /* saved */
	if (!loaded)
		return E_BUSY;
	store[id] = v;
	return E_OK;
}

bool svc_disp_shown(void)
{
	return pic;
}

#if SILMA_BL_PWM /* else a macro of svc.h */
bool svc_panel_bl_lit(void)
{
	return lit;
}
#endif

bool svc_osd_at_rest(void)
{
	return rest;
}

void svc_osd_start(uint8_t p)
{
	page = p;
	rest = p == 0u;
}

/* key samples for @ms */
static void ticks(uint16_t ms)
{
	for (; ms >= 10u; ms -= 10u) {
		now += 10u;
		svc_start_tick();
	}
}

/* a start with the store value @v */
static void boot(uint8_t v)
{
	memset(store, 0, sizeof(store));
	store[SV_START_CARDS] = v;
	loaded = true;
	pic = true;
	lit = true;
	rest = true;
	page = 0xFFu;
	values = 0u;
	svc_start_arm(SVC_START_ARM);
}

static void test_when(void)
{
	boot(0u);
	loaded = false;
	ticks(100u);
	EXPECT_EQ(page, 0xFFu); /* the store is not read yet */
	loaded = true;
	pic = false;
	EXPECT_EQ(svc_start_due(), 1u);
	ticks(100u);
	EXPECT_EQ(page, 0xFFu); /* no picture */
	pic = true;
	rest = false;
	ticks(100u);
	EXPECT_EQ(page, 0xFFu); /* the menu or another card is up */
	rest = true;
#if SILMA_BL_PWM
	lit = false;
	ticks(100u);
	EXPECT_EQ(page, 0xFFu); /* nobody sees it */
	lit = true;
#endif
	EXPECT_EQ(svc_start_key(KEV_OK), 0u); /* the menu's key */
	EXPECT_EQ(store[SV_START_CARDS], 0u);
	ticks(10u);
	EXPECT_EQ(page, OSD_PG_PAGE_START1);
	EXPECT_EQ(store[SV_START_CARDS], 1u);
	EXPECT_EQ(svc_start_due(), 0u);

	boot(START_ANSWERED);
	EXPECT_EQ(svc_start_due(), 0u);
	ticks(100u);
	EXPECT_EQ(page, 0xFFu);

	boot(0u);
	svc_start_arm(SVC_START_NOT); /* a DEBUG image */
	EXPECT_EQ(svc_start_due(), 0u);
	ticks(100u);
	EXPECT_EQ(page, 0xFFu);
}

static void test_answers(void)
{
	uint8_t i;

	boot(0u);
	ticks(10u);
	for (i = 1u; i <= 5u; i++) { /* either side turns a quarter, each push gives new time */
		ticks(14000u);
		EXPECT_EQ(svc_start_key(i & 1u ? KEV_UP : KEV_DOWN), 1u);
		EXPECT_EQ(store[SV_ORIENTATION], i & 3u);
		EXPECT_EQ(values, i);
		EXPECT_EQ(svc_start_key(KEV_UP | KEV_REPEAT), 1u); /* held: one quarter */
		EXPECT_EQ(store[SV_ORIENTATION], i & 3u);
		EXPECT_EQ(page, OSD_PG_PAGE_START1);
	}
	EXPECT_EQ(svc_start_key(KEV_OK), 1u);
	EXPECT_EQ(store[SV_START_CARDS], START_ANSWERED);
	if (BOARD_KEY_ROCKER != 0u) {
		EXPECT_EQ(page, OSD_PG_PAGE_START2);
		EXPECT_EQ(svc_start_key(KEV_DOWN), 1u);
		EXPECT_EQ(store[SV_ROCKER], 1u);
		EXPECT_EQ(values, 6u);
		/* the push still held: nothing more */
		EXPECT_EQ(svc_start_key(KEV_DOWN | KEV_REPEAT), 1u);
	}
	EXPECT_EQ(page, OSD_PG_PAGE_START3);
	/* the first key acts, and the card's end comes a moment after it */
	EXPECT_EQ(svc_start_key(KEV_UP), 0u);
	EXPECT_EQ(svc_start_key(KEV_UP | KEV_REPEAT), 0u);
	EXPECT_EQ(page, OSD_PG_PAGE_START3);
	ticks(800u);
	EXPECT_EQ(page, 0u);
	page = 0xFFu;
	ticks(20000u);
	EXPECT_EQ(page, 0xFFu);
}

static void test_rocker(void)
{
	static const uint8_t same[] = { KEV_UP, KEV_LEFT, KEV_OK, KEV_MENU, KEV_BACK };
	uint8_t i;

	if (BOARD_KEY_ROCKER == 0u)
		return;
	for (i = 0u; i < sizeof(same); i++) {
		boot(1u);
		store[SV_ROCKER] = 1u;
		ticks(10u);
		(void)svc_start_key(KEV_OK);
		EXPECT_EQ(svc_start_key(same[i]), 1u);
		EXPECT_EQ(store[SV_ROCKER], 1u); /* the side is up already, or skipped */
		EXPECT_EQ(page, OSD_PG_PAGE_START3);
	}
	/* card 3 goes by itself */
	ticks(5000u);
	EXPECT_EQ(page, OSD_PG_PAGE_START3);
	ticks(1600u);
	EXPECT_EQ(page, 0u);
}

/* no answer: twice, and a settings reset asks again; a dark panel ends a card */
static void test_nobody(void)
{
	uint8_t i;

	boot(0u);
	for (i = 1u; i <= 2u; i++) {
		svc_start_arm(SVC_START_ARM);
		ticks(10u);
		EXPECT_EQ(page, OSD_PG_PAGE_START1);
		EXPECT_EQ(store[SV_START_CARDS], i);
		ticks(14700u);
		EXPECT_EQ(page, OSD_PG_PAGE_START1);
		ticks(1000u);
		EXPECT_EQ(page, 0u);
	}
	svc_start_arm(SVC_START_ARM);
	ticks(1000u);
	EXPECT_EQ(page, 0u);
	store[SV_START_CARDS] = 0u;
	ticks(10u);
	EXPECT_EQ(page, OSD_PG_PAGE_START1);
#if SILMA_BL_PWM
	lit = false;
	ticks(10u);
	EXPECT_EQ(page, 0u);
#endif
}

int main(void)
{
	test_when();
	test_answers();
	test_rocker();
	test_nobody();
	return expect_summary("test_svc_start");
}
