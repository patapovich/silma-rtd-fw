// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * svc_start.c - the cards of the first start (spec/osd/STYLE.md "First start")
 *
 * After the first power-on of a board and after every settings reset three cards come, once a
 * picture is on a lit panel: which way is up (store orientation), which side of the rocker is up
 * (store rocker, boards with a rocker) and what the keys do with the menu closed. Nobody answers:
 * they go, come once more at the next start and never again (store start_cards).
 */
#include "board.h"
#include "keys_cfg.h"
#include "svc/svc_start.h"
#include "svc/svc.h"
#include "ip/osd/osd_tiles.h"
#include "kernel/k.h"
#include "lib/key_event.h"
#include "lib/settings_values.h"

/* the store value start_cards, from here on the cards come no more */
#define START_ANSWERED 2u

/* start_svc.step */
enum {
	START_WATCH, /* the cards come as soon as there is a picture and nothing on it */
	START_DONE,  /* not again in this run */
	START_TURN,  /* card 1: a push turns, a press keeps */
	START_SIDE,  /* card 2: the side pushed becomes up */
	START_KEYS,  /* card 3: the next key acts and the card goes */
	START_LEAVE, /* that key came: the menu or the brightness card takes the place */
};

/* times in steps of 256 ms: the high byte of the millisecond clock */
#define START_WAIT  59u /* 15 s without an answer */
#define START_SHOW  23u /* 6 s, card 3 */
#define START_AFTER 1u  /* a moment for the menu or the brightness card to take over */

static struct {
	uint8_t step;
	uint8_t t0; /* the last key or the start of the card */
} XDATA start_svc;

STATIC_ASSERT(OSD_PG_PAGE_START2 - OSD_PG_PAGE_START1 == START_SIDE - START_TURN &&
		      OSD_PG_PAGE_START3 - OSD_PG_PAGE_START1 == START_KEYS - START_TURN,
	      "the pages of the cards in the order of the steps");
STATIC_ASSERT(START_WATCH == SVC_START_ARM && START_DONE == SVC_START_NOT,
	      "svc_start_arm() takes a step");

/* the last key or the start of a card: now */
static void stamp(void)
{
	start_svc.t0 = (uint8_t)(k_now16() >> 8);
}

/* the card of the step in start_svc */
static void card(void)
{
	stamp();
	svc_osd_start((uint8_t)(start_svc.step + (OSD_PG_PAGE_START1 - START_TURN)));
}

void svc_start_arm(uint8_t how) BANKED
{
	start_svc.step = how;
}

uint8_t svc_start_due(void) BANKED
{
	return start_svc.step == START_WATCH && svc_set_get(SV_START_CARDS) < START_ANSWERED ? 1u :
											       0u;
}

/* the time of the shown card */
static uint8_t card_time(void)
{
	if (start_svc.step == START_KEYS)
		return START_SHOW;
	return start_svc.step == START_LEAVE ? START_AFTER : START_WAIT;
}

void svc_start_tick(void) BANKED
{
	if (start_svc.step == START_DONE)
		return;
	if (start_svc.step == START_WATCH) {
		if (svc_start_due() == 0u || !svc_disp_shown() || !svc_panel_bl_lit() ||
		    !svc_osd_at_rest())
			return;
		/*
		 * counted as it comes: a power cut before an answer is no answer. E_BUSY: the store
		 * is not loaded yet
		 */
		if (svc_set_put(SV_START_CARDS, (uint8_t)(svc_set_get(SV_START_CARDS) + 1u),
				SV_SRC_KEY) != E_OK)
			return;
		start_svc.step = START_TURN;
		card();
		return;
	}
	if ((uint8_t)((uint8_t)(k_now16() >> 8) - start_svc.t0) > card_time() ||
	    !svc_panel_bl_lit()) {
		svc_osd_start(0u);
		start_svc.step = START_DONE; /* last: SDCC makes a jump of a last call */
	}
}

/* the push of a direction key: the two sides of the rocker differ in bit 0 of the event */
#define IS_PUSH(ev) ((ev) >= KEV_UP && (ev) <= KEV_RIGHT)
#define IS_DOWN(ev) ((((ev) ^ KEV_UP) & 1u) != 0u)
STATIC_ASSERT(KEV_DOWN == (KEV_UP ^ 1u) && KEV_RIGHT == (KEV_LEFT ^ 1u) &&
		      IS_DOWN(KEV_DOWN) == IS_DOWN(KEV_RIGHT),
	      "down and right are the same side");

uint8_t svc_start_key(uint8_t ev) BANKED
{
	if (start_svc.step < START_TURN || start_svc.step == START_LEAVE)
		return 0u;
	if ((ev & KEV_REPEAT) != 0u)
		return 1u; /* the push of the card before is still held */
	if (start_svc.step == START_KEYS) {
		start_svc.step = START_LEAVE;
		stamp();
		return 0u;
	}
	if (start_svc.step == START_TURN) {
		if (IS_PUSH(ev)) {
			stamp();
			(void)svc_set_put(SV_ORIENTATION,
					  (uint8_t)((svc_set_get(SV_ORIENTATION) + 1u) &
						    (OSD_PG_ORIENTS - 1u)),
					  SV_SRC_KEY);
			k_post(SVC_OSD, EV_OSD_VALUES); /* the menu's row and the OSD follow */
			return 1u;
		}
		(void)svc_set_put(SV_START_CARDS, START_ANSWERED, SV_SRC_KEY);
		start_svc.step = BOARD_KEY_ROCKER != 0u ? START_SIDE : START_KEYS;
	} else {
		if (IS_PUSH(ev) && IS_DOWN(ev)) {
			(void)svc_set_put(SV_ROCKER, svc_set_get(SV_ROCKER) ^ 1u, SV_SRC_KEY);
			k_post(SVC_OSD, EV_OSD_VALUES);
		}
		start_svc.step = START_KEYS;
	}
	card();
	return 1u;
}
