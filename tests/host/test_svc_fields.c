// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of svc/svc_fields.c on a made-up display and memory: a still interlaced picture is put
 * together, motion takes it apart, and with FIELDS_WAY_CLEAN no display frame ever has lines of
 * two pictures. The memory holds a picture number for each field, the display takes what it was
 * told at its next frame.
 */
#ifndef SILMA_FRAMEMEM
#define SILMA_FRAMEMEM 1 /* the style gate reads this file without the Makefile's switch */
#endif
#define __bit unsigned char /* kernel/kshared.h */
#define __interrupt(n)
#define __at(a)
#define __naked
#include <string.h>

#include "svc/svc_fields.c"
#include "tests/host/expect.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define EXPECT_EQ(a, b)                                                            \
	EXPECT((unsigned long)(a) == (unsigned long)(b), "%s = %lu, want %lu", #a, \
	       (unsigned long)(a), (unsigned long)(b))

struct scaler_fields XDATA scaler_fields;
uint8_t XDATA scaler_store;
uint8_t XDATA scaler_store_lead;

static uint16_t now;
static bool shown;
static unsigned int picture;  /* what the source sends */
static unsigned int parity;   /* of the field that comes in */
static unsigned int block[2]; /* the picture each field of the memory is of */
static uint8_t crc_now[6];    /* of the last whole field */
static bool capture, capture_next;
static int show, show_next; /* SCALER_SHOW_*, -1: nothing new asked for */
static int combs, wholes, singles, asks, bad_step;
static int torn; /* so many looks at the CRC find it between two values */
static int crc_starts;
static int running;                     /* fields the capture has taken in a row */
static unsigned int in_field;           /* ticks since the last field ended */
static unsigned int stopped_at;         /* the latest of these at a stop */
static uint8_t writing;                 /* the block of the memory the capture writes */
static unsigned int fields_differ = 1u; /* 0: both fields have one CRC */

static uint8_t stored = SVC_FIELDS_STORE_FAST; /* fields_way of the store */

uint8_t svc_set_get(uint8_t id) BANKED
{
	EXPECT_EQ(id, SV_FIELDS_WAY);
	return stored;
}

bool svc_disp_shown(void)
{
	return shown;
}

uint16_t k_now16(void)
{
	return now;
}

uint8_t scaler_crc_start(uint8_t which)
{
	EXPECT_EQ(which, SCALER_CRC_INPUT);
	crc_starts++;
	return 0u;
}

uint8_t scaler_crc_read(uint8_t which, uint8_t *six)
{
	EXPECT_EQ(which, SCALER_CRC_INPUT);
	memcpy(six, crc_now, sizeof(crc_now));
	return 0u;
}

uint8_t scaler_fields_block(void)
{
	return writing;
}

uint8_t scaler_input_same(const uint8_t *six)
{
	if (torn > 0) {
		torn--;
		return 0u;
	}
	return memcmp(six, crc_now, sizeof(crc_now)) == 0;
}

void scaler_fields_show(uint8_t way)
{
	/*
	 * the field that comes in is found only from the field before, with the capture running
	 * for a while
	 */
	if (way == SCALER_SHOW_FIELD && (show != SCALER_SHOW_LAST || running < 4))
		bad_step++;
	show_next = way;
	asks++;
}

uint8_t scaler_fields_shown(void)
{
	return show_next < 0;
}

void scaler_fields_capture(uint8_t on)
{
	capture_next = on != 0u;
	if (on == 0u && in_field > stopped_at)
		stopped_at = in_field;
}

