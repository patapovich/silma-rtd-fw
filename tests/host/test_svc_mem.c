// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of svc/svc_mem.c on a made-up memory behind the verbs of ip/mem/frame_mem.h: the
 * delays of the board, a second search when the clock has to move, "no memory" for one that does
 * not answer, answers wrong or forgets, no clock before display group A is up, and the path C5 4F
 * of a proven memory alone.
 */
#ifndef SILMA_FRAMEMEM
#define SILMA_FRAMEMEM 1 /* the style gate reads this file without the Makefile's switch */
#endif
#define __bit unsigned char /* kernel/kshared.h */
#define __interrupt(n)
#define __at(a)
#define __naked
#include <string.h>

#include "svc/svc_mem.c"
#include "tests/host/expect.h"

uint8_t XDATA scaler_store;
uint8_t XDATA svc_hdmi_sel; /* C5 50, an image with a second HDMI connector */
uint8_t XDATA svc_hdmi_named;
static int ports; /* the receiver was told of a connector */

static uint16_t now;
static int fields_inits, fields_passes; /* svc/svc_fields.c: once, and only with a proven memory */
static int supply, resets, posts, clears, pass_max, busy;
static int offs; /* played FRAME_MEM_SEQ_OFF */
static int dead, wrong_block, forget;
static int replugs;    /* the EDID without what only the memory shows was asked for */
static int narrow;     /* 1: the read strobes are right at delay 0 alone */
static bool undecided; /* an input is refused so far */
static int start_from; /* first good step of the clock's delay */
static uint8_t set[FRAME_MEM_DELAYS];
static uint8_t in_force[FRAME_MEM_DELAYS];
static uint8_t held[256];
static int waits; /* a table of three parts: two waits */
static int up_at; /* the pass in which display group A comes up */
static bool up;

bool k_display_up(void)
{
	return up;
}

bool svc_disp_undecided(void)
{
	return undecided;
}

uint16_t k_now16(void)
{
	return now;
}

void k_post(uint8_t svc, uint8_t ev)
{
	if (svc == SVC_HDMI && ev == EV_REPLUG) {
		EXPECT(svc_mem_state == MEM_FAILED, "a new EDID in state %02X", svc_mem_state);
		replugs++;
		return;
	}
	if (svc == SVC_HDMI && ev == EV_RX_PORT) {
		ports++;
		return;
	}
	EXPECT(svc == SVC_DISP && ev == EV_DISP_ASPECT, "post %u %u", svc, ev);
	posts++;
}

void svc_fields_init(void)
{
	fields_inits++;
}

void svc_fields_pass(void)
{
	EXPECT(svc_mem_state == MEM_READY, "state %02X", svc_mem_state);
	fields_passes++;
}

static int outs; /* the picture was taken out of the memory, while that still ran */

uint8_t scaler_store_out(void)
{
	outs += offs == 0;
	return 0u;
}

void scaler_store_flags_clear(void)
{
	clears++;
}

void frame_mem_supply(void)
{
	EXPECT(resets == 0, "supply first");
	supply++;
}

uint8_t frame_mem_seq(uint8_t n, uint8_t first)
{
	EXPECT(supply == 1, "a table without the supply");
	EXPECT(up, "a table before display group A is up");
	EXPECT(first == (waits == 0), "a table goes on where it waited");
	busy++;
	if (waits < 2) {
		waits++;
		return 2u;
	}
	waits = 0;
	if (n == FRAME_MEM_SEQ_OFF)
		offs++;
	if (n == FRAME_MEM_SEQ_CTRL)
		resets = 0;
	if (n == FRAME_MEM_SEQ_RESET)
		resets++;
	return 0u;
}

uint8_t frame_mem_ready(void)
{
	return resets == 2;
}

uint8_t frame_mem_half(uint8_t which)
{
	static const uint8_t half[FRAME_MEM_DELAYS] = { 53u, 44u, 0u, 39u, 45u, 39u, 45u };

	EXPECT(which != FRAME_MEM_GATE, "the gate has no measure");
	busy++;
	return half[which];
}