/* one field of the input and the display frame beside it, @ms ticks long */
static void field(unsigned int ms)
{
	if (show_next >= 0) {
		show = show_next;
		show_next = -1;
	}
	capture = capture_next;
	if (show == SCALER_SHOW_BOTH) {
		wholes++;
		combs += block[0] != block[1] || (capture && block[parity] != picture);
	} else {
		singles++;
	}
	if (capture)
		block[parity] = picture;
	running = capture ? running + 1 : 0;
	if (capture)
		writing ^= 1u;
	while (ms-- > 0u) {
		now++;
		in_field++;
		svc_fields_pass();
		svc_fields_pass(); /* more than once in a tick: no harm */
	}
	memset(crc_now, 0, sizeof(crc_now));
	crc_now[1] = (uint8_t)(2u * picture + parity * fields_differ);
	crc_now[2] = (uint8_t)((2u * picture + parity * fields_differ) >> 8);
	parity ^= 1u;
	in_field = 0u;
}

static void fields(int n)
{
	while (n-- > 0)
		field(17u);
}

static void start(uint8_t way)
{
	svc_fields_init();
	EXPECT_EQ(svc_fields.way, FIELDS_WAY_FAST);
	svc_fields.way = way;
	scaler_fields.on = 1u;
	shown = true;
	picture = 1u;
	block[0] = 0u;
	block[1] = 0u;
	capture = true;
	capture_next = true;
	show = SCALER_SHOW_LAST; /* as scaler_store_in() starts */
	show_next = -1;
	combs = 0;
	wholes = 0;
	singles = 0;
	bad_step = 0;
	asks = 0;
	crc_starts = 0;
	running = 10; /* svc_disp_shown() comes after clean frames */
	in_field = 0u;
	stopped_at = 0u;
}

static const uint8_t ways[] = { FIELDS_WAY_FAST, FIELDS_WAY_CLEAN };
static const uint8_t whole_state[] = { FIELDS_BOTH, FIELDS_KEPT };

/* a still picture: one field at a time at first, both after STILL_MS, then nothing more is asked */
static void still_picture(unsigned int w)
{
	int was;

	start(ways[w]);
	fields(20); /* 340 ms */
	EXPECT_EQ(svc_fields.state, FIELDS_ONE);
	EXPECT_EQ(show, SCALER_SHOW_FIELD);
	EXPECT_EQ(wholes, 0);
	fields(25);
	EXPECT_EQ(svc_fields.state, whole_state[w]);
	EXPECT_EQ(show, SCALER_SHOW_BOTH);
	EXPECT_EQ(capture, ways[w] == FIELDS_WAY_FAST);
	was = asks;
	fields(600);
	EXPECT_EQ(asks, was);
	EXPECT_EQ(combs, 0);
	EXPECT_EQ(svc_fields.turns, 0);
	EXPECT_EQ(crc_starts, 1);
	EXPECT(stopped_at <= 3u, "the capture stops %u ms into a field", stopped_at);
}

/* bars or one colour: the CRC stands all the time, the capture stops behind the end of a field too
 */
static void equal_fields(void)
{
	int a;

	fields_differ = 0u;
	for (a = 0; a < 17; a++) {
		start(FIELDS_WAY_CLEAN);
		field(3u + (unsigned int)a);
		fields(60);
		EXPECT_EQ(svc_fields.state, FIELDS_KEPT);
		EXPECT(stopped_at <= 3u, "equal fields: the capture stops %u ms into a field",
		       stopped_at);
	}
	fields_differ = 1u;
}

/* a single new picture, then a film: apart soon, one field at a time as long as it moves */
static void moving_picture(unsigned int w)
{
	int was, i;

	start(ways[w]);
	fields(60);
	EXPECT_EQ(show, SCALER_SHOW_BOTH);
	picture++;
	fields(4);
	EXPECT_EQ(svc_fields.turns, 1);
	EXPECT(show != SCALER_SHOW_BOTH, "way %u: still together", ways[w]);
	EXPECT(ways[w] == FIELDS_WAY_FAST ? combs <= 3 : combs == 0, "way %u: %d mixed", ways[w],
	       combs);
	fields(12);
	EXPECT_EQ(show, SCALER_SHOW_FIELD);
	EXPECT_EQ(capture, true);
	fields(60);
	EXPECT_EQ(show, SCALER_SHOW_BOTH);
	EXPECT_EQ(svc_fields.turns, 1);
	was = combs;
	for (i = 0; i < 300; i++) {
		picture += (unsigned int)(i % 5 == 0); /* 12 new pictures a second */
		fields(1);
	}
	EXPECT_EQ(svc_fields.turns, 2);
	EXPECT_EQ(show, SCALER_SHOW_FIELD);
	EXPECT(ways[w] == FIELDS_WAY_FAST ? combs - was <= 3 : combs == 0, "way %u: %d mixed",
	       ways[w], combs - was);
	EXPECT_EQ(bad_step, 0);
}