void frame_mem_delay(uint8_t which, uint8_t steps)
{
	set[which] = steps;
	/* the clock and the write strobes wait for frame_mem_load() */
	if (which > FRAME_MEM_WRITE && which < FRAME_MEM_DELAYS)
		in_force[which] = steps;
}

void frame_mem_load(uint8_t which)
{
	if (which <= FRAME_MEM_WRITE)
		in_force[which] = set[which];
}

void frame_mem_hold(void)
{
	in_force[FRAME_MEM_CLOCK] = 0u;
	in_force[FRAME_MEM_WRITE] = 0u;
}

void hal_delay_5us(uint8_t n)
{
	(void)n;
}

void frame_mem_clock_end(void)
{
	frame_mem_load(FRAME_MEM_CLOCK);
}

static int works(void)
{
	int c = in_force[FRAME_MEM_CLOCK];

	if (narrow && (in_force[FRAME_MEM_DQS0_RISE] | in_force[FRAME_MEM_DQS0_FALL] |
		       in_force[FRAME_MEM_DQS1_RISE] | in_force[FRAME_MEM_DQS1_FALL]) != 0)
		return 0;
	return !dead && resets >= 2 && in_force[FRAME_MEM_WRITE] <= 20 &&
	       ((c >= start_from && c <= start_from + 12) || c >= start_from + 68);
}

void frame_mem_put(uint8_t block)
{
	busy++;
	held[block] = (uint8_t)works();
}

uint8_t frame_mem_get(uint8_t block)
{
	busy++;
	if (block == wrong_block || (forget && svc_mem_state == MEM_READ && block == 200u))
		return 0u;
	return works() && held[block];
}

static int early_turn; /* 1: a turned picture is chosen while the memory starts */

/* a board from its power on; what a pass did at most */
static void run(void)
{
	int i;

	memset(&svc_mem, 0xA5, sizeof(svc_mem)); /* nothing clears it at boot */
	memset(&phase_window, 0x5A, sizeof(phase_window));
	svc_mem_state = 0u;
	memset(in_force, 0, sizeof(in_force));
	memset(held, 0, sizeof(held));
	supply = 0;
	resets = 0;
	waits = 0;
	posts = 0;
	replugs = 0;
	clears = 0;
	pass_max = 0;
	scaler_store = 0u;
	k_mem_req = 0u;
	now = 65000u; /* the tick goes round on the way */
	for (i = 0; i < 20000 && svc_mem_state < MEM_READY; i++, now++) {
		up = i >= up_at;
		if (early_turn && i == 100)
			svc_mem_turn(1u);
		busy = 0;
		svc_mem_pass();
		if (busy > pass_max)
			pass_max = busy;
	}
	EXPECT(supply == 1, "supply switched on %d times", supply);
	EXPECT(pass_max <= 2, "%d verbs in one pass", pass_max);
}

static void ask(uint8_t s)
{
	k_mem_req = s + 1u;
	svc_mem_pass();
	EXPECT(k_mem_req == 0u, "the request is taken");
}

static void test_board(void)
{
	static const uint8_t want[FRAME_MEM_DELAYS] = { 0u, 0u, 32u, 4u, 5u, 4u, 5u };

	wrong_block = -1;
	run();
	EXPECT(svc_mem_state == MEM_READY, "state %02X", svc_mem_state);
	EXPECT(memcmp(svc_mem.delay, want, sizeof(want)) == 0, "the delays of the board");
	EXPECT(svc_mem.twice == 0u, "one search is enough");
	EXPECT(scaler_store == 0u && posts == 0, "the picture stays where it is");
	EXPECT(replugs == 0, "a board with the memory gets no hot-plug pulse of its start");
	ask(1u);
	EXPECT(scaler_store == 1u && posts == 1 && clears == 1, "through the memory");
	ask(1u);
	EXPECT(posts == 1, "the same again changes nothing");
	ask(0u);
	EXPECT(scaler_store == 0u && posts == 2, "and back");
	undecided = true;
	run();
	EXPECT(svc_mem_state == MEM_READY && posts == 1, "a refused input is asked for again");
	undecided = false;
}

static void test_clock_moves(void)
{
	start_from = 9;
	run();
	EXPECT(svc_mem_state == MEM_READY && svc_mem.twice == 1u, "searched twice");
	EXPECT(svc_mem.delay[FRAME_MEM_CLOCK] == 15u, "middle of the first window, not %u",
	       svc_mem.delay[FRAME_MEM_CLOCK]);
	start_from = 0;
	EXPECT(fields_inits == 5, "once in each of the runs, not %d", fields_inits);
	EXPECT(fields_passes > 0, "the judge never ran");
}

/* C5 50 comes the same way and is no path of the memory, whether one answers or not */
static void test_port(void)
{
	static const uint8_t sel[] = { SVC_INPUT_HDMI, SVC_INPUT_HDMI2, SVC_INPUT_AUTO };
	uint8_t p, last;

	for (dead = 0; dead <= 1; dead++) {
		run();
		for (p = DBG_RX_PORT_FIRST; p <= DBG_RX_PORT_AUTO; p++) {
			posts = 0;
			ports = 0;
			last = scaler_store;
			k_mem_req = K_MEM_REQ_PORT + p;
			svc_mem_pass();
			EXPECT(k_mem_req == 0u && ports == 1 && svc_hdmi_sel == sel[p],
			       "connector %u asked for, select %u, %d posts", p, svc_hdmi_sel,
			       ports);
			EXPECT(posts == 0 && scaler_store == last, "connector %u: %s", p,
			       "the picture's path stays");
		}
	}
	dead = 0;
}

/* the read strobes come out 0 and the gate does not: searched again, and it works */
static void test_reads_at_0(void)
{
	narrow = 1;
	run();
	EXPECT(svc_mem_state == MEM_READY && svc_mem.twice == 1u,
	       "reads at 0: state %02X, twice %u", svc_mem_state, svc_mem.twice);
	EXPECT(svc_mem.delay[FRAME_MEM_DQS0_RISE] == 0u && svc_mem.delay[FRAME_MEM_GATE] == 32u,
	       "the delays with narrow read strobes");
	narrow = 0;
}

/* display group A comes up long after the wait for the supply, or never */
static void test_late_group(void)
{
	up_at = 5000;
	run();
	EXPECT(svc_mem_state == MEM_READY, "late: state %02X", svc_mem_state);
	up_at = 20000;
	run();
	EXPECT(svc_mem_state == MEM_CLOCK && resets == 0, "never: state %02X", svc_mem_state);
	up_at = 0;
	up = true;
}

static void failed(const char *what)
{
	run();
	EXPECT(svc_mem_state == MEM_FAILED, "%s: state %02X", what, svc_mem_state);
	ask(1u);
	EXPECT(scaler_store == 0u && posts == 0, "%s: no picture through it", what);
	EXPECT(replugs == 1, "%s: the EDID follows once, not %d times", what, replugs);
}

/* the menu's Turn picture: a choice loaded before the memory is ready waits for it */
static void test_turn(void)
{
	run();
	svc_mem_turn(1u);
	svc_mem_pass();
	EXPECT(scaler_store == SCALER_STORE_TURN && posts == 1, "turned");
	svc_mem_turn(0u);
	svc_mem_pass();
	EXPECT(scaler_store == 0u && posts == 2, "and back");
	early_turn = 1;
	run();
	early_turn = 0;
	svc_mem_pass();
	EXPECT(scaler_store == SCALER_STORE_TURN && posts == 1, "chosen early, turned when ready");
}

/* the group goes: the controller forgets all, the memory too */
static void cut(void)
{
	memset(set, 0x55, sizeof(set));
	memset(in_force, 0x55, sizeof(in_force));
	memset(held, 0, sizeof(held));
	resets = 0;
	waits = 0;
}