/* motion at every moment of the way together and back: never a comb with FIELDS_WAY_CLEAN */
static void every_moment(void)
{
	int a, b;

	for (a = 20; a < 50; a++) {
		for (b = 1; b < 12; b++) {
			start(FIELDS_WAY_CLEAN);
			fields(a);
			picture++;
			fields(b);
			picture++;
			fields(80);
			EXPECT(combs == 0 && bad_step == 0, "motion at %d and %d: %d mixed, %d", a,
			       b, combs, bad_step);
			EXPECT_EQ(show, SCALER_SHOW_BOTH);
		}
	}
}

/* the other way while a whole picture stands: one field at a time, then together in the new way */
static void way_changed(void)
{
	unsigned int w;

	for (w = 0u; w < ARRAY_SIZE(ways); w++) {
		start(ways[w]);
		fields(60);
		EXPECT_EQ(svc_fields.state, whole_state[w]);
		svc_fields.way = ways[w ^ 1u];
		fields(3);
		EXPECT(show != SCALER_SHOW_BOTH, "way %u", ways[w ^ 1u]);
		fields(60);
		EXPECT_EQ(svc_fields.state, whole_state[w ^ 1u]);
		EXPECT_EQ(capture, w != 0u);
		EXPECT_EQ(combs, 0);
	}
}

/* a value read between two of its bytes is no motion */
static void torn_read(void)
{
	start(FIELDS_WAY_FAST);
	fields(60);
	torn = 2;
	fields(10);
	EXPECT_EQ(svc_fields.turns, 0);
	EXPECT_EQ(svc_fields.state, FIELDS_BOTH);
}

/* no picture, or one that is not in the memory: the judge sleeps and starts anew */
static void other_picture(void)
{
	start(FIELDS_WAY_CLEAN);
	fields(60);
	shown = false;
	fields(1);
	EXPECT_EQ(svc_fields.state, FIELDS_OFF);
	shown = true;
	scaler_fields.on = 0u;
	asks = 0;
	fields(60);
	EXPECT_EQ(svc_fields.state, FIELDS_OFF);
	EXPECT_EQ(asks, 0);
}

/*
 * the window of variable refresh lies in memory that nothing clears (svc/svc_vrr.h): the start
 * closes it and empties its count
 */
struct svc_vrr_win svc_vrr_win;

static void vrr_window(void)
{
	memset(&svc_vrr_win, 0xFF, sizeof(svc_vrr_win));
	svc_fields_init();
	EXPECT_EQ(svc_vrr_win.hi, 0);
	EXPECT_EQ(svc_vrr_win.out, 0);
}

/* the start takes the way the store has; a 0 is of a record from before the value */
static void stored_way(void)
{
	static const uint8_t way[] = { FIELDS_WAY_FAST, FIELDS_WAY_FAST, FIELDS_WAY_CLEAN };

	for (stored = 0u; stored < sizeof(way); stored++) {
		svc_fields_init();
		EXPECT(svc_fields.way == way[stored], "stored %u: way %u", stored, svc_fields.way);
	}
	stored = SVC_FIELDS_STORE_FAST;
}

int main(void)
{
	unsigned int w;

	for (w = 0u; w < ARRAY_SIZE(ways); w++) {
		still_picture(w);
		moving_picture(w);
	}
	equal_fields();
	every_moment();
	way_changed();
	torn_read();
	other_picture();
	stored_way();
	vrr_window();
	return expect_summary("test_svc_fields");
}