static int returned; /* passes of it with svc_mem_returns() */

/* passes of a wake until the end; how many of them, and what one did at most */
static int wake(void)
{
	int i;

	returned = 0;
	pass_max = 0;
	posts = 0;
	replugs = 0;
	svc_mem_wake();
	for (i = 0; i < 20000 && svc_mem_state < MEM_READY; i++, now++) {
		busy = 0;
		returned += svc_mem_returns();
		svc_mem_pass();
		if (busy > pass_max)
			pass_max = busy;
	}
	return i;
}

/* spec/power/power.md P11: the memory into the sleep and back, by the delays of before */
static void test_sleep(void)
{
	uint8_t was[FRAME_MEM_DELAYS];
	int all, kept;

	run();
	offs = 0;
	outs = 0;
	EXPECT(!svc_mem_returns(), "awake: no return");
	EXPECT(svc_mem_sleep() && offs == 1 && svc_mem_state == MEM_ASLEEP, "off at once, %d",
	       offs);
	EXPECT(outs == 1, "the picture leaves it first");
	EXPECT(svc_mem_sleep() && offs == 1, "asleep: nothing more, %d", offs);
	busy = 0;
	svc_mem_pass();
	EXPECT(busy == 0, "asleep: not one access");
	memcpy(was, svc_mem.delay, sizeof(was));
	cut();
	kept = wake();
	EXPECT(svc_mem_state == MEM_READY, "woken: state %02X", svc_mem_state);
	EXPECT(memcmp(in_force, was, sizeof(was)) == 0, "woken: the delays of before");
	EXPECT(pass_max <= 16, "woken: %d verbs in one pass", pass_max);
	EXPECT(kept < 80, "woken: %d passes, the picture waits for them", kept);
	EXPECT(!svc_mem_returns(), "woken: back");
	EXPECT(replugs == 0, "woken: no hot-plug pulse");
	svc_mem_wake();
	EXPECT(svc_mem_state == MEM_READY, "a wake without a sleep changes nothing");

	/* the last block alone is wrong: the whole proof is made, and a search follows */
	(void)svc_mem_sleep();
	cut();
	wrong_block = 255;
	(void)wake();
	EXPECT(svc_mem_state == MEM_FAILED && replugs == 1, "the last block counts, state %02X",
	       svc_mem_state);
	wrong_block = -1;
	/* and this one stays off at every later wake, the EDID as it is */
	offs = 0;
	EXPECT(svc_mem_sleep() && offs == 0, "off already");
	cut();
	(void)wake();
	EXPECT(svc_mem_state == MEM_FAILED && offs == 1 && replugs == 0, "off once more: %d, %d",
	       offs, replugs);

	/* colder or warmer: the delays of before do not work, a whole search finds others */
	run();
	(void)svc_mem_sleep();
	cut();
	start_from = 9;
	all = wake();
	EXPECT(svc_mem_state == MEM_READY && svc_mem.delay[FRAME_MEM_CLOCK] == 15u,
	       "searched again: state %02X, clock %u", svc_mem_state,
	       svc_mem.delay[FRAME_MEM_CLOCK]);
	EXPECT(all > kept, "a search takes longer");
	EXPECT(returned > 0 && returned <= kept, "no return while it searches, %d", returned);
	start_from = 0;

	/* in its start it does not go to sleep */
	run();
	svc_mem_state = MEM_MEASURE;
	offs = 0;
	EXPECT(!svc_mem_sleep() && offs == 0, "no sleep out of a start");
}

int main(void)
{
	test_board();
	test_turn();
	test_clock_moves();
	test_late_group();
	test_reads_at_0();
	test_port();
	test_sleep();
	dead = 1;
	failed("no memory");
	EXPECT(svc_mem.twice == 0u, "nothing answered: a second search would be the first again");
	dead = 0;
	wrong_block = 255;
	failed("the last block wrong");
	wrong_block = -1;
	forget = 1;
	failed("a block forgotten");
	return expect_summary("test_svc_mem");
}
