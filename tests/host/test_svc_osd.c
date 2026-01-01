// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * svc_osd against the fake OSD verbs (tests/host/fake_ip/): the quick card (value index clamp at
 * both ends, refusal with a menu shown, auto-hide at READY, end on a menu show or hide) and the
 * position request (argument check, move at once only once the page is placed), the signal card's
 * height (the delay row's edit record, then the move to its place). Built three times (Makefile):
 * host, DEBUG, and the DP build's form (SILMA_DP, the DP stream's header first) whose input rows
 * test_inputs checks (spec/osd/README.md "Input rows in DP builds").
 */
#include <stdio.h>
#include <string.h>
#include "ip/osd/osd_tables.h"
#include "ip/osd/osd_line.h"
#include "ip/osd/osd_tiles.h"
#include "lib/info_calc.h"
#include "lib/key_timing.h"
#include "lib/mode_policy.h"
#include "lib/records.h"
#include "svc/svc.h"
#include "svc/svc_osd_live.h"
#include "svc/svc_start.h"
#include "tests/host/expect.h"
#include "tests/host/fake_ip/fake_ip.h"

#define EXPECT_EQ(a, b) EXPECT((a) == (b), "%s == %s", #a, #b)

#ifndef SILMA_DP
#define SILMA_DP 0 /* the Makefile builds this test with and without the DP build's part */
#endif
#ifndef SILMA_DEBUG
#define SILMA_DEBUG 0 /* the release form */
#endif

#if SILMA_DP
/* the DP build's input service as the OSD sees it: the shown input is the scripted t_named */
static uint8_t t_named = SVC_NAMED_HDMI;

uint8_t svc_input_named(void)
{
	return t_named;
}

/* the input select of its menu row */
static uint8_t t_asked = SVC_INPUT_AUTO;

uint8_t svc_input_asked(void)
{
	return t_asked;
}

#define named_set(v)  (t_named = (v))
#define T_INPUT_HDMI  OSD_PG_INPUT_HDMI
#define T_INPUT_USB_C OSD_PG_INPUT_USB_C
#else
#define named_set(v)  ((void)(v)) /* one input: svc_input_named() is the constant HDMI */
/* a one-input stream has no input names (its input row checks are constant-false branches) */
#define T_INPUT_HDMI  SVC_NAMED_HDMI
#define T_INPUT_USB_C SVC_NAMED_DP
#endif

static const uint16_t one[] = { 1u };

/* what the HDMI receiver service says of the source's refresh rate; the linker's name (Makefile
 * OSD_WRAP)
 */
static uint8_t t_varies;

uint8_t __wrap_svc_hdmi_varies(void)
{
	return t_varies;
}

/* the display service as the OSD sees it: a picture is on the screen */
static bool shown;

/* the linker's name (Makefile OSD_WRAP) */
bool __wrap_svc_disp_shown(void)
{
	return shown;
}

/* the first start's cards (svc/svc_start.c): waiting for a picture, armed by a settings reset */
static uint8_t start_waits;
static uint8_t start_armed;

void svc_start_arm(uint8_t how)
{
	start_armed = how == SVC_START_ARM ? 1u : 0u;
}

uint8_t svc_start_due(void)
{
	return start_waits;
}

/* a value and an edit state as a key press asks for them: a running fade ends first */
static uint8_t osd_value(uint8_t row, uint8_t value)
{
	svc_osd_key();
	return svc_osd_redraw_value(row, value);
}

static uint8_t osd_edit(uint8_t row, uint8_t on)
{
	svc_osd_key();
	return svc_osd_redraw_edit(row, on);
}

/* the ramp of svc_bl as the OSD sees it: steps taken, and the steps that still follow */
static unsigned int ramp_steps;
static unsigned int ramp_left;
#if SILMA_BL_PWM /* else macros of svc.h */
static bool bl_lit = true;

bool svc_panel_bl_lit(void)
{
	return bl_lit;
}

uint8_t svc_bl_frame(void)
{
	ramp_steps++;
	if (ramp_left != 0u)
		ramp_left--;
	return ramp_left != 0u ? 1u : 0u;
}
#endif

/* svc_bl_brightness() begins a ramp of @n steps */
static void ramp_post(unsigned int n)
{
	ramp_steps = 0u;
	ramp_left = n;
	svc_osd_run(EV_OSD_RAMP);
}

/* index of the last call of @verb in the kept log, -1 without one */
static int last(const char *verb)
{
	int i;

	for (i = (int)fake_calls() - 1; i >= 0; i--)
		if (strcmp(fake_call_at((uint16_t)i)->verb, verb) == 0)
			return i;
	return -1;
}

/* the value of last_arg() and timer_ms() when the log holds no such call */
#define NO_CALL 0xFFFFu

/* argument @n of the last call of @verb (NO_CALL without one) */
static uint16_t last_arg(const char *verb, uint8_t n)
{
	int i = last(verb);

	return i < 0 ? NO_CALL : fake_call_at((uint16_t)i)->arg[n];
}

/* the log holds a stop of timer @t */
static bool timer_stopped(uint16_t t)
{
	int i;

	for (i = (int)fake_calls() - 1; i >= 0; i--) {
		const struct fake_call *c = fake_call_at((uint16_t)i);

		if (strcmp(c->verb, "k_timer_stop") == 0 && c->arg[0] == t)
			return true;
	}
	return false;
}

/* the time of the last start of timer @t (NO_CALL without one) */
static uint16_t timer_ms(uint16_t t)
{
	int i;

	for (i = (int)fake_calls() - 1; i >= 0; i--) {
		const struct fake_call *c = fake_call_at((uint16_t)i);

		if (strcmp(c->verb, "k_timer_start") == 0 && c->arg[0] == t)
			return c->arg[1];
	}
	return NO_CALL;
}

/* the quick card's value of index @i in the unit osd_page_value() takes */
static uint16_t quick_val(uint8_t i)
{
	return (uint16_t)(OSD_PG_QUICK_FIRST + i * OSD_PG_QUICK_STEP);
}

/* a fresh service; every page program ends in its first step */
static void start(void)
{
	fake_reset();
	fake_script("osd_page_step", one, 1u);
	fake_script("scaler_frame_seen", one, 1u); /* a display frame between two looks */
	svc_osd_run(EV_START);
}

/*
 * the pass after the one that logged its calls from @from on: the ramp's step, when posted
 */
static void ramp_deliver(uint16_t from)
{
	uint16_t i, n = fake_calls();

	for (i = from; i < n; i++) {
		const struct fake_call *c = fake_call_at(i);

		if (strcmp(c->verb, "k_post") == 0 && c->arg[0] == SVC_OSD &&
		    c->arg[1] == EV_OSD_RAMP) {
			svc_osd_run(EV_OSD_RAMP);
			return;
		}
	}
}

/*
 * @n passes of the fade timer (TMR_OSD_FADE): the time moves by its last start (1 ms when the
 * log holds none), then EV_OSD_FADE. The fake display enable stop comes at every poll and
 * FAKE_DEN_WAIT_MS into every wait unless scripted.
 */
static void fade_steps(uint8_t n)
{
	uint8_t i;
	uint16_t from;
	uint16_t ms;
	unsigned int was;

	for (i = 0u; i < n; i++) {
		ms = timer_ms(TMR_OSD_FADE);
		/* k_timer_start() fires one tick after its ms (kernel/sched.c: at least @ms) */
		fake_now = (uint16_t)(fake_now + (ms == NO_CALL ? 0u : ms) + 1u);
		from = fake_calls();
		was = ramp_steps;
		svc_osd_run(EV_OSD_FADE);
		/* never in the handler with the edge wait (handler limit, kernel/k.h) */
		EXPECT_EQ(ramp_steps, was);
		ramp_deliver(from);
	}
}

/*
 * a fade to its end: the edge search, one frame per step and the end frame (passes after the end
 * do nothing)
 */
#define FADE_PASSES_MAX 40u
/* a display frame with no input, in ms */
#define FREERUN_MS    (OSD_FADE_FREERUN_US / 1000u + 1u)
#define SLOW_FRAME_MS 34u /* (test): a display frame at 30 Hz */
/* the timer's last start is for the edge a frame after a missed one */
static void next_frame(void)
{
	uint16_t ms = timer_ms(TMR_OSD_FADE);

	EXPECT(ms != NO_CALL && ms > 0u && ms <= SLOW_FRAME_MS, "the next frame's edge, %u ms", ms);
}

/* the timer's last start is a look at an edge on a shown page at rest (OSD_FADE_KEEP_MS) */
static bool at_rest(void)
{
	uint16_t ms = timer_ms(TMR_OSD_FADE);

	return ms != NO_CALL && ms > OSD_FADE_KEEP_MS / 2u;
}

static void fade_all(void)
{
	uint8_t i;

	for (i = 0u; i < FADE_PASSES_MAX && !at_rest(); i++)
		fade_steps(1u);
}

/* a fade-out to its end: the overlay goes off */
static void faded(void)
{
	fade_all();
}

/* the build's upload step and engine wait: phase READY, the fade-in done */
static void settle(void)
{
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	fade_all();
}

/* the no signal card of a DP build has a height list before its fade-in */
static void settle_nosig(void)
{
	settle();
	svc_osd_run(EV_OSD_STEP);
	fade_all();
}

/*
 * a page change of a shown page (a fade-through): the old page's fade-out to its end, the step
 * that builds the new page, then its build and fade-in
 */
static void paged(void)
{
	fade_all();
	svc_osd_run(EV_OSD_STEP);
	settle();
}

static void test_quick(void)
{
	uint8_t i;

	start();
	/* down: the start value is the top of the range (Brightness 100, spec/backlight.md) */
	EXPECT_EQ(svc_osd_quick(false), E_OK);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_QUICK);
	settle();
	/* the build's engine wait ended: the card shows one step below the menu value */
	EXPECT_EQ(last_arg("osd_page_value", 0), OSD_PG_QUICK_ROW);
	EXPECT_EQ(last_arg("osd_page_value", 1), quick_val(OSD_PG_QUICK_MENU - 1u));
	EXPECT_EQ(last_arg("osd_page_move", 0), OSD_PG_PLACE_QUICK);
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT_EQ(timer_ms(TMR_OSD), KEY_QUICK_HIDE_MS);

	/* clamp at the last and the first value; each key restarts the hide time */
	fake_forget(); /* the kept log holds FAKE_LOG_MAX calls */
	for (i = 0u; i < OSD_PG_QUICK_COUNT + 2u; i++)
		EXPECT_EQ(svc_osd_quick(true), E_OK);
	EXPECT_EQ(last_arg("osd_page_value", 1), quick_val(OSD_PG_QUICK_COUNT - 1u));
	fake_forget();
	for (i = 0u; i < OSD_PG_QUICK_COUNT + 2u; i++)
		EXPECT_EQ(svc_osd_quick(false), E_OK);
	EXPECT_EQ(last_arg("osd_page_value", 1), quick_val(0u));
	fake_forget();
	EXPECT_EQ(svc_osd_quick(true), E_OK);
	EXPECT_EQ(last_arg("osd_page_value", 1), quick_val(1u));
	EXPECT_EQ(last_arg("k_timer_start", 0), TMR_OSD);
	EXPECT_EQ(last_arg("k_timer_start", 1), KEY_QUICK_HIDE_MS);
	EXPECT(last("osd_page_open") < 0, "%s", "a shown card takes the value without a build");

	/* the menu hands the shown card its value (svc_osd_bright): the fill end goes there too */
	fake_forget();
	svc_osd_bright(quick_val(3u));
	EXPECT_EQ(last_arg("osd_page_value", 1), quick_val(3u));
	EXPECT(last("osd_page_bars") > last("osd_page_value"), "%s", "the bar follows the number");
	svc_osd_bright(quick_val(1u));
	fake_forget();

	/* the hide time runs out: hidden, the SRAM stays; the next key shows it at once */
	fake_forget();
	svc_osd_run(EV_TIMER);
	faded();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	EXPECT_EQ(svc_osd_quick(false), E_OK);
	EXPECT_EQ(last_arg("osd_page_value", 1), quick_val(0u));
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT(last("osd_page_open") < 0, "%s", "no rebuild for a hidden card");

	/* a menu hide while the card is up: its hide timer stops, the card goes */
	fake_forget();
	svc_osd_run(EV_OSD_HIDE);
	EXPECT_EQ(last_arg("k_timer_stop", 0), TMR_OSD);
	faded();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
}

static void test_quick_menu(void)
{
	start();
	EXPECT_EQ(svc_osd_quick(true), E_OK);
	settle();
	/* a menu show while the card is up: the card's hide timer stops, no later hide */
	fake_forget();
	svc_osd_run(EV_OSD_SHOW);
	EXPECT(last("k_timer_stop") >= 0 && last_arg("k_timer_stop", 0) == TMR_OSD, "%s",
	       "quick_end stops the hide timer");
	svc_osd_run(EV_TIMER);
	EXPECT(last("osd_visible") < 0, "%s",
	       "the menu stays shown at EV_TIMER (overlay already on)");
	/* a shown menu takes the keys itself */
	fake_forget();
	EXPECT_EQ(svc_osd_quick(true), E_ORDER);
	EXPECT_EQ(svc_osd_quick(false), E_ORDER);
	EXPECT(last("osd_page_value") < 0 && last("osd_page_open") < 0, "%s",
	       "a refused quick key writes nothing");
}

static void test_place(void)
{
	start();
	EXPECT_EQ(svc_osd_place(OSD_PG_PLACES), E_ARG);
	/* not built: the next build places it */
	EXPECT_EQ(svc_osd_place(1u), E_OK);
	EXPECT(last("osd_page_move") < 0, "%s", "no move before the page is placed");
	svc_osd_run(EV_OSD_SHOW);
	settle();
	EXPECT_EQ(last_arg("osd_page_move", 0), 1u);
	/* a shown page moves between a fade-out and a fade-in, never while it is seen */
	fake_forget();
	EXPECT_EQ(svc_osd_place(OSD_PG_PLACES - 1u), E_OK);
	EXPECT(last("osd_page_move") < 0, "%s", "a shown page: no move before the fade-out");
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	EXPECT(last("osd_page_move") < 0, "%s", "the move comes in the step after the fade-out");
	EXPECT_EQ(svc_osd_redraw_value(1u, 1u), E_ORDER); /* the menu draws again later */
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_move", 0), OSD_PG_PLACES - 1u);
	EXPECT(last("osd_page_open") < 0, "%s", "a move builds nothing");
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT(last("osd_visible") > last("osd_page_move"), "%s", "it fades in at its new place");
	/* the same preset again: no fade */
	fake_forget();
	EXPECT_EQ(svc_osd_place(OSD_PG_PLACES - 1u), E_OK);
	EXPECT(last("osd_visible") < 0 && timer_ms(TMR_OSD_FADE) == NO_CALL, "%s", "already there");
	/* a second press during the fade-out: one move, to the last preset */
	EXPECT_EQ(svc_osd_place(3u), E_OK);
	EXPECT_EQ(svc_osd_place(4u), E_OK);
	EXPECT(last("osd_page_move") < 0 || last_arg("osd_page_move", 0) == OSD_PG_PLACES - 1u,
	       "%s", "no move to the first of the two");
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_move", 0), 4u);
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	/* hidden while it fades out: it moves, and stays hidden until the next show */
	EXPECT_EQ(svc_osd_place(5u), E_OK);
	svc_osd_run(EV_OSD_HIDE);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_move", 0), 5u);
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	fake_forget();
	svc_osd_run(EV_OSD_SHOW);
	fade_all();
	EXPECT(last("osd_page_open") < 0 && last_arg("osd_visible", 0) == 1u, "%s",
	       "the next show fades the built page in");
	svc_osd_run(EV_OSD_HIDE);
	fade_all();
	/* a hidden page moves at once; the player's error comes back */
	EXPECT_EQ(svc_osd_place(6u), E_OK);
	EXPECT_EQ(last_arg("osd_page_move", 0), 6u);
	fake_script("osd_page_move", (const uint16_t[]){ E_ARG }, 1u);
	EXPECT_EQ(svc_osd_place(0u), E_ARG);
	fake_script("osd_page_move", (const uint16_t[]){ E_OK }, 1u);
	EXPECT_EQ(svc_osd_place(OSD_PG_PLACES), E_ARG);
	/* the quick card keeps its own preset */
	svc_osd_run(EV_OSD_HIDE);
	EXPECT_EQ(svc_osd_quick(true), E_OK);
	settle();
	EXPECT_EQ(svc_osd_place(2u), E_OK);
	EXPECT_EQ(last_arg("osd_page_move", 0), OSD_PG_PLACE_QUICK);
}

static void edit_played(uint8_t row, uint8_t mode, uint16_t want_row, uint16_t want_place);

/*
 * the quick, no signal, signal and compact cards stay at the quick preset wherever the menu pages
 * are
 */
static void test_card_place(void)
{
	uint8_t want = OSD_PG_PLACE_QUICK;

	start();
	svc_osd_card(SVC_OSD_CARD_ON);
	EXPECT_EQ(svc_osd_place(2u), E_OK);
	EXPECT_EQ(svc_osd_quick(true), E_OK);
	settle();
	EXPECT_EQ(last_arg("osd_page_move", 0), want);
	svc_osd_quick_end();
	faded();
	svc_osd_run(EV_OSD_NOSIG);
	settle();
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_NOSIG);
	EXPECT_EQ(last_arg("osd_page_move", 0), want);
	svc_osd_run(EV_OSD_SIGNAL);
	settle();
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_SIGNAL);
	EXPECT_EQ(last_arg("osd_page_move", 0), want);
	svc_osd_run(EV_TIMER); /* its hide time */
	faded();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	EXPECT_EQ(last_arg("osd_page_move", 0), 2u);
	edit_played(1u, SVC_OSD_EDIT_COMPACT, 1u | OSD_PG_ROW_COMPACT, want);
	edit_played(1u, SVC_OSD_EDIT_OFF, 1u | OSD_PG_ROW_COMPACT, 2u);
}

/* every orientation in release and DEBUG builds alike (spec/osd/README.md "Rotation") */
#define LOAD_STEPS 6u

/* the steps of one handler call that starts @late ms after the start of its pass */
static unsigned int steps_late(uint16_t late)
{
	unsigned int n = fake_count("osd_page_step");

	k_pass_tick = (uint16_t)(k_now16() - late);
	svc_osd_run(EV_OSD_STEP);
	return fake_count("osd_page_step") - n;
}

/*
 * what the services before it took of the pass past OSD_PG_LOAD_LATE_MS comes off the time of a
 * page load's handler call; one step is always made
 */
static void test_load_late(void)
{
	static const uint16_t steps[LOAD_STEPS * 2u]; /* the load is not whole in this test */

	start();
	fake_step_ms = 1u;
	fake_script("osd_page_step", steps, LOAD_STEPS * 2u);
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	EXPECT_EQ(steps_late(0u), OSD_PG_LOAD_PASS_MS);
	EXPECT_EQ(steps_late(OSD_PG_LOAD_LATE_MS), OSD_PG_LOAD_PASS_MS);
	EXPECT_EQ(steps_late(OSD_PG_LOAD_LATE_MS + 1u), OSD_PG_LOAD_PASS_MS - 1u);
	EXPECT_EQ(steps_late(OSD_PG_LOAD_LATE_MS + OSD_PG_LOAD_PASS_MS), 1u);
	EXPECT_EQ(steps_late(100u), 1u);
}

/*
 * a page load: the handler call repeats the steps for OSD_PG_LOAD_PASS_MS, then the next pass goes
 * on; a long step stays alone; the last step ends the load in the same call
 */
static void test_load_pass(void)
{
	static const uint16_t steps[LOAD_STEPS] = { 0u, 0u, 0u, 0u, 0u, 1u };

	start();
	fake_step_ms = 1u;
	fake_script("osd_page_step", steps, LOAD_STEPS);
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	fake_forget();
	k_pass_tick = k_now16();
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(fake_count("osd_page_step"), OSD_PG_LOAD_PASS_MS);
	EXPECT(last("k_post") > last("osd_page_step") && last("osd_page_place") < 0, "%s",
	       "the next pass goes on");
	fake_step_ms = OSD_PG_LOAD_PASS_MS;
	k_pass_tick = k_now16();
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(fake_count("osd_page_step"), OSD_PG_LOAD_PASS_MS + 1u);
	EXPECT(last("osd_page_place") < 0, "%s", "not whole yet");
	fake_step_ms = 1u;
	k_pass_tick = k_now16();
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(fake_count("osd_page_step"), LOAD_STEPS);
	EXPECT(last("osd_page_place") > last("osd_page_step"), "%s", "the load ends with its step");
}

static void test_orient(void)
{
	start();
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_COUNT), E_ARG);
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_180), E_OK);
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_0), E_OK);
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_90), E_OK);
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_270), E_OK);
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_0), E_OK);
}

static void turned_page(uint8_t o);

/*
 * the preset the picture page names (spec/osd/README.md "Loaded names"): the start hands the player
 * the built one; a change is a new build only when the player asks for one, never while a state
 * change waits for its fade-out (the build or list after it loads the name) nor before the first
 * build
 */
static void test_choice(void)
{
	start();
	EXPECT_EQ(last_arg("osd_page_choice", 0), OSD_PG_LOAD_BUILT);
	fake_script("osd_page_choice", one, 1u);
	fake_forget();
	EXPECT_EQ(svc_osd_choice(OSD_PG_LOAD_COUNT - 1u), 0u); /* no page yet */
	EXPECT_EQ(last_arg("osd_page_choice", 0), OSD_PG_LOAD_COUNT - 1u);
	EXPECT(fake_count("osd_page_open") == 0u, "%s", "nothing built yet: no build");

	turned_page(OSD_ORIENT_0);
	fake_script("osd_page_choice", (const uint16_t[]){ 0u, 1u }, 2u);
	fake_forget();
	EXPECT_EQ(svc_osd_choice(0u), 0u);
	EXPECT(fake_count("osd_page_open") == 0u, "%s", "the player loads it or shows it");
	EXPECT_EQ(svc_osd_choice(0u), 1u);
	EXPECT(fake_count("osd_page_open") == 1u && last_arg("osd_visible", 0) == 0u, "%s",
	       "another name on the page: hidden and built again");
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	fade_all();
	EXPECT(last_arg("osd_visible", 0) == 1u, "%s", "and shown again");

	/* a value-edit state asked for, its fade-out running */
	turned_page(OSD_ORIENT_90);
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_ON), E_OK);
	fake_script("osd_page_choice", one, 1u);
	fake_forget();
	EXPECT_EQ(svc_osd_choice(0u), 0u);
	EXPECT(fake_count("osd_page_open") == 0u, "%s", "a state change on its way: no build");
}

/*
 * 90: after the engine wait the font library turn starts, the overlay stays off while the turn bit
 * reads 1, the page shows when it reads 0; at the poll limit the page stays hidden
 */
static void test_turn(void)
{
	static const uint16_t busy2[] = { 1u, 1u, 0u };
	static const uint16_t late[] = { 1u, 0u, 1u }; /* old frames, none yet, the edge */
	static const uint16_t none[] = { 0u };
	uint8_t k;

	start();
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_90), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	fake_script("osd_font_turn_busy", busy2, 3u);
	svc_osd_run(EV_OSD_STEP);
	fake_script("scaler_frame_seen", late, 3u);
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_TIMER);
	EXPECT(fake_count("osd_font_turn") == 0u, "%s", "no turn before a frame edge");
	svc_osd_run(EV_TIMER); /* the frame edge after the engine's start */
	EXPECT(fake_count("osd_font_turn") == 1u, "%s", "one library turn after the upload");
	EXPECT(fake_count("osd_visible") == 0u, "%s", "no overlay during the turn");
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_TIMER);
	EXPECT(fake_count("osd_visible") == 0u, "%s", "no overlay while the bit reads 1");
	svc_osd_run(EV_TIMER);
	fade_all(); /* the fade-in from the next frame edge */
	EXPECT(last_arg("osd_visible", 0) == 1u, "%s", "shown when the bit reads 0");

	start();
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_270), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	fake_script("osd_font_turn_busy", one, 1u);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_TIMER); /* the frame edge after the engine's start */
	for (k = 0u; k < OSD_FONT_TURN_POLLS + 2u; k++) {
		fake_script("osd_font_turn_busy", one, 1u);
		svc_osd_run(EV_TIMER);
	}
	EXPECT(fake_count("osd_visible") == 0u, "%s", "a turn that never ends: hidden");
	/* the next show builds the page again */
	fake_forget();
	svc_osd_run(EV_OSD_HIDE);
	svc_osd_run(EV_OSD_SHOW);
	EXPECT(fake_count("osd_page_open") == 1u, "%s", "a show after the limit builds again");

	/* a rebuild during the turn waits for its end: no upload while the library turns */
	start();
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_90), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	fake_script("osd_font_turn_busy", busy2, 3u);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_TIMER); /* the frame edge after the engine's start */
	fake_forget();
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_270), E_OK);
	EXPECT(fake_count("osd_page_open") == 0u, "%s", "no build while the turn runs");
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_TIMER);
	EXPECT(fake_count("osd_page_open") == 0u, "%s", "no build while the bit reads 1");
	svc_osd_run(EV_TIMER);
	EXPECT(fake_count("osd_page_open") == 1u, "%s", "the rebuild runs when the turn is over");
	EXPECT(fake_count("osd_visible") == 0u, "%s", "the old page is never shown");

	/* no display frames: the turn starts without an edge at the limit */
	start();
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_90), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	svc_osd_run(EV_OSD_STEP);
	fake_script("scaler_frame_seen", none, 1u);
	svc_osd_run(EV_TIMER);
	for (k = 0u; k <= OSD_FADE_SEEK_MAX_MS / OSD_FONT_TURN_POLL_MS; k++)
		svc_osd_run(EV_TIMER);
	EXPECT(fake_count("osd_font_turn") == 1u, "%s", "no frames: the turn all the same");

	/* a rebuild while the turn waits for its frame edge: at once, no turn of the old page */
	start();
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_90), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	fake_forget();
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_270), E_OK);
	svc_osd_run(EV_TIMER);
	EXPECT(fake_count("osd_page_open") == 1u && fake_count("osd_font_turn") == 0u, "%s",
	       "the rebuild in place of the turn");
}

/* index of the first call of @verb in the log, -1 without one */
static int first(const char *verb)
{
	return fake_find(verb, 0u);
}

/* the build of the picture page at the orientation, shown */
static void turned_page(uint8_t o)
{
	start();
	EXPECT_EQ(svc_osd_orient(o), E_OK);
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER); /* the engine wait */
	if (o == OSD_ORIENT_90 || o == OSD_ORIENT_270)
		svc_osd_run(EV_TIMER); /* the frame edge: the library turn */
	svc_osd_run(EV_TIMER);         /* the turn bit reads 0: the fade-in */
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
}

/*
 * 90 / 270 (spec/osd/README.md "Rotation"): a value-edit or compact list plays with the font
 * library turned back upright and the page turns again after it, all with the overlay off: the
 * fade-out, the turn back (polled), the list, the orientation and the turn again (polled), the
 * fade-in. Hidden: the same cycle, no fade; a show meanwhile fades in at its end; a rebuild during
 * the turn back runs at its end and drops the state change
 */
static void test_turn_edit(void)
{
	static const uint16_t busy1[] = { 1u, 0u };
	uint16_t n;
	int back;
	int edit;
	int ori;
	int turn;

	turned_page(OSD_ORIENT_90);
	fake_forget();
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_ON), E_OK);
	EXPECT(last("osd_page_edit_ask") >= 0 && last("osd_page_edit") < 0, "%s",
	       "shown: asked, played after the fade-out");
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	svc_osd_run(EV_OSD_STEP);
	EXPECT(fake_count("osd_font_back") == 1u && last("osd_page_edit") < 0, "%s",
	       "the turn back before the list");
	fake_script("osd_font_turn_busy", busy1, 2u);
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_OSD_STEP); /* a step while the turn runs: nothing */
	EXPECT(last("osd_page_edit") < 0, "%s", "no list while the bit reads 1");
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_edit", 0), 1u);
	EXPECT(fake_count("osd_font_turn") == 0u, "%s", "no turn while the list plays");
	svc_osd_run(EV_OSD_STEP); /* the list's last step */
	EXPECT_EQ(last_arg("osd_orientation", 0), OSD_ORIENT_90);
	EXPECT(fake_count("osd_font_turn") == 0u, "%s", "no turn before a frame edge");
	svc_osd_run(EV_TIMER);
	EXPECT(fake_count("osd_font_turn") == 1u, "%s", "the turn again after the list");
	EXPECT(last_arg("osd_engine", 0) == 1u && last("osd_engine") > last("osd_page_step") &&
		       last("osd_engine") < last("osd_font_turn"),
	       "%s", "the turn needs the engine");
	n = fake_count("osd_visible") + fake_count("osd_blend");
	fade_all();
	EXPECT(fake_count("osd_visible") + fake_count("osd_blend") == n, "%s",
	       "no fade-in during the turn");
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_OSD_STEP);
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	back = first("osd_font_back");
	edit = first("osd_page_edit");
	ori = first("osd_orientation");
	turn = first("osd_font_turn");
	EXPECT(back < edit && edit < ori && ori < turn && turn < last("osd_visible"),
	       "order back %d < list %d < orientation %d < turn %d < shown", back, edit, ori, turn);
	EXPECT_EQ(osd_value(1u, 40u), E_OK); /* READY again */

	/* hidden at 270: the same cycle, no fade */
	turned_page(OSD_ORIENT_270);
	svc_osd_run(EV_OSD_HIDE);
	fade_all();
	fake_forget();
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_COMPACT), E_OK);
	EXPECT(last("osd_page_edit") < 0, "%s", "hidden at 270: the list waits for the turn back");
	svc_osd_run(EV_OSD_STEP);
	EXPECT(fake_count("osd_font_back") == 1u, "%s", "hidden: the turn back");
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_edit", 0), 1u | OSD_PG_ROW_COMPACT);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_orientation", 0), OSD_ORIENT_270);
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_OSD_STEP);
	fade_all();
	EXPECT(last("osd_visible") < 0, "%s", "hidden: no fade-in");

	/* a show during the hidden cycle: the fade-in at its end, never over the upright library */
	fake_forget();
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_OFF), E_OK);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_OSD_SHOW);
	fade_all();
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_OSD_SHOW);
	svc_osd_run(EV_OSD_STEP);
	fade_all();
	EXPECT(last("osd_visible") < 0, "%s", "no overlay while the list plays upright");
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_OSD_STEP);
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);

	/* a rebuild during the turn back: built again at its end, the state change dropped */
	turned_page(OSD_ORIENT_90);
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_ON), E_OK);
	fade_all();
	svc_osd_run(EV_OSD_STEP);
	fake_forget();
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_270), E_OK);
	EXPECT(fake_count("osd_page_open") == 0u, "%s", "no build during the turn back");
	svc_osd_run(EV_TIMER);
	EXPECT(fake_count("osd_page_open") == 1u, "%s", "built again after the turn back");
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_TIMER);
	fade_all();
	EXPECT(last("osd_page_edit") < 0, "%s", "the state change dropped");
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);

	/* 0 and 180: no turn cycle, the list plays in the next step while hidden */
	turned_page(OSD_ORIENT_180);
	svc_osd_run(EV_OSD_HIDE);
	fade_all();
	fake_forget();
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_ON), E_OK);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_edit", 0), 1u);
	svc_osd_run(EV_OSD_STEP);
	EXPECT(fake_count("osd_font_back") == 0u && fake_count("osd_font_turn") == 0u, "%s",
	       "180: no turn");
}

static void test_card_dly(void)
{
	uint8_t i;
	int edit;

	start();
	/* a new lock: the signal card is built, placed and shown; its live pass begins */
	svc_osd_run(EV_OSD_SIGNAL);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_SIGNAL);
	settle();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	fake_forget();
	/* the pass parts until the delay row's choice; the setting is Off (menu default) */
	for (i = 0u; i < 32u && last("osd_page_edit") < 0; i++)
		svc_osd_run(EV_OSD_STEP);
	edit = last("osd_page_edit");
	EXPECT(edit >= 0, "%s", "the delay row's choice plays its edit record");
	EXPECT_EQ(last_arg("osd_page_value", 0), OSD_PG_ROW_SIGNAL_SCALER_DELAY);
	EXPECT_EQ(last_arg("osd_page_value", 1), OSD_PG_ROW_OFF);
	EXPECT_EQ(last_arg("osd_page_edit", 0), OSD_PG_ROW_SIGNAL_SCALER_DELAY);
	EXPECT_EQ(last_arg("osd_page_edit", 1), 1u);
	EXPECT(last("osd_page_move") < edit, "%s", "no move before the edit list played");
	/* the edit list plays in one step (scripted): the card moves to its place of that height */
	svc_osd_run(EV_OSD_STEP);
	EXPECT(last("osd_page_move") > edit, "%s", "the card moves once its edit list played");
	EXPECT_EQ(last_arg("osd_page_move", 0), OSD_PG_PLACE_QUICK);
	/* the pass goes on to its end with no second edit */
	for (i = 0u; i < 32u; i++)
		svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last("osd_page_edit"), edit);
}

/*
 * a state change of a shown page, a fade-through (spec/osd/README.md "Fade-through"): the player
 * is asked at once, the overlay fades out, the list starts and plays with the overlay off, the
 * page moves to its place, the overlay fades in
 */
static void edit_played(uint8_t row, uint8_t mode, uint16_t want_row, uint16_t want_place)
{
	uint16_t on = mode != SVC_OSD_EDIT_OFF ? 1u : 0u;

	fake_forget();
	EXPECT_EQ(osd_edit(row, mode), E_OK);
	EXPECT_EQ(last_arg("osd_page_edit_ask", 0), want_row);
	EXPECT_EQ(last_arg("osd_page_edit_ask", 1), on);
	EXPECT(last("osd_page_edit") < 0, "%s", "no list write before the fade-out");
	svc_osd_run(EV_OSD_STEP); /* a step during the fade-out waits for its end */
	EXPECT(last("osd_page_edit") < 0, "%s", "no list write during the fade-out");
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	EXPECT(last("k_post") > last("osd_visible"), "%s", "the fade-out's end posts the step");
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_edit", 0), want_row);
	EXPECT_EQ(last_arg("osd_page_edit", 1), on);
	EXPECT(last("osd_page_edit") > last("osd_visible"), "%s", "the list starts hidden");
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_move", 0), want_place);
	EXPECT(last("osd_visible") < last("osd_page_move"), "%s", "hidden until the list played");
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT(last("osd_visible") > last("osd_page_move"), "%s", "the new state fades in");
}

/*
 * compact edit of the picture items (USER Amendment 15): the compact record (row |
 * OSD_PG_ROW_COMPACT) plays at the quick-card preset, the way back plays the same record off at the
 * menu's preset; an in-place edit and a refused compact record keep the plain row
 */
static void test_compact(void)
{
	static const uint8_t rows[] = { 1u, 2u, OSD_PG_ROW_PICTURE_SHARPNESS };
	uint8_t quick = OSD_PG_PLACE_QUICK;
	uint8_t i;

	start();
	EXPECT_EQ(svc_osd_place(2u), E_OK);
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	for (i = 0u; i < sizeof(rows); i++) {
		edit_played(rows[i], SVC_OSD_EDIT_COMPACT, rows[i] | OSD_PG_ROW_COMPACT, quick);
		edit_played(rows[i], SVC_OSD_EDIT_OFF, rows[i] | OSD_PG_ROW_COMPACT, 2u);
		edit_played(rows[i], SVC_OSD_EDIT_ON, rows[i], 2u);
		edit_played(rows[i], SVC_OSD_EDIT_OFF, rows[i], 2u);
	}
	/*
	 * the OFF of another row while a compact card is up: refused, nothing played; the card's
	 * own OFF still plays the compact record back
	 */
	edit_played(1u, SVC_OSD_EDIT_COMPACT, 1u | OSD_PG_ROW_COMPACT, quick);
	fake_forget();
	EXPECT_EQ(osd_edit(2u, SVC_OSD_EDIT_OFF), E_ORDER);
	EXPECT(last("osd_page_edit") < 0, "%s", "a refused OFF plays no record");
	edit_played(1u, SVC_OSD_EDIT_OFF, 1u | OSD_PG_ROW_COMPACT, 2u);
	/* the compact bit from the caller (a debug argument) is refused in every mode */
	for (i = 0u; i < 3u; i++) {
		static const uint8_t modes[] = { SVC_OSD_EDIT_OFF, SVC_OSD_EDIT_ON,
						 SVC_OSD_EDIT_COMPACT };

		fake_forget();
		EXPECT_EQ(osd_edit(1u | OSD_PG_ROW_COMPACT, modes[i]), E_ARG);
		EXPECT(last("osd_page_edit") < 0, "%s", "a refused row plays no record");
	}
	/* a row without a compact record: refused, the next way back is the plain row's */
	fake_script("osd_page_edit_ask", (const uint16_t[]){ E_ARG }, 1u);
	fake_forget();
	EXPECT_EQ(osd_edit(3u, SVC_OSD_EDIT_COMPACT), E_ARG);
	EXPECT(last("osd_blend") < 0 && last("osd_page_edit") < 0, "%s", "a refusal: no fade");
	fake_script("osd_page_edit_ask", (const uint16_t[]){ E_OK }, 1u);
	edit_played(3u, SVC_OSD_EDIT_OFF, 3u, 2u);
	/* a new page opens in its list state (the same page stays as it is) */
	edit_played(1u, SVC_OSD_EDIT_COMPACT, 1u | OSD_PG_ROW_COMPACT, quick);
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE - 1u), E_OK);
	paged();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	paged();
	edit_played(1u, SVC_OSD_EDIT_OFF, 1u, 2u);
}

/*
 * the length (ms) of a fade-out started with the log forgotten before: from its first edge to the
 * overlay off
 */
static uint16_t out_ms(void)
{
	uint16_t t0;
	uint8_t i;

	fade_steps(1u); /* the first edge: the fade's time starts */
	t0 = fake_now;
	for (i = 0u; i < FADE_PASSES_MAX && last("osd_visible") < 0; i++)
		fade_steps(1u);
	return (uint16_t)(fake_now - t0);
}

/*
 * the fade-through (BL-185 item 5): its fades are shorter than the page fades (OSD_XFADE_*);
 * a hidden page plays the list at once (no fade); a running fade refuses the state change
 * (E_ORDER, a redraw waits); a hide during the fade-out: the list plays hidden and no fade-in
 * follows; a show during the fade-out: the fade-in waits for the list's end; a key press during
 * the fade-out ends it, the list plays from the next step
 */
static void test_xfade(void)
{
	uint16_t page_out;
	uint16_t x_out;

	start();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	/* the page fade-out's length, then a fade-through's: from the first edge to the end */
	fake_forget();
	svc_osd_run(EV_OSD_HIDE);
	page_out = out_ms();
	svc_osd_run(EV_OSD_SHOW);
	fade_all();
	fake_forget();
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_ON), E_OK);
	x_out = out_ms();
	EXPECT(x_out < page_out, "fade-through out %u ms < page fade-out %u ms", x_out, page_out);
	EXPECT(OSD_XFADE_OUT_STEP_MS < OSD_FADE_STEP_MS, "%s", "shorter steps");
	EXPECT(last("osd_engine") < 0, "%s", "the engine runs while the page fades out");
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_engine", 0), 0u);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_engine", 0), 1u);
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);

	/* a running fade: E_ORDER, nothing asked */
	svc_osd_run(EV_OSD_HIDE);
	fade_steps(2u);
	fake_forget();
	EXPECT_EQ(svc_osd_redraw_edit(1u, SVC_OSD_EDIT_OFF), E_ORDER);
	EXPECT(last("osd_page_edit_ask") < 0, "%s", "a running fade: not asked");
	fade_all();

	/* hidden: the list plays in the next steps, no fade; the engine is off meanwhile */
	fake_forget();
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_OFF), E_OK);
	EXPECT(last("osd_page_edit") < 0, "%s", "in a step of its own");
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_edit", 0), 1u);
	EXPECT(last("osd_engine") >= 0 && last("osd_engine") < last("osd_page_edit") &&
		       last_arg("osd_engine", 0) == 0u,
	       "%s", "the engine is off before the first write");
	svc_osd_run(EV_OSD_STEP);
	EXPECT(last("osd_engine") > last("osd_page_step") && last_arg("osd_engine", 0) == 1u, "%s",
	       "and on again after the last one");
	fade_all();
	EXPECT(last("osd_visible") < 0 && last("osd_blend") < 0, "%s", "hidden: no fade");

	/* a hide during the fade-out: the list plays hidden, no fade-in */
	svc_osd_run(EV_OSD_SHOW);
	fade_all();
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_ON), E_OK);
	fade_steps(2u);
	svc_osd_run(EV_OSD_HIDE);
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_edit", 0), 1u);
	svc_osd_run(EV_OSD_STEP);
	fake_forget();
	fade_all();
	EXPECT(last("osd_visible") < 0, "%s", "hidden meanwhile: no fade-in");

	/* a show during the fade-out: the fade-in waits for the list's end */
	svc_osd_run(EV_OSD_SHOW);
	fade_all();
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_OFF), E_OK);
	fade_steps(2u);
	svc_osd_run(EV_OSD_SHOW);
	fake_forget();
	fade_all();
	EXPECT(last("osd_visible") < 0 && last("osd_blend") < 0, "%s",
	       "no fade-in before the list");
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_OSD_STEP);
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);

	/* a key press during the fade-out: hidden at once, the list from the next step */
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_COMPACT), E_OK);
	fade_steps(2u);
	fake_forget();
	svc_osd_key();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	EXPECT_EQ(last_arg("k_post", 1), EV_OSD_STEP);
	EXPECT_EQ(osd_value(1u, 40u), E_ORDER); /* the state change plays: drawn later */
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_edit", 0), 1u | OSD_PG_ROW_COMPACT);
	svc_osd_run(EV_OSD_STEP);
	fade_steps(3u);
	svc_osd_key(); /* during the fade-in: shown at once */
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT_EQ(osd_value(1u, 40u), E_OK);

	/* a list refused after the fade-out: READY, faded in, the compact state not taken */
	fake_script("osd_page_edit", (const uint16_t[]){ E_ARG }, 1u);
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_OFF), E_OK);
	fade_all();
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_OSD_STEP);
	fade_all();
	fake_script("osd_page_edit", (const uint16_t[]){ E_OK }, 1u);
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	fake_forget();
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_OFF), E_OK); /* still the compact card's way back */
	EXPECT_EQ(last_arg("osd_page_edit_ask", 0), 1u | OSD_PG_ROW_COMPACT);
	fade_all();
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_OSD_STEP);
	fade_all();

	/* a page change during the fade-out: dropped, the new page builds and fades in */
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_ON), E_OK);
	fade_steps(2u);
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_MENU);
	fake_forget();
	settle();
	EXPECT(last("osd_page_edit") < 0, "%s", "the old page's state change is dropped");
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
}

/*
 * the build's last step with the menu's row due: the cursor move of the engine wait (rows, lists,
 * the write in the step after: the overlay is off), then the engine wait's end and the fade-in
 */
static void settle_moved(void)
{
	svc_osd_run(EV_OSD_STEP); /* the last page step: engine on, WAIT, the move posted */
	svc_osd_run(EV_OSD_STEP); /* rows */
	svc_osd_run(EV_OSD_STEP); /* lists */
	svc_osd_run(EV_OSD_STEP); /* the write */
	svc_osd_run(EV_TIMER);
	fade_all();
}

/*
 * the length (ms) of a fade-in started with the log forgotten before (no edge seen yet): from its
 * first edge to the card blend of its end
 */
static uint16_t in_ms(void)
{
	uint16_t t0;
	uint8_t i;

	fade_steps(1u); /* the first edge: the fade's time starts */
	t0 = fake_now;
	for (i = 0u; i < FADE_PASSES_MAX && last_arg("osd_blend", 1) != OSD_BLEND_CARD; i++)
		fade_steps(1u);
	return (uint16_t)(fake_now - t0);
}

/* the fade timer up to the new page of a page change: osd_page_unshut() in the log */
static void page_comes(void)
{
	uint8_t i;

	for (i = 0u; i < FADE_PASSES_MAX && last("osd_page_unshut") < 0; i++)
		fade_steps(1u);
	EXPECT_EQ(fake_count("osd_page_unshut"), 1u);
	EXPECT(last("osd_page_ready") >= 0 && last("osd_page_ready") < last("osd_page_unshut"),
	       "%s", "the long part was before the edge");
}

/*
 * a page change of a shown page (BL-623, spec/osd/README.md "Page change"), no fades: the old page
 * keeps its page id until a frame edge (no osd_page_open, value / edit E_ORDER, a select kept but
 * not moved on the old page, a show changes nothing), there its text goes and the card stays, the
 * step after it builds the new page behind the card, the menu's row moves there, and with the
 * values drawn the new page comes at a frame edge: osd_page_unshut(), then its place. Neither edge
 * is cut short by a key. Between a menu page and a card at another place the overlay goes off.
 * Hidden: built at once. A hide while the new page loads: the card goes, the page is whole before
 * the next fade-in. A change back before the first edge: the old page again, no build
 */
static void test_pagechange(void)
{
	uint16_t page_in;

	start();
	fake_menu_draws = 0u;
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	fake_forget();
	page_in = in_ms();
	svc_osd_run(EV_OSD_HIDE);
	fade_all();

	/* hidden: the new page set is built at once (the next show) */
	fake_forget();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	EXPECT(last("osd_blend") < 0 && last("osd_page_shut") < 0, "%s", "hidden: no edge");
	svc_osd_run(EV_OSD_SHOW);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_PICTURE);
	settle();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);

	/* shown: the old page stays up to its edge */
	fake_osd_shows(1u); /* both programs build row 1 selected */
	fake_forget();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	svc_osd_run(EV_OSD_SHOW); /* the menu's show changes nothing */
	/* the old page takes no row of the new one (the menu draws them later) */
	EXPECT_EQ(svc_osd_redraw_value(1u, 40u), E_ORDER);
	EXPECT_EQ(svc_osd_redraw_edit(1u, SVC_OSD_EDIT_ON), E_ORDER);
	EXPECT_EQ(svc_osd_select(2u), E_OK);
	svc_osd_key(); /* a key does not cut the wait short: no frame of two pages */
	svc_osd_run(EV_OSD_STEP);
	EXPECT(last("osd_page_select_prep") < 0, "%s", "no cursor move on the old page");
	EXPECT(last("osd_page_open") < 0 && last("osd_page_value") < 0 &&
		       last("osd_page_shut") < 0 && last("osd_visible") < 0,
	       "%s", "nothing changes before the edge");
	fade_steps(2u);
	EXPECT_EQ(fake_count("osd_page_shut"), 1u);
	EXPECT(last("osd_visible") < 0, "%s", "the card stays");
	EXPECT(last("k_post") > last("osd_page_shut"), "%s", "the build is the next step");
	/* the build, the engine on already */
	fake_script("osd_engine_runs", one, 1u);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_MENU);
	EXPECT(last("osd_setup") < 0 && last("osd_engine") < 0, "%s", "the engine is not stopped");
	svc_osd_run(EV_OSD_STEP); /* the last page step: WAIT, the move posted */
	EXPECT_EQ(timer_ms(TMR_OSD), 1u);
	svc_osd_run(EV_OSD_STEP); /* rows */
	svc_osd_run(EV_OSD_STEP); /* lists */
	svc_osd_run(EV_OSD_STEP); /* the write, behind the card */
	EXPECT_EQ(last_arg("osd_page_select_prep", 0), 2u);
	EXPECT(last("osd_page_select_put") > last("osd_page_open"), "%s",
	       "the row on the new page");
	/* READY: it waits for the values, then for the edge */
	fake_menu_draws = 1u;
	svc_osd_run(EV_TIMER);
	fade_steps(4u);
	EXPECT(last("osd_page_unshut") < 0, "%s", "not without its values");
	EXPECT_EQ(svc_osd_redraw_value(1u, 40u), E_OK);
	EXPECT_EQ(svc_osd_redraw_edit(1u, SVC_OSD_EDIT_ON), E_ORDER);
	fake_menu_draws = 0u;
	svc_osd_key();
	EXPECT(last("osd_page_unshut") < 0, "%s", "a key does not bring it between two edges");
	page_comes();
	EXPECT_EQ(last_arg("osd_page_ready", 0), OSD_PG_PAGE_MENU);
	EXPECT(last("osd_page_move") > last("osd_page_ready"), "%s", "its place is read with it");
	EXPECT(last("osd_visible") > last("osd_page_unshut") && last_arg("osd_visible", 0) == 1u,
	       "%s", "shown");
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);
	EXPECT_EQ(osd_value(1u, 40u), E_OK);

	/* the cursor moves while the page waits for its edge: the row first, then the page */
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	fade_steps(2u);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	fake_forget();
	EXPECT_EQ(svc_osd_select(3u), E_OK);
	svc_osd_run(EV_OSD_STEP); /* rows */
	svc_osd_run(EV_OSD_STEP); /* lists */
	EXPECT(last("osd_page_select_put") < 0, "%s", "made ready");
	fade_steps(4u);
	EXPECT_EQ(fake_count("osd_page_select_put"), 1u);
	EXPECT_EQ(fake_count("osd_page_unshut"), 1u);
	EXPECT(last("osd_page_unshut") > last("osd_page_select_put"), "%s", "with its row");
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	EXPECT_EQ(svc_osd_select(2u), E_OK); /* as before, for the checks below */
	fade_steps(2u);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_OSD_STEP); /* the move of the build: rows, lists, the write */
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	fake_forget();
	page_comes();

	/* values that never come: the page comes as it is */
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	fade_steps(2u);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_OSD_STEP);
	fake_menu_draws = 1u;
	svc_osd_run(EV_TIMER);
	fake_forget();
	fade_steps(FADE_PASSES_MAX);
	fade_steps(FADE_PASSES_MAX);
	fade_steps(FADE_PASSES_MAX);
	EXPECT_EQ(fake_count("osd_page_unshut"), 1u);
	fake_menu_draws = 0u;

	/* another page while the new one loads, and while it waits for its edge: the card stays */
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	fade_steps(2u);
	svc_osd_run(EV_OSD_STEP);
	fake_forget();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_PICTURE);
	svc_osd_run(EV_OSD_SHOW);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_MENU);
	svc_osd_run(EV_OSD_SHOW);
	fade_steps(4u);
	EXPECT(last("osd_page_unshut") < 0 && last("osd_visible") < 0, "%s",
	       "the page nobody wants does not come");
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	page_comes();
	EXPECT_EQ(last_arg("osd_page_ready", 0), OSD_PG_PAGE_MENU);

	/* a hide while the new page loads: the card goes, the page is whole before the next show */
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	fade_steps(2u);
	svc_osd_run(EV_OSD_STEP);
	fake_forget();
	svc_osd_run(EV_OSD_HIDE);
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	EXPECT(last("osd_page_unshut") < 0, "%s", "nobody sees it yet");
	svc_osd_run(EV_OSD_SHOW);
	EXPECT_EQ(last_arg("osd_page_ready", 0), OSD_PG_PAGE_PICTURE);
	fake_forget();
	EXPECT(in_ms() == page_in, "%s", "the show after a hide: the page fade-in");

	/* a hide before the first edge: no card, the next show builds */
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	svc_osd_run(EV_OSD_HIDE);
	fake_forget();
	fade_all();
	EXPECT(last("osd_page_shut") < 0 && last_arg("osd_visible", 0) == 0u, "%s", "off");
	svc_osd_run(EV_OSD_STEP);
	EXPECT(last("osd_page_open") < 0, "%s", "hidden: built at the next show");
	svc_osd_run(EV_OSD_SHOW);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_MENU);
	settle();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);

	/* back to the old page before the edge: it comes again, no build, with the menu's row */
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	EXPECT_EQ(svc_osd_select(3u), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	fake_forget();
	fade_steps(2u);
	svc_osd_run(EV_OSD_STEP); /* page_due: rows */
	svc_osd_run(EV_OSD_STEP); /* lists */
	svc_osd_run(EV_OSD_STEP); /* the write */
	EXPECT(last("osd_page_select_put") >= 0 && last("osd_page_unshut") < 0, "%s",
	       "the move behind the card");
	svc_osd_run(EV_OSD_STEP);
	page_comes();
	EXPECT(last("osd_page_open") < 0, "%s", "no build");

	/* the quick card stands elsewhere: the overlay goes off between it and the menu */
	svc_osd_run(EV_OSD_HIDE);
	fade_all();
	EXPECT_EQ(svc_osd_quick(true), E_OK);
	settle();
	fake_forget();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	fade_steps(2u);
	EXPECT(last("osd_page_shut") < 0 && last_arg("osd_visible", 0) == 0u, "%s", "off");
	svc_osd_run(EV_OSD_STEP);
	settle();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);

	/* a new orientation while the page loads: the card stands the old way, it goes */
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	fade_steps(2u);
	svc_osd_run(EV_OSD_STEP);
	EXPECT(osd_page_is_shut() != 0u, "%s", "loads behind the card");
	fake_forget();
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_180), E_OK);
	EXPECT(last_arg("osd_visible", 0) == 0u && last("osd_page_open") > last("osd_visible"),
	       "%s", "off before the new build");
	EXPECT(osd_page_is_shut() == 0u, "%s", "the page writes its own card");
	settle();
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_0), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	fade_steps(2u);
	svc_osd_run(EV_OSD_STEP);

	/* the quick card in place of a page that loads: another card, all of its windows */
	svc_osd_run(EV_OSD_HIDE);
	EXPECT(osd_page_is_shut() != 0u, "%s", "the menu page still loads shut");
	EXPECT_EQ(svc_osd_quick(true), E_OK);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_QUICK);
	EXPECT(osd_page_is_shut() == 0u, "%s", "the card's page writes its windows");
	settle();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	fade_steps(2u);
	svc_osd_run(EV_OSD_STEP);
	settle();

	/* a build refused at its start: the card goes, the next show has its page fade */
	fake_script("osd_page_open", (const uint16_t[]){ E_ARG }, 1u);
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	fade_all();
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	fake_script("osd_page_open", (const uint16_t[]){ E_OK }, 1u);
	svc_osd_run(EV_OSD_SHOW); /* phase COLD: the show builds it */
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_PICTURE);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_OSD_FADE); /* the page is whole before the first level */
	fake_forget();
	EXPECT(in_ms() <= page_in, "%s", "after a refused build: the page fade-in");
}

/*
 * the pill lights up while a key is down that acts at its release (BL-623, svc_osd_press): at the
 * next frame edge, once, and back at the next one; not on a hidden page, asked again until a fade
 * has ended
 */
static void test_press(void)
{
	start();
	svc_osd_press(1u);
	EXPECT(last("osd_page_press") < 0 && timer_ms(TMR_OSD_FADE) == NO_CALL, "%s", "hidden");
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	svc_osd_press(1u);
	fade_all();
	EXPECT(last("osd_page_press") < 0, "%s", "a fade runs: not taken");
	fake_forget();
	svc_osd_press(1u);
	svc_osd_press(1u);
	EXPECT(last("osd_page_press") < 0, "%s", "not before the edge");
	fade_steps(3u);
	EXPECT_EQ(fake_count("osd_page_press"), 1u);
	EXPECT_EQ(last_arg("osd_page_press", 0), 1u);
	svc_osd_press(0u);
	fade_steps(3u);
	EXPECT_EQ(fake_count("osd_page_press"), 2u);
	EXPECT_EQ(last_arg("osd_page_press", 0), 0u);
}

/*
 * the menu cursor (BL-185 item 3, osd3 p4b spec/osd/README.md "Cursor move"): svc_osd_select()
 * before the build is kept and written as a move during the engine wait, before the overlay comes
 * on; in READY the rows are made ready in the key call, the lists in the next step, nothing is
 * written before the put, which follows a seen display enable stop; the end of an edit list
 * (the lists draw the built selection) moves to the row again before the fade-through fades in; a
 * new page forgets the row; E_ARG of the player comes back and forgets the row, E_ORDER (an edit
 * state up) waits for the state's end
 */
static void test_select(void)
{
	int wait;

	start();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	EXPECT_EQ(svc_osd_select(4u), E_OK);
	EXPECT(last("osd_page_select_prep") < 0, "%s", "not built: kept");
	svc_osd_run(EV_OSD_SHOW);
	fake_osd_shows(1u); /* the program builds row 1 selected */
	settle_moved();
	EXPECT_EQ(last_arg("osd_page_select_prep", 0), 4u);
	EXPECT(last("osd_page_select_put") > last("osd_engine") &&
		       last("osd_page_select_put") < last("osd_visible"),
	       "%s", "written during the engine wait, before the overlay");
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	for (wait = last("osd_page_select_put"); wait >= 0; wait--)
		if (strcmp(fake_call_at((uint16_t)wait)->verb, "scaler_den_stop_wait") == 0)
			break;
	EXPECT(wait < 0, "%s", "the overlay is off: no edge wait before the write");
	fake_forget();
	EXPECT_EQ(svc_osd_select(5u), E_OK);
	EXPECT_EQ(last_arg("osd_page_select_prep", 0), 5u);
	EXPECT(last("osd_page_select_lists") < 0 && last("osd_page_select_put") < 0, "%s",
	       "the key call makes the rows only");
	EXPECT_EQ(last_arg("k_post", 1), EV_OSD_STEP);
	svc_osd_run(EV_OSD_STEP);
	EXPECT(last("osd_page_select_lists") >= 0 && last("osd_page_select_put") < 0, "%s",
	       "the lists in the next step, not written");
	EXPECT(timer_ms(TMR_OSD_FADE) <= FREERUN_MS, "%s",
	       "the wait for an edge in a frame at most");
	svc_osd_run(EV_OSD_STEP); /* shown: a step does not write */
	EXPECT(last("osd_page_select_put") < 0, "%s", "shown: only after an edge");
	fade_steps(1u);
	wait = last("scaler_den_stop_wait");
	EXPECT(wait >= 0 && last("osd_page_select_put") > wait, "%s",
	       "written right after a display enable stop");
	EXPECT_EQ(last_arg("scaler_den_stop_wait", 0), OSD_FADE_EDGE_WAIT_MS);
	svc_osd_run(EV_OSD_STEP); /* the move's end: nothing more to select */
	EXPECT_EQ(fake_count("osd_page_select_prep"), 1u);
	EXPECT_EQ(fake_count("osd_page_select_put"), 1u);
	EXPECT(last("osd_page_select") < 0, "%s", "a move, not a select in one call");

	/* a compact card of row 5: its lists draw the built row, the move back before the fade-in
	 */
	fake_forget();
	EXPECT_EQ(osd_edit(5u, SVC_OSD_EDIT_COMPACT), E_OK);
	fade_all();
	svc_osd_run(EV_OSD_STEP); /* the list starts with the overlay off */
	fake_osd_shows(1u);
	fake_script("osd_page_select_prep", (const uint16_t[]){ E_ORDER }, 1u);
	svc_osd_run(EV_OSD_STEP); /* the list's end: the move is due, the fade-in waits */
	EXPECT(last("osd_visible") >= 0 && last_arg("osd_visible", 0) == 0u, "%s",
	       "no fade-in before the move");
	svc_osd_run(EV_OSD_STEP); /* the card shows the built row (E_ORDER): it fades in */
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	fake_script("osd_page_select_prep", (const uint16_t[]){ E_OK }, 1u);
	fake_forget();
	EXPECT_EQ(osd_edit(5u, SVC_OSD_EDIT_OFF), E_OK);
	fade_all();
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_OSD_STEP); /* the list's end: the move is due */
	EXPECT(last_arg("osd_visible", 0) == 0u, "%s", "hidden until the move");
	svc_osd_run(EV_OSD_STEP); /* rows */
	svc_osd_run(EV_OSD_STEP); /* lists */
	svc_osd_run(EV_OSD_STEP); /* the write: the overlay is off */
	EXPECT_EQ(last_arg("osd_page_select_prep", 0), 5u);
	EXPECT(last("osd_page_select_put") > last("osd_page_step") &&
		       last("osd_page_select_put") > last("osd_visible"),
	       "%s", "the move after the list, with the overlay off");
	svc_osd_run(EV_OSD_STEP); /* the move's end: the fade-through fades in */
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT(last("osd_visible") > last("osd_page_select_put"), "%s", "faded in after the move");

	/* E_ORDER: no move; E_ARG: comes back and the row is forgotten */
	fake_script("osd_page_select_prep", (const uint16_t[]){ E_ORDER }, 1u);
	fake_forget();
	EXPECT_EQ(svc_osd_select(4u), E_OK);
	EXPECT(last("k_post") < 0, "%s", "a value-edit state up: no move");
	fake_script("osd_page_select_prep", (const uint16_t[]){ E_ARG }, 1u);
	EXPECT_EQ(svc_osd_select(9u), E_ARG);
	fake_forget();
	svc_osd_run(EV_OSD_STEP);
	EXPECT(last("osd_page_select_prep") < 0, "%s", "a refused row is not asked again");
	fake_script("osd_page_select_prep", (const uint16_t[]){ E_OK }, 1u);
	/* a new page opens with its built row: nothing selected after its build */
	EXPECT_EQ(svc_osd_select(5u), E_OK);
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE - 1u), E_OK);
	fake_forget();
	settle();
	EXPECT(last("osd_page_select_prep") < 0, "%s", "a new page: its built row");
}

/*
 * the cursor move's edge and its neighbours (osd3 p4b): no edge in a wait = the next frame's is
 * waited for; a row selected during a move follows when it ends; a fade has the timer and its end
 * seeks the edge; hidden = written in the next step; no edge for 2 x OSD_FADE_SEEK_MAX_MS =
 * written at once; lists refused = no write; a rebuild drops the move; the engine wait's end waits
 * for a move not written yet
 */
static void test_move(void)
{
	uint8_t i;
	uint16_t t0;

	start();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	fake_osd_shows(1u);
	settle();

	/* no edge in the first wait */
	fake_script("scaler_den_stop_wait", (const uint16_t[]){ 1u, 0u }, 2u);
	EXPECT_EQ(svc_osd_select(5u), E_OK);
	svc_osd_run(EV_OSD_STEP);
	fade_steps(1u);
	EXPECT(last("osd_page_select_put") < 0, "%s", "no edge seen: not written");
	next_frame();
	/* a row selected meanwhile: kept, no second move now */
	EXPECT_EQ(svc_osd_select(4u), E_OK);
	EXPECT_EQ(fake_count("osd_page_select_prep"), 1u);
	fade_steps(1u);
	EXPECT_EQ(fake_count("osd_page_select_put"), 1u);
	fake_forget();
	svc_osd_run(EV_OSD_STEP); /* posted by the put: the newer row's move */
	EXPECT_EQ(last_arg("osd_page_select_prep", 0), 4u);
	svc_osd_run(EV_OSD_STEP);
	fade_steps(1u);
	EXPECT_EQ(fake_count("osd_page_select_put"), 1u);
	svc_osd_run(EV_OSD_STEP);

	/* a fade-out during the move: the fade has the timer, hidden at its end = written at once
	 */
	fake_forget();
	EXPECT_EQ(svc_osd_select(5u), E_OK);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_OSD_HIDE);
	fade_steps(2u);
	EXPECT(last("osd_page_select_put") < 0, "%s", "a fade runs: the move waits");
	fade_all();
	EXPECT_EQ(fake_count("osd_page_select_put"), 1u);
	EXPECT(last("osd_page_select_put") > last("osd_visible") &&
		       last_arg("osd_visible", 0) == 0u,
	       "%s", "hidden: written once the overlay is off");
	svc_osd_run(EV_OSD_STEP);

	/* hidden: rows, lists, the write in the next step, no edge wait */
	fake_forget();
	EXPECT_EQ(svc_osd_select(4u), E_OK);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(fake_count("osd_page_select_put"), 1u);
	EXPECT(last("scaler_den_stop_wait") < 0, "%s", "hidden: no edge wait");
	svc_osd_run(EV_OSD_STEP);

	/* hidden, a show before the move's steps ran: the move ends before the fade-in */
	fake_forget();
	EXPECT_EQ(svc_osd_select(5u), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	EXPECT(last("osd_page_select_lists") >= 0 && last("osd_page_select_put") >= 0, "%s",
	       "the show writes the move first");
	fade_steps(1u);
	EXPECT(last("osd_visible") > last("osd_page_select_put"), "%s", "then the fade-in");
	fade_all();
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(fake_count("osd_page_select_put"), 1u);
	svc_osd_run(EV_OSD_HIDE);
	fade_all();
	fake_osd_shows(4u);

	/* shown again, a move during the fade-in: its end seeks the edge */
	svc_osd_run(EV_OSD_SHOW);
	fade_steps(1u);
	fake_forget();
	EXPECT_EQ(svc_osd_select(5u), E_OK);
	svc_osd_run(EV_OSD_STEP);
	fade_all();
	EXPECT_EQ(fake_count("osd_page_select_put"), 1u);
	EXPECT(last("osd_page_select_put") > last("scaler_den_stop_wait") &&
		       last_arg("scaler_den_stop_wait", 0) == OSD_FADE_EDGE_WAIT_MS,
	       "%s", "after the fade-in: written after an edge");
	svc_osd_run(EV_OSD_STEP);

	/* no edge at all: written at once after 2 x OSD_FADE_SEEK_MAX_MS */
	fake_script("scaler_den_stop_wait", one, 1u);
	fake_forget();
	EXPECT_EQ(svc_osd_select(4u), E_OK);
	svc_osd_run(EV_OSD_STEP);
	t0 = fake_now;
	for (i = 0u; i < 2u * OSD_FADE_SEEK_MAX_MS && last("osd_page_select_put") < 0; i++)
		fade_steps(1u);
	EXPECT_EQ(fake_count("osd_page_select_put"), 1u);
	EXPECT((uint16_t)(fake_now - t0) >= 2u * OSD_FADE_SEEK_MAX_MS, "%s",
	       "the seek limit, not before");
	fake_script("scaler_den_stop_wait", (const uint16_t[]){ 0u }, 1u);
	svc_osd_run(EV_OSD_STEP);

	/* lists refused: no write, the error kept */
	fake_script("osd_page_select_lists", (const uint16_t[]){ E_ARG }, 1u);
	fake_forget();
	EXPECT_EQ(svc_osd_select(5u), E_OK);
	svc_osd_run(EV_OSD_STEP);
	fade_all();
	EXPECT(last("osd_page_select_put") < 0, "%s", "refused lists: nothing written");
	fake_script("osd_page_select_lists", (const uint16_t[]){ E_OK }, 1u);
	fake_osd_shows(4u);

	/* a rebuild during the move drops it; the build moves to the row in its engine wait */
	EXPECT_EQ(svc_osd_select(5u), E_OK);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_180), E_OK);
	fake_forget();
	fade_all();
	EXPECT(last("osd_page_select_put") < 0, "%s", "a rebuild drops the move");
	fake_osd_shows(1u);
	/* the engine wait ends before the move's steps ran: it waits for the move */
	svc_osd_run(EV_OSD_STEP); /* the last page step */
	svc_osd_run(EV_TIMER);
	EXPECT_EQ(last_arg("osd_page_select_prep", 0), 5u);
	EXPECT_EQ(timer_ms(TMR_OSD), 1u);
	EXPECT(last("osd_visible") < 0, "%s", "no overlay before the move");
	svc_osd_run(EV_OSD_STEP); /* the step the build posted: the lists */
	svc_osd_run(EV_OSD_STEP); /* the write */
	svc_osd_run(EV_TIMER);
	EXPECT_EQ(fake_count("osd_page_select_put"), 1u);
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT(last("osd_visible") > last("osd_page_select_put"), "%s", "shown after the move");
}

/* the setting "Notifications" Off: a new lock shows nothing */
static void test_card_off(void)
{
	start();
	svc_osd_card(SVC_OSD_CARD_OFF);
	svc_osd_run(EV_OSD_SIGNAL);
	EXPECT(last("osd_page_open") < 0, "%s", "Notifications Off: no signal card build");
	EXPECT(last("osd_visible") < 0, "%s", "Notifications Off: the OSD stays off");
}

/* the signal card hides itself after OSD_CARD_HIDE_MS; the page stays in SRAM */
static void test_card_hide(void)
{
	start();
	svc_osd_run(EV_OSD_SIGNAL);
	settle();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT_EQ(timer_ms(TMR_OSD), 3000u); /* OSD_CARD_HIDE_MS */
	fake_forget();
	svc_osd_run(EV_TIMER);
	faded();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	EXPECT(last("osd_page_open") < 0, "%s", "hidden, no build");
}

/*
 * a new lock while a menu page is shown is ignored; while it is hidden the card takes the page,
 * and the next EV_OSD_SHOW builds the menu page again
 */
static void test_card_menu(void)
{
	start();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	fake_forget();
	svc_osd_run(EV_OSD_SIGNAL);
	EXPECT(last("osd_page_open") < 0, "%s", "a shown menu keeps its page");
	EXPECT(last("osd_visible") < 0, "%s", "a shown menu stays as it is");
	svc_osd_run(EV_OSD_HIDE);
	faded();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	svc_osd_run(EV_OSD_SIGNAL);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_SIGNAL);
	settle();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	fake_forget();
	svc_osd_run(EV_OSD_SHOW); /* the menu opens over the card: its own page again */
	EXPECT(last("osd_page_open") < 0, "%s", "the card fades out first (a fade-through)");
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_PICTURE);
	settle();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);

	/* the menu opens while the card still fades in: the card fades out, the menu page builds */
	svc_osd_run(EV_OSD_HIDE);
	faded();
	svc_osd_run(EV_OSD_SIGNAL);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	fade_steps(2u); /* the card's fade-in runs */
	fake_forget();
	svc_osd_run(EV_OSD_SHOW);
	EXPECT(last("osd_page_open") < 0, "%s", "the card fades out first");
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_PICTURE);
	settle();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
}

/*
 * the no signal card (EV_OSD_NOSIG): the signal card's setting, place and manners, no live pass; it
 * stays, looks twice a second, and each card takes the other's place
 */
#define LIVE_STEPS   40u /* (test): more steps than any live pass takes */
#define CARD_LOOK_MS 500u
#define CARD_HIDE_MS 3000u

static void test_nosig(void)
{
	uint8_t i;

	start();
	svc_osd_card(SVC_OSD_CARD_OFF);
	svc_osd_run(EV_OSD_NOSIG);
	EXPECT(last("osd_page_open") < 0, "%s", "Notifications Off: no card");
	svc_osd_card(SVC_OSD_CARD_ON);
#if SILMA_BL_PWM
	bl_lit = false;
	svc_osd_run(EV_OSD_NOSIG);
	EXPECT(last("osd_page_open") < 0, "%s", "backlight off: no card");
	bl_lit = true;
#endif
	svc_osd_run(EV_OSD_NOSIG);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_NOSIG);
	fake_forget();
	settle_nosig();
	EXPECT_EQ(last_arg("osd_page_move", 0), OSD_PG_PLACE_QUICK);
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT_EQ(timer_ms(TMR_OSD), CARD_LOOK_MS);
	for (i = 0u; i < LIVE_STEPS; i++)
		svc_osd_run(EV_OSD_STEP);
	/* fixed texts: only the card's form, the input select */
	EXPECT_EQ(last_arg("osd_page_value", 0), OSD_PG_ROW_NOSIG_HDMI);
	EXPECT_EQ(last_arg("osd_page_value", 1), OSD_PG_NOSIG_AUTO);
	EXPECT(last("osd_page_digits") < 0, "%s", "fixed texts");
	/* it stays */
	for (i = 0u; i < LIVE_STEPS; i++)
		svc_osd_run(EV_TIMER);
	faded();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	/* a picture: its signal card instead, for its time */
	svc_osd_run(EV_OSD_SIGNAL);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_SIGNAL);
	settle();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT_EQ(timer_ms(TMR_OSD), CARD_HIDE_MS);
	svc_osd_run(EV_OSD_NOSIG);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_NOSIG);
	settle_nosig();
	fake_forget();
	/* a picture that comes without its card (a glitch): the look sees it */
	shown = true;
	svc_osd_run(EV_TIMER);
	faded();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	fake_forget();
	svc_osd_run(EV_TIMER);
	EXPECT(last("osd_visible") < 0 && last("osd_page_open") < 0, "%s", "and it is over");
	shown = false;
#if SILMA_BL_PWM
	/* the panel goes dark (power saving): the card ends, the display clock may stop */
	svc_osd_run(EV_OSD_NOSIG);
	settle_nosig();
	bl_lit = false;
	EXPECT(!svc_osd_at_rest(), "%s", "the card is up");
	svc_osd_run(EV_TIMER);
	faded();
	EXPECT(svc_osd_at_rest(), "%s", "dark: at rest");
	bl_lit = true;
#endif
}

/*
 * the card that stays under a menu, the quick card and the settings reset card: it comes when they
 * went, a moment later, unless a picture came meanwhile
 */
static void test_card_again(void)
{
	start();
	/* the picture goes under a shown menu page: no card over it */
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	fake_forget();
	svc_osd_run(EV_OSD_NOSIG);
	EXPECT(last("osd_page_open") < 0, "%s", "a shown menu keeps its page");
	svc_osd_run(EV_OSD_HIDE);
	faded();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	EXPECT_EQ(timer_ms(TMR_OSD), CARD_LOOK_MS);
	svc_osd_prebuild(OSD_PG_PAGE_MENU); /* no page behind the card's back */
	EXPECT(last("osd_page_open") < 0, "%s", "nothing built yet");
	svc_osd_run(EV_TIMER);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_NOSIG);
	settle_nosig();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	/* the quick card at once, then the card again */
	EXPECT_EQ(svc_osd_quick(true), E_OK);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_QUICK);
	settle();
	EXPECT_EQ(timer_ms(TMR_OSD), KEY_QUICK_HIDE_MS);
	svc_osd_run(EV_TIMER);
	faded();
	svc_osd_run(EV_TIMER);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_NOSIG);
	settle_nosig();
	/* the refused card has the same way, and the settings reset card between */
	svc_osd_run(EV_OSD_UNSUPP);
	settle();
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_REFUSED);
	EXPECT_EQ(svc_osd_quick(false), E_OK);
	settle();
	svc_osd_quick_end();
	faded();
	svc_osd_run(EV_OSD_RESET);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_NOSIG);
	settle_nosig();
	EXPECT_EQ(last_arg("osd_page_value", 1), OSD_PG_NOSIG_RESET);
	EXPECT_EQ(timer_ms(TMR_OSD), CARD_HIDE_MS);
	svc_osd_run(EV_TIMER);
	faded();
	EXPECT_EQ(timer_ms(TMR_OSD), CARD_LOOK_MS);
	svc_osd_run(EV_TIMER);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_REFUSED);
	settle();
	/* a picture under the menu: no card after it */
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	svc_osd_run(EV_OSD_SIGNAL);
	svc_osd_run(EV_OSD_HIDE);
	faded();
	fake_forget();
	svc_osd_run(EV_TIMER);
	EXPECT(last("osd_page_open") < 0, "%s", "a picture: no card again");
	/* a key wake's card with the setting Off goes with the picture, which has none of its own
	 */
	svc_osd_card(SVC_OSD_CARD_OFF);
	svc_osd_run(EV_OSD_KEYWAKE);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_NOSIG);
	settle_nosig();
	svc_osd_run(EV_OSD_SIGNAL);
	faded();
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_NOSIG);
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
}

/*
 * the cards of the first start (svc_osd_start()): in place of the signal card, the two questions in
 * the middle, no time of their own, no other card over them, but the menu and the quick card
 */
static void test_start_cards(void)
{
	start();
	start_waits = 1u;
	svc_osd_run(EV_OSD_SIGNAL);
	EXPECT(last("osd_page_open") < 0, "%s", "the signal card stays away");
	start_waits = 0u;
	svc_osd_start(OSD_PG_PAGE_START1);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_START1);
	settle();
	EXPECT_EQ(last_arg("osd_page_move", 0), OSD_PG_PLACE_CENTRE);
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	/* a picture that goes and comes back, a refused mode: the question stays */
	fake_forget();
	svc_osd_run(EV_OSD_NOSIG);
	svc_osd_run(EV_OSD_UNSUPP);
	svc_osd_run(EV_OSD_SIGNAL);
	svc_osd_card(SVC_OSD_CARD_OFF);
	svc_osd_run(EV_OSD_SIGNAL);
	svc_osd_card(SVC_OSD_CARD_ON);
	EXPECT(last("osd_page_open") < 0 && last("osd_visible") < 0, "%s", "no other card");
	EXPECT(last("k_timer_start") < 0, "%s", "no hide time");
	svc_osd_start(OSD_PG_PAGE_START3);
	paged();
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_START3);
	EXPECT_EQ(last_arg("osd_page_move", 0), OSD_PG_PLACE_QUICK);
	/* the key it speaks of: the quick card takes the place, and the end of the card is nothing
	 */
	EXPECT_EQ(svc_osd_quick_show(), E_OK);
	paged();
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_QUICK);
	fake_forget();
	svc_osd_start(0u);
	EXPECT(last("osd_visible") < 0 && last("osd_blend") < 0, "%s", "the quick card stays");
	svc_osd_run(EV_TIMER);
	faded();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	/* nobody answers */
	svc_osd_start(OSD_PG_PAGE_START2);
	settle();
	EXPECT_EQ(last_arg("osd_page_move", 0), OSD_PG_PLACE_CENTRE);
	svc_osd_start(0u);
	faded();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	start_armed = 0u;
	svc_osd_run(EV_OSD_RESET);
	EXPECT_EQ(start_armed, 1u); /* a settings reset asks again */
}

/*
 * the no signal card names the input select, and with one input chosen it has the line about the
 * menu: its height list plays before the first frame, and a change (DDC/CI) comes with the look
 */
static void test_nosig_input(void)
{
#if SILMA_DP
	start();
	t_asked = SVC_INPUT_DP;
	svc_osd_run(EV_OSD_NOSIG);
	settle();
	EXPECT(last("osd_visible") < 0, "%s", "not before the height is right");
	EXPECT_EQ(last_arg("osd_page_value", 1), OSD_PG_INPUT_USB_C);
	EXPECT_EQ(last_arg("osd_page_edit", 0), OSD_PG_ROW_NOSIG_HINT);
	EXPECT_EQ(last_arg("osd_page_edit", 1), 0u);
	svc_osd_run(EV_OSD_STEP);
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	t_asked = SVC_INPUT_AUTO;
	svc_osd_run(EV_TIMER);
	EXPECT_EQ(last_arg("osd_page_value", 1), OSD_PG_NOSIG_AUTO);
	EXPECT_EQ(last_arg("osd_page_edit", 1), 1u);
	svc_osd_run(EV_OSD_STEP);
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
#endif
}

/*
 * the settings reset card (EV_OSD_RESET, svc_set_reset()): the no signal card in its reset form
 * whatever the setting, not with the backlight off nor over a shown menu; a later no signal card
 * shows its own form again (spec/keys/README.md "Settings reset at power-on")
 */
static void test_reset_card(void)
{
	start();
	svc_osd_card(SVC_OSD_CARD_OFF);
#if SILMA_BL_PWM
	bl_lit = false;
	svc_osd_run(EV_OSD_RESET);
	EXPECT(last("osd_page_open") < 0, "%s", "backlight off: no card");
	bl_lit = true;
#endif
	svc_osd_run(EV_OSD_RESET);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_NOSIG);
	fake_forget();
	settle_nosig();
	EXPECT_EQ(last_arg("osd_page_move", 0), OSD_PG_PLACE_QUICK);
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT_EQ(last_arg("osd_page_value", 0), OSD_PG_ROW_NOSIG_HDMI);
	EXPECT_EQ(last_arg("osd_page_value", 1), OSD_PG_NOSIG_RESET);
	EXPECT_EQ(timer_ms(TMR_OSD), CARD_HIDE_MS);
	/* the no signal card on the same built page: its own form, no new build */
	svc_osd_card(SVC_OSD_CARD_ON);
	fake_forget();
	svc_osd_run(EV_OSD_NOSIG);
	svc_osd_run(EV_OSD_STEP);
	EXPECT(last("osd_page_open") < 0, "%s", "the page stays");
	EXPECT_EQ(last_arg("osd_page_value", 1), OSD_PG_NOSIG_AUTO);
	shown = true; /* a picture, and the reset card over it */
	svc_osd_run(EV_OSD_RESET);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_page_value", 1), OSD_PG_NOSIG_RESET);
	svc_osd_run(EV_TIMER);
	faded();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	svc_osd_run(EV_TIMER); /* the look before a card comes again: there is a picture */
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	shown = false;
	/* never over a shown menu page (the menu row answers with its own value) */
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	fake_forget();
	svc_osd_run(EV_OSD_RESET);
	EXPECT(last("osd_page_open") < 0 && last("osd_page_value") < 0, "%s",
	       "a shown menu keeps its page");
}

/* the refusal facts of the display service's last decision */
static void set_refusal(uint8_t reason, uint8_t unit, uint32_t lo, uint32_t hi)
{
	struct mode_decision *d = (struct mode_decision *)svc_disp_refusal();

	d->reason = reason;
	d->unit = unit;
	d->lim_lo = lo;
	d->lim_hi = hi;
}

/*
 * the refused card (EV_OSD_UNSUPP, svc_disp: a refused new lock or mode): its page with the signal
 * card's setting, not with the backlight off nor over a shown menu; the no signal card and a
 * picture's signal card take its place (design:refusal-card)
 */
static void test_unsupp_card(void)
{
	uint8_t i;

	start();
	svc_osd_card(SVC_OSD_CARD_OFF);
	svc_osd_run(EV_OSD_UNSUPP);
	EXPECT(last("osd_page_open") < 0, "%s", "Notifications Off: no card");
	svc_osd_card(SVC_OSD_CARD_ON);
#if SILMA_BL_PWM
	bl_lit = false;
	svc_osd_run(EV_OSD_UNSUPP);
	EXPECT(last("osd_page_open") < 0, "%s", "backlight off: no card");
	bl_lit = true;
#endif
	svc_osd_run(EV_OSD_UNSUPP);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_REFUSED);
	fake_forget();
	settle();
	EXPECT_EQ(last_arg("osd_page_move", 0), OSD_PG_PLACE_QUICK);
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT_EQ(timer_ms(TMR_OSD), CARD_LOOK_MS); /* it stays */
	for (i = 0u; i < LIVE_STEPS; i++)
		svc_osd_run(EV_OSD_STEP);
	/* the pass writes the measured row and the range row, then the range row's label */
	EXPECT_EQ(last_arg("osd_page_digits", 0), OSD_PG_ROW_REFUSED_ACCEPTS);
	EXPECT_EQ(last_arg("osd_page_value", 0), OSD_PG_ROW_REFUSED_ACCEPTS);
	EXPECT_EQ(last_arg("osd_page_value", 1), OSD_PG_RANGE_REFRESH);
	/* the input goes: the no signal card instead */
	fake_forget();
	svc_osd_run(EV_OSD_NOSIG);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_NOSIG);
	settle_nosig();
	EXPECT_EQ(last_arg("osd_page_value", 0), OSD_PG_ROW_NOSIG_HDMI);
	EXPECT_EQ(last_arg("osd_page_value", 1), OSD_PG_NOSIG_AUTO);
	svc_osd_run(EV_OSD_UNSUPP);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_REFUSED);
	settle();
	/* a picture: its signal card instead */
	svc_osd_run(EV_OSD_SIGNAL);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_SIGNAL);
	settle();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	svc_osd_run(EV_TIMER);
	faded();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	/* never over a shown menu page */
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	fake_forget();
	svc_osd_run(EV_OSD_UNSUPP);
	EXPECT(last("osd_page_open") < 0, "%s", "a shown menu keeps its page");
}

/*
 * svc_osd_prebuild(): the menu page is built hidden from a cold start and after a card, once; then
 * the menu shows with no build. Not while anything shows, with the backlight off, nor over a page
 * the caller chose.
 */
static void test_prebuild(void)
{
	start();
#if SILMA_BL_PWM
	bl_lit = false;
	svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
	EXPECT(last("osd_page_open") < 0, "%s", "backlight off: not yet");
	bl_lit = true;
#endif
	svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_PICTURE);
	fake_forget();
	svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
	settle();
	svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
	EXPECT(last("osd_page_open") < 0, "%s", "built once");
	EXPECT(last("osd_visible") < 0, "%s", "and the overlay is not touched");
	/* the menu opens: no build */
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	fade_all();
	EXPECT(last("osd_page_open") < 0, "%s", "shown without a build");
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	svc_osd_run(EV_OSD_HIDE);
	faded();
	svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
	EXPECT(last("osd_page_open") < 0, "%s", "still built after a close");
	/* a card takes the page: not while it shows or fades out, then once */
	svc_osd_run(EV_OSD_SIGNAL);
	svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_SIGNAL);
	settle();
	svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
	svc_osd_run(EV_TIMER);
	fade_steps(2u);
	svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_SIGNAL);
	faded();
	svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_PICTURE);
	settle();

	/* a page chosen before: the prebuilt one gives way to it at the show */
	start();
	svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
	settle();
	svc_osd_run(EV_OSD_SHOW);
	EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_MENU);
	settle();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	svc_osd_run(EV_OSD_HIDE);
	faded();
	fake_forget();
	svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
	EXPECT(last("osd_page_open") < 0, "%s", "a chosen page stays built");

	/* a build the player refuses is not tried at every sample */
	start();
	{
		static const uint16_t bad[] = { E_ARG };

		fake_script("osd_page_open", bad, 1u);
		svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
		fake_forget();
		svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
		EXPECT(last("osd_page_open") < 0, "%s", "one try");

		/* the same after a card: the menu builds its page, never shows the card's */
		start();
		svc_osd_run(EV_OSD_SIGNAL);
		settle();
		svc_osd_run(EV_TIMER);
		faded();
		fake_script("osd_page_open", bad, 1u);
		svc_osd_prebuild(OSD_PG_PAGE_PICTURE);
		fake_forget();
		EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
		svc_osd_run(EV_OSD_SHOW);
		EXPECT_EQ(last_arg("osd_page_open", 0), OSD_PG_PAGE_PICTURE);
	}
}

/* the details page: its refresh timer runs a new pass; EV_OSD_HIDE stops the timer and the pass */
static void test_details_hide(void)
{
	uint8_t i;

	start();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_DETAILS), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	EXPECT_EQ(timer_ms(TMR_OSD), 500u); /* OSD_INFO_REFRESH_MS */
	for (i = 0u; i < 32u; i++)
		svc_osd_run(EV_OSD_STEP);
	fake_forget();
	svc_osd_run(EV_TIMER); /* refresh: a new pass and the timer again */
	EXPECT_EQ(last_arg("k_timer_start", 1), 500u);
	svc_osd_run(EV_OSD_STEP);
	fake_forget();
	svc_osd_run(EV_OSD_HIDE);
	EXPECT(last("k_timer_stop") >= 0, "%s", "the refresh timer stops");
	faded();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	fake_forget();
	for (i = 0u; i < 8u; i++)
		svc_osd_run(EV_OSD_STEP);
	EXPECT(fake_calls() == 0u, "%s", "the pass ended with the page hidden");
}

/*
 * the composed digit rows of one live pass, by menu row; its choice row (value in codes[0]); in a
 * DP build the input row after it (details page, signal card), choice 0 when the pass has none
 */
static struct osd_live_row got[OSD_PG_DIGIT_CODES];
static uint8_t got_seen[OSD_PG_DIGIT_CODES];
static struct osd_live_row got_choice;
static struct osd_live_row got_input;
static struct osd_live_row got_scan; /* the row Scan of the page Signal */

static void live_pass(uint8_t page, uint8_t card_dly, uint16_t bright)
{
	const struct osd_live_row XDATA *r;
	uint8_t n = 0u;

	memset(got_seen, 0, sizeof(got_seen));
	memset(&got_choice, 0, sizeof(got_choice));
	memset(&got_input, 0, sizeof(got_input));
	memset(&got_scan, 0, sizeof(got_scan));
	svc_osd_live_begin(page, card_dly, bright);
	svc_osd_live_part(OSD_LV_VALUES);
	svc_osd_live_part(OSD_LV_RATES);
	svc_osd_live_part(OSD_LV_DELAY);
	while ((r = svc_osd_live_row()) != NULL && n++ < OSD_PG_DIGIT_CODES) {
		EXPECT(!got_scan.choice, "%s", "the row Scan is the last one");
		if (r->choice && page == OSD_PG_PAGE_DETAILS && r->row == OSD_PG_ROW_DETAILS_SCAN) {
			got_scan = *r;
			continue;
		}
		if (r->choice && got_choice.choice) {
			EXPECT(!got_input.choice && (OSD_ROW_HAS(OSD_PG_ROW_DETAILS_INPUT) ||
						     OSD_ROW_HAS(OSD_PG_ROW_SIGNAL_INPUT) ||
						     OSD_ROW_HAS(OSD_PG_ROW_DETAILS_VRR)),
			       "%s", "a second choice row only in a stream that has one, once");
			got_input = *r;
			continue;
		}
		if (r->choice) {
			EXPECT(!got_choice.choice, "%s", "one choice row, after the digit rows");
			got_choice = *r;
			continue;
		}
		EXPECT(!got_choice.choice, "%s", "the choice row comes last");
		EXPECT(r->row < OSD_PG_DIGIT_CODES && !got_seen[r->row], "row %u once", r->row);
		if (r->row >= OSD_PG_DIGIT_CODES)
			continue;
		got[r->row] = *r;
		got_seen[r->row] = 1u;
	}
	EXPECT(!r, "%s", "the pass ends");
	EXPECT((got_scan.choice != 0u) == (page == OSD_PG_PAGE_DETAILS), "%s",
	       "the row Scan on the page Signal, on no other");
}

/* row @row of the pass is @n cells @c right-aligned in @span cells (blanks on the left) */
static void want_row(uint8_t row, uint8_t span, const uint8_t *c, uint8_t n)
{
	const struct osd_live_row *r = &got[row];
	uint8_t k;

	EXPECT(got_seen[row] && r->n == span, "row %u: %u cells", row, span);
	for (k = 0u; k < span && got_seen[row]; k++)
		EXPECT(r->codes[k] == (k < span - n ? INFO_DIGIT_BLANK : c[k - (span - n)]),
		       "row %u cell %u", row, k);
}

static void set_timing(uint16_t ha, uint16_t va, uint16_t ht, uint16_t vt, uint32_t khz,
		       uint8_t pol)
{
	memset(&svc_in, 0, sizeof(svc_in));
	svc_in.t.h_active = ha;
	svc_in.t.v_active = va;
	svc_in.t.h_total = ht;
	svc_in.t.v_total = vt;
	svc_in.t.pixel_khz = khz;
	/* the row shows the source's signs, never the measured ones (DE-made, both positive) */
	svc_in.t.polarity = VIDEO_HSYNC_POSITIVE | VIDEO_VSYNC_POSITIVE;
	svc_in.src_polarity = pol;
	svc_in.known = true;
}

/*
 * live-row composition (svc/svc_osd_live.c): runs right-aligned as a whole in the row's span,
 * OSD_SRC_DOT on the last digit of the whole part, OSD_SRC_PAD keeps the fraction's zeros, strips
 * after their run, dashes without a measured timing, the card's delay row blank while its setting
 * is Off, the choice row after the digit rows, unchanged rows come back with no codes
 */
static void test_live(void)
{
	const uint8_t s_res = OSD_PG_STRIP_DETAILS_RESOLUTION_0;
	const uint8_t s_hz = OSD_PG_STRIP_DETAILS_REFRESH_1;
	const uint8_t s_tot = OSD_PG_STRIP_DETAILS_H_V_TOTAL_0;
	const uint8_t s_bl = OSD_PG_STRIP_SYSTEM_BACKLIGHT_0;
	const uint8_t res[] = { 1, 9, 2, 0, s_res, s_res + 1u, 1, 0, 8, 0 };
	const uint8_t widest[] = { 9, 9, 9, 9, s_res, s_res + 1u, 9, 9, 9, 9 };
	/* the unit strip's cell count is the stream's (the DP stream's "Hz" strip has 3) */
	const uint8_t hz[] = { 6, 0 + OSD_PG_DIGIT_DOT, 0, 3, s_hz, s_hz + 1u, s_hz + 2u };
	const uint8_t n_hz = (uint8_t)(4u + OSD_PG_NSTRIP_DETAILS_REFRESH_1);
	const uint8_t tot[] = { 2, 0, 0, 0, s_tot, 1, 0, 0, 0 };
	const uint8_t tot5[] = { INFO_DIGIT_DASH, s_tot, 1, 0, 0, 0 };
	const uint8_t res_dash[] = { INFO_DIGIT_DASH, s_res, s_res + 1u, INFO_DIGIT_DASH };
	const uint8_t bl[] = { 7, 5, s_bl, s_bl + 1u };
	uint8_t r;
	uint8_t k;

	/* 60.03 Hz exactly: 120060 kHz / (2000 x 1000), H+ V- */
	svc_osd_live_reset();
	set_timing(1920u, 1080u, 2000u, 1000u, 120060uL, VIDEO_HSYNC_POSITIVE);
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	want_row(OSD_PG_ROW_DETAILS_RESOLUTION, OSD_PG_SPAN_DETAILS_RESOLUTION, res, sizeof(res));
	EXPECT(n_hz <= sizeof(hz), "%s", "the Hz strip fits the expected row");
	want_row(OSD_PG_ROW_DETAILS_REFRESH, OSD_PG_SPAN_DETAILS_REFRESH, hz, n_hz);
	want_row(OSD_PG_ROW_DETAILS_H_V_TOTAL, OSD_PG_SPAN_DETAILS_H_V_TOTAL, tot, sizeof(tot));
	EXPECT(got_choice.row == OSD_PG_ROW_DETAILS_POLARITY &&
		       got_choice.codes[0] == OSD_PG_POL_V_NEG,
	       "%s", "polarity H+ V-");
	for (r = 0u; r < OSD_PG_DIGIT_CODES; r++)
		for (k = 0u; got_seen[r] && k < got[r].n; k++)
			EXPECT(got[r].codes[k] < OSD_PG_DIGIT_CODES, "row %u cell %u: a code", r,
			       k);
	/* the same values again: every digit row unchanged, no codes */
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	for (r = 0u; r < OSD_PG_DIGIT_CODES; r++)
		EXPECT(!got_seen[r] || got[r].n == 0u, "row %u: no codes", r);
	/* the widest values of the resolution row fill its span; a 5-digit total shows a dash */
	set_timing(9999u, 9999u, 10000u, 1000u, 120060uL, 0u);
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	want_row(OSD_PG_ROW_DETAILS_RESOLUTION, OSD_PG_SPAN_DETAILS_RESOLUTION, widest,
		 sizeof(widest));
	want_row(OSD_PG_ROW_DETAILS_H_V_TOTAL, OSD_PG_SPAN_DETAILS_H_V_TOTAL, tot5, sizeof(tot5));
	/* no measured timing: dashes, polarity dash */
	set_timing(0u, 0u, 0u, 0u, 0uL, 0u);
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	want_row(OSD_PG_ROW_DETAILS_RESOLUTION, OSD_PG_SPAN_DETAILS_RESOLUTION, res_dash,
		 sizeof(res_dash));
	EXPECT(got_choice.row == OSD_PG_ROW_DETAILS_POLARITY &&
		       got_choice.codes[0] == OSD_PG_POL_DASH,
	       "%s", "polarity dash");
	/*
	 * a timing that is gone (svc_in.known false after EV_IN_LOST, the fields kept): dashes, not
	 * the last digits (m4-22e)
	 */
	set_timing(1920u, 1080u, 2000u, 1000u, 120060uL, VIDEO_HSYNC_POSITIVE);
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	svc_in.known = false;
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	want_row(OSD_PG_ROW_DETAILS_RESOLUTION, OSD_PG_SPAN_DETAILS_RESOLUTION, res_dash,
		 sizeof(res_dash));
	EXPECT(got_choice.row == OSD_PG_ROW_DETAILS_POLARITY &&
		       got_choice.codes[0] == OSD_PG_POL_DASH,
	       "%s", "timing gone: polarity dash");
	/* the card's delay row: all blank and the Off choice while the setting is Off */
	svc_osd_live_reset();
	set_timing(1920u, 1080u, 2000u, 1000u, 120060uL, 0u);
	live_pass(OSD_PG_PAGE_SIGNAL, 0u, 0u);
	want_row(OSD_PG_ROW_SIGNAL_SCALER_DELAY, OSD_PG_SPAN_SIGNAL_SCALER_DELAY, NULL, 0u);
	EXPECT(got_seen[OSD_PG_ROW_SIGNAL_HDMI] &&
		       got[OSD_PG_ROW_SIGNAL_HDMI].n == OSD_PG_SPAN_SIGNAL_HDMI,
	       "%s", "the HDMI row composed");
	EXPECT(got_choice.row == OSD_PG_ROW_SIGNAL_SCALER_DELAY &&
		       got_choice.codes[0] == OSD_PG_ROW_OFF,
	       "%s", "delay setting Off: the Off choice last");
	live_pass(OSD_PG_PAGE_SIGNAL, 1u, 0u);
	EXPECT(got_seen[OSD_PG_ROW_SIGNAL_SCALER_DELAY] &&
		       got[OSD_PG_ROW_SIGNAL_SCALER_DELAY].n == OSD_PG_SPAN_SIGNAL_SCALER_DELAY &&
		       got[OSD_PG_ROW_SIGNAL_SCALER_DELAY].codes[OSD_PG_SPAN_SIGNAL_SCALER_DELAY -
								 1u] != INFO_DIGIT_BLANK &&
		       got_choice.codes[0] == OSD_PG_ROW_ON,
	       "%s", "delay setting On: the On choice last");
	/* "Panel & system": the Backlight value; panel id choice */
	svc_osd_live_reset();
	live_pass(OSD_PG_PAGE_SYSTEM, 0u, 75u);
	want_row(OSD_PG_ROW_SYSTEM_BACKLIGHT, OSD_PG_SPAN_SYSTEM_BACKLIGHT, bl, sizeof(bl));
	EXPECT(got_choice.choice && got_choice.row == OSD_PG_ROW_SYSTEM_PANEL_ID, "%s",
	       "panel id choice row");
}

/*
 * the refused card's rows (design:refusal-card): the measured size, the refresh, the range row's
 * digits, then its label as the one choice row
 */
static void test_refused_rows(void)
{
	const uint8_t to = OSD_PG_STRIP_REFUSED_ACCEPTS_1;
	const uint8_t k = OSD_PG_STRIP_REFUSED_ACCEPTS_3;  /* kHz */
	const uint8_t hu = OSD_PG_STRIP_REFUSED_ACCEPTS_4; /* Hz */
	const uint8_t dot = OSD_PG_DIGIT_DOT;
	/* 23.976 Hz rounds up, 75.004 Hz down */
	const uint8_t hz[] = { 2, 3 + dot, 9, 8, to, 7, 5 + dot, 0, 0, hu, hu + 1u };
	const uint8_t khz[] = { 1, 5 + dot, 0, 0, to, k, k + 1u, k + 2u };
	const uint8_t px[] = { 0, to, 4, 0, 9, 5 };
	/* the widest range */
	const uint8_t most[] = { 6, 5, 5, 3, 5, to, 6, 5, 5, 3, 5 };
	const uint8_t dash[] = { INFO_DIGIT_DASH };
	/* 1920 x 1080 @ 100.02 Hz: 200040 kHz / (2000 x 1000) */
	const uint8_t s_x = OSD_PG_STRIP_REFUSED_RESOLUTION_0;
	const uint8_t s_hz = OSD_PG_STRIP_REFUSED_REFRESH_1;
	const uint8_t size[] = { 1, 9, 2, 0, s_x, s_x + 1u, 1, 0, 8, 0 };
	const uint8_t rate[] = { 1, 0, 0 + dot, 0, 2, s_hz, s_hz + 1u };

	EXPECT_EQ(OSD_PG_NSTRIP_REFUSED_RESOLUTION_0, 2u);
	EXPECT_EQ(OSD_PG_NSTRIP_REFUSED_REFRESH_1, 2u);
	EXPECT_EQ(OSD_PG_NSTRIP_REFUSED_ACCEPTS_1, 1u);
	EXPECT_EQ(OSD_PG_NSTRIP_REFUSED_ACCEPTS_3, 3u);
	EXPECT_EQ(OSD_PG_NSTRIP_REFUSED_ACCEPTS_4, 2u);
	EXPECT(sizeof(most) <= OSD_PG_SPAN_REFUSED_ACCEPTS, "%s", "the widest range fits");
	svc_osd_live_reset();
	set_timing(1920u, 1080u, 2000u, 1000u, 200040uL, 0u);
	set_refusal(POLICY_REASON_F_MAX, POLICY_UNIT_MHZ, 23976uL, 75004uL);
	live_pass(OSD_PG_PAGE_REFUSED, 0u, 100u);
	want_row(OSD_PG_ROW_REFUSED_RESOLUTION, OSD_PG_SPAN_REFUSED_RESOLUTION, size, sizeof(size));
	want_row(OSD_PG_ROW_REFUSED_REFRESH, OSD_PG_SPAN_REFUSED_REFRESH, rate, sizeof(rate));
	want_row(OSD_PG_ROW_REFUSED_ACCEPTS, OSD_PG_SPAN_REFUSED_ACCEPTS, hz, sizeof(hz));
	EXPECT(got_choice.row == OSD_PG_ROW_REFUSED_ACCEPTS &&
		       got_choice.codes[0] == OSD_PG_RANGE_REFRESH,
	       "%s", "the form with Hz");
	/* the same refusal again: no codes */
	live_pass(OSD_PG_PAGE_REFUSED, 0u, 100u);
	EXPECT_EQ(got[OSD_PG_ROW_REFUSED_ACCEPTS].n, 0u);
	/* a floor alone: the unit after the "-" */
	set_refusal(POLICY_REASON_HS_COUNTER, POLICY_UNIT_HZ, 15000uL, 0uL);
	live_pass(OSD_PG_PAGE_REFUSED, 0u, 100u);
	want_row(OSD_PG_ROW_REFUSED_ACCEPTS, OSD_PG_SPAN_REFUSED_ACCEPTS, khz, sizeof(khz));
	EXPECT_EQ(got_choice.codes[0], OSD_PG_RANGE_LINE);
	/* pixels and lines: whole numbers, from 0 */
	set_refusal(POLICY_REASON_HT_COUNTER, POLICY_UNIT_PX, 0uL, 4095uL);
	live_pass(OSD_PG_PAGE_REFUSED, 0u, 100u);
	want_row(OSD_PG_ROW_REFUSED_ACCEPTS, OSD_PG_SPAN_REFUSED_ACCEPTS, px, sizeof(px));
	EXPECT_EQ(got_choice.codes[0], OSD_PG_RANGE_TOTAL);
	set_refusal(POLICY_REASON_VS_COUNTER, POLICY_UNIT_LINES, 0uL, 4095uL);
	live_pass(OSD_PG_PAGE_REFUSED, 0u, 100u);
	EXPECT_EQ(got_choice.codes[0], OSD_PG_RANGE_TOTAL);
	set_refusal(POLICY_REASON_CAPTURE, POLICY_UNIT_PX, 65535uL, 65535uL);
	live_pass(OSD_PG_PAGE_REFUSED, 0u, 100u);
	want_row(OSD_PG_ROW_REFUSED_ACCEPTS, OSD_PG_SPAN_REFUSED_ACCEPTS, most, sizeof(most));
	EXPECT_EQ(got_choice.codes[0], OSD_PG_RANGE_SIZE);
	set_refusal(POLICY_REASON_CAPTURE, POLICY_UNIT_LINES, 0uL, 4095uL);
	live_pass(OSD_PG_PAGE_REFUSED, 0u, 100u);
	EXPECT_EQ(got_choice.codes[0], OSD_PG_RANGE_SIZE);
	/* no range to name: one dash, also for the band reason with its rate range */
	set_refusal(POLICY_REASON_BAND, POLICY_UNIT_MHZ, 23000uL, 75004uL);
	live_pass(OSD_PG_PAGE_REFUSED, 0u, 100u);
	want_row(OSD_PG_ROW_REFUSED_ACCEPTS, OSD_PG_SPAN_REFUSED_ACCEPTS, dash, sizeof(dash));
	EXPECT_EQ(got_choice.codes[0], OSD_PG_RANGE_TIMING);
	set_refusal(POLICY_REASON_INTERLACE, POLICY_UNIT_NONE, 0uL, 0uL);
	live_pass(OSD_PG_PAGE_REFUSED, 0u, 100u);
	EXPECT_EQ(got_choice.codes[0], OSD_PG_RANGE_TIMING);
#if SILMA_DP
	set_refusal(POLICY_REASON_CAPTURE, POLICY_UNIT_LINES, 0uL, 4095uL);
	live_pass(OSD_PG_PAGE_REFUSED, 0u, 100u);
	/* a DP link too slow for the stream: a clock, for which the card has no label */
	set_refusal(POLICY_REASON_LINK_BW, POLICY_UNIT_KHZ, 0uL, 54000uL);
	live_pass(OSD_PG_PAGE_REFUSED, 0u, 100u);
	want_row(OSD_PG_ROW_REFUSED_ACCEPTS, OSD_PG_SPAN_REFUSED_ACCEPTS, dash, sizeof(dash));
	EXPECT_EQ(got_choice.codes[0], OSD_PG_RANGE_TIMING);
#endif
	set_refusal(POLICY_REASON_F_MIN, POLICY_UNIT_MHZ, 23000uL, 75000uL);
}

/*
 * an interlaced source (spec/osd/README.md "Interlaced sources"): the record holds the lines of a
 * field, the page Signal, the signal card and the refused card show those of the picture with the
 * mark on the last digit; the row Scan says it in a word, a dash with no measured timing
 */
static void test_interlaced(void)
{
	const uint8_t s_res = OSD_PG_STRIP_DETAILS_RESOLUTION_0;
	const uint8_t i0 = OSD_PG_DIGIT_MARK, i6 = OSD_PG_DIGIT_MARK + 6u;
	const uint8_t c1080[] = { 1, 9, 2, 0, s_res, s_res + 1u, 1, 0, 8, i0 };
	const uint8_t c576[] = { 7, 2, 0, s_res, s_res + 1u, 5, 7, i6 };
	const uint8_t c540[] = { 1, 9, 2, 0, s_res, s_res + 1u, 5, 4, 0 };
	const uint8_t gone[] = { INFO_DIGIT_DASH, s_res, s_res + 1u, INFO_DIGIT_DASH };
	const uint8_t field[] = { SVC_FIELD_MAC, SVC_FIELD_CAPTURE,
				  SVC_FIELD_MAC | SVC_FIELD_FLIP };
	uint8_t i;

	/* the three pages name the strip of the row alike, so one set of cells serves them */
	EXPECT_EQ(OSD_PG_STRIP_SIGNAL_HDMI_0, s_res);
	EXPECT_EQ(OSD_PG_STRIP_REFUSED_RESOLUTION_0, s_res);
	for (i = 0u; i < ARRAY_LEN(field); i++) {
		svc_osd_live_reset();
		set_timing(1920u, 540u, 2200u, 562u, 74250uL, 0u);
		svc_in.field = field[i];
		live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
		want_row(OSD_PG_ROW_DETAILS_RESOLUTION, OSD_PG_SPAN_DETAILS_RESOLUTION, c1080,
			 sizeof(c1080));
		EXPECT_EQ(got_scan.codes[0], OSD_PG_SCAN_INTERLACED);
		svc_osd_live_reset();
		live_pass(OSD_PG_PAGE_SIGNAL, 0u, 0u);
		want_row(OSD_PG_ROW_SIGNAL_HDMI, OSD_PG_SPAN_SIGNAL_HDMI, c1080, sizeof(c1080));
		svc_osd_live_reset();
		live_pass(OSD_PG_PAGE_REFUSED, 0u, 0u);
		want_row(OSD_PG_ROW_REFUSED_RESOLUTION, OSD_PG_SPAN_REFUSED_RESOLUTION, c1080,
			 sizeof(c1080));
	}
	svc_osd_live_reset();
	set_timing(720u, 288u, 864u, 312u, 13500uL, 0u);
	svc_in.field = SVC_FIELD_MAC;
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	want_row(OSD_PG_ROW_DETAILS_RESOLUTION, OSD_PG_SPAN_DETAILS_RESOLUTION, c576, sizeof(c576));
	/* the same lines from a progressive source: as they are, no mark */
	set_timing(1920u, 540u, 2200u, 562u, 74250uL, 0u);
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	want_row(OSD_PG_ROW_DETAILS_RESOLUTION, OSD_PG_SPAN_DETAILS_RESOLUTION, c540, sizeof(c540));
	EXPECT_EQ(got_scan.codes[0], OSD_PG_SCAN_PROGRESSIVE);
	/* the timing is gone, the field fact is an old one: dashes without a mark */
	svc_in.field = SVC_FIELD_MAC;
	svc_in.known = false;
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	want_row(OSD_PG_ROW_DETAILS_RESOLUTION, OSD_PG_SPAN_DETAILS_RESOLUTION, gone, sizeof(gone));
	EXPECT_EQ(got_scan.codes[0], OSD_PG_SCAN_DASH);
}

/*
 * the row VRR of the page Signal (spec/osd/README.md "Row VRR of the page Signal"): after the
 * polarity row, what the receiver service says, a dash with no measured timing; no other page and
 * no other stream has it
 */
static void test_vrr_row(void)
{
	svc_osd_live_reset();
	set_timing(1920u, 1080u, 2200u, 1125u, 148500uL, 0u);
	t_varies = 1u;
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	if (!OSD_ROW_HAS(OSD_PG_ROW_DETAILS_VRR)) {
		EXPECT(got_input.row != OSD_PG_ROW_DETAILS_VRR || !got_input.choice, "%s",
		       "a stream without the row");
		t_varies = 0u;
		return;
	}
	EXPECT_EQ(got_choice.row, OSD_PG_ROW_DETAILS_POLARITY);
	EXPECT(got_input.choice && got_input.row == OSD_PG_ROW_DETAILS_VRR &&
		       got_input.codes[0] == OSD_PG_VRR_ON,
	       "%s", "the source varies: On");
	t_varies = 0u;
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	EXPECT(got_input.choice && got_input.codes[0] == OSD_PG_VRR_OFF, "%s", "a fixed rate: Off");
	t_varies = 1u;
	svc_in.known = false;
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	EXPECT(got_input.choice && got_input.codes[0] == OSD_PG_VRR_DASH, "%s",
	       "no measured timing: a dash");
	live_pass(OSD_PG_PAGE_SYSTEM, 0u, 75u);
	EXPECT(!got_input.choice, "%s", "About: no such row");
	live_pass(OSD_PG_PAGE_SIGNAL, 0u, 0u);
	EXPECT(!got_input.choice, "%s", "the signal card: no such row");
	t_varies = 0u;
}

/*
 * the input rows of a DP build (spec/osd/README.md "Input rows in DP builds"): the details page and
 * the signal card name the shown input in a choice row after their own one (the card: its label),
 * also with no measured timing (never a dash); the info page writes its input row at the show and
 * again at each refresh. A one-input build has none of them: no second choice row, no info page
 * timer, no value write of an absent row.
 */
static void test_inputs(void)
{
	uint16_t i; /* also the call log index (up to 512 calls) */

	if (OSD_ROW_HAS(OSD_PG_ROW_DETAILS_INPUT)) {
		/* the choice indexes of the input names are the input service's answers */
		EXPECT_EQ(SVC_NAMED_HDMI, T_INPUT_HDMI);
		EXPECT_EQ(SVC_NAMED_DP, T_INPUT_USB_C);
	}
	svc_osd_live_reset();
	set_timing(1920u, 1080u, 2200u, 1125u, 148500uL, VIDEO_HSYNC_POSITIVE);
	named_set(SVC_NAMED_DP);
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	EXPECT_EQ(got_choice.row, OSD_PG_ROW_DETAILS_POLARITY);
	if (OSD_ROW_HAS(OSD_PG_ROW_DETAILS_INPUT))
		EXPECT(got_input.choice && got_input.row == OSD_PG_ROW_DETAILS_INPUT &&
			       got_input.codes[0] == T_INPUT_USB_C,
		       "%s", "details: Input USB-C after the polarity row");
	else
		EXPECT(!got_input.choice || got_input.row == OSD_PG_ROW_DETAILS_VRR, "%s",
		       "one input: no details input row");
	named_set(SVC_NAMED_HDMI);
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	if (OSD_ROW_HAS(OSD_PG_ROW_DETAILS_INPUT))
		EXPECT(got_input.codes[0] == T_INPUT_HDMI, "%s", "details: Input HDMI");
	/* no measured timing: the polarity a dash, the input row still names the input */
	named_set(SVC_NAMED_DP);
	svc_in.known = false;
	live_pass(OSD_PG_PAGE_DETAILS, 0u, 0u);
	EXPECT_EQ(got_choice.codes[0], OSD_PG_POL_DASH);
	if (OSD_ROW_HAS(OSD_PG_ROW_DETAILS_INPUT))
		EXPECT(got_input.row == OSD_PG_ROW_DETAILS_INPUT &&
			       got_input.codes[0] == T_INPUT_USB_C,
		       "%s", "no timing: Input USB-C, not a dash");

	/* the signal card: its delay row, then its label */
	svc_osd_live_reset();
	set_timing(1920u, 1080u, 2200u, 1125u, 148500uL, 0u);
	live_pass(OSD_PG_PAGE_SIGNAL, 1u, 0u);
	EXPECT_EQ(got_choice.row, OSD_PG_ROW_SIGNAL_SCALER_DELAY);
	if (OSD_ROW_HAS(OSD_PG_ROW_SIGNAL_INPUT))
		EXPECT(got_input.choice && got_input.row == OSD_PG_ROW_SIGNAL_INPUT &&
			       got_input.codes[0] == T_INPUT_USB_C,
		       "%s", "card label USB-C after the delay row");
	else
		EXPECT(!got_input.choice, "%s", "one input: the card has no label row");
	named_set(SVC_NAMED_HDMI);
	live_pass(OSD_PG_PAGE_SIGNAL, 0u, 0u);
	if (OSD_ROW_HAS(OSD_PG_ROW_SIGNAL_INPUT))
		EXPECT(got_input.row == OSD_PG_ROW_SIGNAL_INPUT &&
			       got_input.codes[0] == T_INPUT_HDMI,
		       "%s", "card label HDMI");
	/* "Panel & system" has no input row in any build */
	live_pass(OSD_PG_PAGE_SYSTEM, 0u, 75u);
	EXPECT(!got_input.choice, "%s", "system page: no input row");

	/* the first page has no live row: nothing to refresh (its Input row is the menu's select)
	 */
	named_set(SVC_NAMED_DP);
	start();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	for (i = 0u; i < 8u; i++)
		svc_osd_run(EV_OSD_STEP);
	/* the page's own timer starts (the build's engine wait) are before the forget */
	fake_forget();
	svc_osd_run(EV_TIMER);
	EXPECT(last("osd_page_value") < 0, "%s", "the menu page: nothing to refresh");
	EXPECT_EQ(timer_ms(TMR_OSD), NO_CALL);
	named_set(SVC_NAMED_HDMI);
}

/*
 * the blend of the panel-colour windows (svc_osd_blend):
 * the style's level with type WINDOW (text opaque) or level 0; no register write before the page
 * is built, the build takes the setting
 */
static void test_blend(void)
{
	static const uint16_t turned[] = { 0u };

	start();
	fake_forget();
	svc_osd_blend(SVC_OSD_BLEND_OFF);
	EXPECT(last("osd_blend") < 0, "%s", "no write before a build");
	svc_osd_run(EV_OSD_SHOW);
	settle();
	EXPECT_EQ(last_arg("osd_blend", 0), 0u); /* the build took the setting: opaque */
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);
	fake_forget();
	svc_osd_blend(SVC_OSD_BLEND_HIGH);
	EXPECT_EQ(fake_count("osd_blend"), 1u);
	EXPECT_EQ(last_arg("osd_blend", 0), OSD_BLEND_LEVEL);
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);
	svc_osd_blend(SVC_OSD_BLEND_LOW);
	EXPECT_EQ(last_arg("osd_blend", 0), OSD_BLEND_LEVEL_LOW);
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);
	fake_forget();
	svc_osd_blend(SVC_OSD_BLEND_OFF);
	EXPECT_EQ(last_arg("osd_blend", 0), 0u);
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);
	svc_osd_blend(SVC_OSD_BLEND_HIGH);

	/* a font library turn runs: no port write, the page's fade-in ends with the new blend */
	start();
	EXPECT_EQ(svc_osd_orient(OSD_ORIENT_90), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_TIMER);
	EXPECT(last("osd_font_turn") >= 0, "%s", "the turn runs");
	fake_forget();
	svc_osd_blend(SVC_OSD_BLEND_OFF);
	EXPECT(last("osd_blend") < 0, "%s", "no window words during the turn");
	fake_script("osd_font_turn_busy", turned, 1u);
	svc_osd_run(EV_TIMER);
	fade_all();
	EXPECT_EQ(last_arg("osd_blend", 0), 0u);
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);
	svc_osd_blend(SVC_OSD_BLEND_HIGH);
}

static const uint16_t zero[] = { 0u };
static const uint16_t miss_once[] = { 1u, 0u };
static const uint16_t miss_twice[] = { 1u, 1u, 0u };

/*
 * the whole-OSD levels of the kept log: @in = falling (fade-in) or rising (fade-out), and every
 * level and overlay write of a fade pass right after a wait that saw the frame edge (no other
 * write, poll or timer start between); *@last = the last level. Return: their number.
 */
static uint16_t fade_writes(uint16_t *last_level, bool in)
{
	uint16_t prev = in ? 0x100u : 0u;
	uint16_t n = 0u;
	bool edge = false;
	int i;

	for (i = 0; i < (int)fake_calls(); i++) {
		const struct fake_call *c = fake_call_at((uint16_t)i);

		if (strcmp(c->verb, "scaler_den_stop_wait") == 0) {
			edge = true;
			continue;
		}
		if (strcmp(c->verb, "k_timer_start") == 0 || strcmp(c->verb, "k_timer_stop") == 0) {
			edge = false;
			continue;
		}
		if (strcmp(c->verb, "osd_blend") != 0 || c->arg[1] != OSD_BLEND_WHOLE)
			continue;
		EXPECT(edge, "level %u written right after a frame edge", c->arg[0]);
		EXPECT(in ? c->arg[0] < prev : c->arg[0] > prev, "level %u in order", c->arg[0]);
		prev = c->arg[0];
		n++;
	}
	*last_level = prev;
	return n;
}

#define N30_FRAME_US 33333u

/* the frames of @us a fade of @steps steps shows a level in (the last frame ends it) */
#define FADE_FRAMES(steps, us) (((steps) * OSD_FADE_STEP_MS * 1000u + (us) - 1u) / (us))

/*
 * the page fades (USER Amendment 17): the whole OSD from about video to the page's level, then
 * the card blend; every write at a frame edge (the display enable stop); a level per frame, the
 * one its time has reached; a missed edge holds the level; no frames end the fade; a key press ends
 * a fade at once; a hide fades out, then the overlay goes off
 */
static void test_fade(void)
{
	uint16_t prev = 0u;
	uint16_t n = 0u;
	uint16_t t0;

	start();
	memset(&svc_in, 0, sizeof(svc_in)); /* no input: the free-run frame period */
	svc_osd_run(EV_OSD_SHOW);
	fake_forget();
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER); /* engine wait over: the fade-in waits for a frame edge first */
	EXPECT(last("osd_visible") < 0, "%s", "the overlay waits for a frame edge");
	EXPECT(last("scaler_den_stop_wait") < 0, "%s", "no busy wait in the show's own pass");
	EXPECT_EQ(timer_ms(TMR_OSD_FADE), 0u);
	fade_steps(1u); /* the wait sees the edge: the first level, then the overlay */
	EXPECT_EQ(last_arg("scaler_den_stop_wait", 0), OSD_FADE_EDGE_WAIT_MS);
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_WHOLE);
	EXPECT(last_arg("osd_blend", 0) > OSD_BLEND_LEVEL, "%s", "the fade starts near the video");
	EXPECT(last("osd_blend") < last("osd_visible"), "%s",
	       "the level is set before the overlay");
	fade_all();
	n = fade_writes(&prev, true);
	EXPECT_EQ(n, FADE_FRAMES(OSD_FADE_IN_STEPS, OSD_FADE_FREERUN_US)); /* a level per frame */
	EXPECT_EQ(last_arg("osd_blend", 0), OSD_BLEND_LEVEL); /* the card blend at the end */
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);

	/* the fade-out: from the page's level up, then the overlay off and the card blend set */
	fake_forget();
	svc_osd_run(EV_OSD_HIDE);
	EXPECT(last("osd_blend") < 0, "%s", "the fade-out waits for a frame edge too");
	fade_steps(1u);
	prev = last_arg("osd_blend", 0);
	EXPECT(prev > OSD_BLEND_LEVEL, "%s", "the first frame already shows a change");
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_WHOLE);
	EXPECT(last("osd_visible") < 0, "%s", "the overlay stays on during the fade-out");
	fade_steps((uint8_t)(FADE_FRAMES(OSD_FADE_OUT_STEPS, OSD_FADE_FREERUN_US) - 1u));
	EXPECT(last_arg("osd_blend", 0) > prev, "%s", "the fade-out level rises");
	EXPECT(last("osd_visible") < 0, "%s", "still on before the last step");
	fade_steps(1u);
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);
	n = fade_writes(&prev, false);
	EXPECT_EQ(n, FADE_FRAMES(OSD_FADE_OUT_STEPS, OSD_FADE_FREERUN_US));
	fake_forget();
	fade_steps(1u); /* a step after the end does nothing */
	EXPECT_EQ(fake_calls(), 0u);

	/* 30 Hz input (N30): half as many levels, the same length */
	set_timing(2048u, 1536u, 2128u, 1545u, 98633u, 0u);
	fake_forget();
	svc_osd_run(EV_OSD_SHOW);
	fade_all();
	n = fade_writes(&prev, true);
	EXPECT_EQ(n, FADE_FRAMES(OSD_FADE_IN_STEPS, N30_FRAME_US));
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);
	fake_forget();
	svc_osd_run(EV_OSD_HIDE);
	fade_all();
	memset(&svc_in, 0, sizeof(svc_in));

	/* a missed edge (the wait ran out): no write in that pass, the next frame's edge serves */
	fake_forget();
	svc_osd_run(EV_OSD_SHOW);
	fade_steps(2u); /* the first level */
	fake_script("scaler_den_stop_wait", miss_once, 2u);
	fake_forget();
	fade_steps(1u);
	EXPECT(last("osd_blend") < 0, "%s", "no level without the edge");
	next_frame();
	fade_steps(1u);
	EXPECT(timer_ms(TMR_OSD_FADE) > 1u, "%s", "the found edge gives the phase again");
	/* two in a row: the search, a window in the next pass */
	fake_script("scaler_den_stop_wait", miss_twice, 3u);
	fade_steps(1u);
	next_frame();
	fade_steps(1u);
	EXPECT_EQ(timer_ms(TMR_OSD_FADE), 0u);
	fade_steps(1u);
	EXPECT(timer_ms(TMR_OSD_FADE) > 1u, "%s", "the search found it");
	fade_all();
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);
	EXPECT(fade_writes(&prev, true) > 0u, "%s", "the fade goes on after the miss");
	fake_forget();
	svc_osd_run(EV_OSD_HIDE);
	fade_all();

	/* no display frames (no edge ever): the fade ends at once after the search time */
	fake_script("scaler_den_stop_wait", one, 1u);
	fake_forget();
	svc_osd_run(EV_OSD_SHOW);
	t0 = fake_now;
	for (n = 0u; n < FADE_PASSES_MAX && last("osd_visible") < 0; n++)
		fade_steps(1u);
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);
	EXPECT(last("osd_blend") > last("scaler_den_stop_wait"), "%s", "after the last window");
	EXPECT((uint16_t)(fake_now - t0) >= OSD_FADE_SEEK_MAX_MS, "%s",
	       "not before the search time");
	EXPECT((uint16_t)(fake_now - t0) <= OSD_FADE_SEEK_MAX_MS + OSD_FADE_EDGE_WAIT_MS + 1u, "%s",
	       "within a window and a pass after it");
	fake_script("scaler_den_stop_wait", zero, 1u);

	/* a key press during a fade-in: its end state at once, the fade timer stops */
	svc_osd_run(EV_OSD_HIDE);
	fade_all();
	svc_osd_run(EV_OSD_SHOW);
	fade_steps(2u);
	fake_forget();
	EXPECT_EQ(svc_osd_place(OSD_PG_PLACE_DEFAULT), E_OK);
	EXPECT(timer_stopped(TMR_OSD_FADE), "%s", "the fade ends");
	EXPECT(fake_call_at((uint16_t)last("osd_blend"))->arg[1] == OSD_BLEND_CARD, "%s",
	       "the card blend after the key");
	fake_forget();
	fade_steps(1u); /* the step the timer would have posted: ignored */
	EXPECT(last("osd_blend") < 0, "%s", "no level after the end");

	/* a show during a fade-out: hidden first, then a new fade-in */
	svc_osd_run(EV_OSD_HIDE);
	fade_steps(2u);
	fake_forget();
	svc_osd_run(EV_OSD_SHOW);
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	fade_steps(2u);
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_WHOLE);
}

/* N30 display frames (2048x1536 at 30 Hz, set_timing below) for the fake frame model, in us */
#define N30_PHASE_US 7100u /* (test): the first fake edge, any phase */
#define XF_PLAY_MS   563u  /* (test): a state change as long as the bench's (osd3 p5b) */
#define PASS_LATE_US 1250u /* (test): the guard leaves 1.5 ms, less some drift */
#define N30_PHASES   8u    /* (test): places of a fake edge in its ms */
#define XF_NEAR_MS   1u    /* (test): an edge too near for a wait before it */
#define XF_EDGE_MS   20u   /* (test): the next edge this long after the change's end */

/*
 * fake_now moves at least @after ms on, to @before ms ahead of a fake frame edge: the search of a
 * fade beginning now would miss it in its first windows
 */
static void before_edge(uint16_t after, uint16_t before)
{
	uint32_t at = ((uint32_t)fake_now + after) * 1000u;
	uint32_t e = fake_den_t0_us;

	if (at > e)
		e += (at - e + fake_den_per_us - 1u) / fake_den_per_us * fake_den_per_us;
	fake_now = (uint16_t)(e / 1000u - before);
}

/* fake_now is at a fake frame edge (within its ms) */
static bool at_edge(void)
{
	return ((uint32_t)fake_now * 1000u + 999u - fake_den_t0_us) % fake_den_per_us < 1000u;
}

/*
 * a fade-out to the overlay off, and no pass after it (fade_all() would move the time on by
 * the last timer start for every pass left)
 */
static void out_now(void)
{
	uint8_t i;

	fake_forget();
	for (i = 0u; i < FADE_PASSES_MAX && last("osd_visible") < 0; i++)
		fade_steps(1u);
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
}

/* the first pass of a fade-in that began with the log forgotten: one wait, at the edge, shown */
static void edge_found(void)
{
	uint16_t prev;

	fade_steps(1u);
	EXPECT_EQ(fake_count("scaler_den_stop_wait"), 1u);
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT(at_edge(), "first level at %u ms: at a frame edge", fake_now);
	fade_all();
	EXPECT(fade_writes(&prev, true) >= 1u, "%s", "the fade-in's levels");
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);
}

/*
 * a fade-through's fade-in finds its first frame edge where the frames of its fade-out predict it
 * (osd3 p5c; osd3 p5b F1: the search alone missed the edges of a menu page's fade-in at
 * N30 for fade_seek_max_ms, and the page came without a fade-in): the timer fires
 * OSD_FADE_EDGE_GUARD_MS before the predicted edge, one wait sees it, the first level follows
 * (value edit and page change). The frames moved meanwhile: the prediction misses, the search
 * finds the edge. A plain fade-in soon after a fade-out predicts too; a fade whose last seen
 * edge is OSD_FADE_PREDICT_MS old or older searches from the next pass.
 */
/* a page built with the overlay off: the engine off while the glyph memory is written */
static void test_build_engine(void)
{
	static const uint16_t ran[] = { 1u };

	start();
	svc_osd_run(EV_OSD_SHOW);
	EXPECT_EQ(last_arg("osd_engine", 0), 0u);
	settle();
	EXPECT_EQ(last_arg("osd_engine", 0), 1u);
	svc_osd_run(EV_OSD_HIDE);
	fade_all();
	/* another page, hidden: the engine ran, so its start takes no two frames */
	fake_forget();
	fake_script("osd_engine_runs", ran, 1u);
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	EXPECT(last("osd_setup") < 0, "%s", "set up before");
	EXPECT(last_arg("osd_engine", 0) == 0u && last("osd_engine") < last("osd_page_open"), "%s",
	       "off before the page opens");
	svc_osd_run(EV_OSD_STEP);
	EXPECT(last_arg("osd_engine", 0) == 1u && last("osd_engine") > last("osd_page_step"), "%s",
	       "on after the last step");
	EXPECT_EQ(timer_ms(TMR_OSD), 1u);
}

static void test_xfade_edge(void)
{
	uint16_t t;

	start();
	set_timing(2048u, 1536u, 2128u, 1545u, 98633u, 0u);
	fake_den_per_us = N30_FRAME_US;
	fake_den_t0_us = N30_PHASE_US;
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);

	/* value edit on: fade-out, the list, its end XF_PLAY_MS later starts the fade-in */
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_ON), E_OK);
	out_now();
	svc_osd_run(EV_OSD_STEP);
	before_edge(XF_PLAY_MS, XF_EDGE_MS);
	fake_forget();
	svc_osd_run(EV_OSD_STEP);
	t = timer_ms(TMR_OSD_FADE);
	EXPECT(t + 1u >= XF_EDGE_MS - OSD_FADE_EDGE_GUARD_MS &&
		       t <= XF_EDGE_MS - OSD_FADE_EDGE_GUARD_MS + 1u,
	       "first wait in %u ms: guard before the predicted edge", t);
	edge_found();

	/* value edit off, the frames half a frame later after the fade-out: missed, searched */
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_OFF), E_OK);
	out_now();
	svc_osd_run(EV_OSD_STEP);
	fake_den_t0_us += N30_FRAME_US / 2u;
	before_edge(XF_PLAY_MS, XF_EDGE_MS);
	fake_forget();
	svc_osd_run(EV_OSD_STEP);
	fade_steps(1u);
	EXPECT(last("osd_visible") < 0, "%s", "the predicted wait sees no edge");
	EXPECT(timer_ms(TMR_OSD_FADE) > 0u, "%s", "one more frame predicted");
	fade_steps(1u);
	EXPECT(last("osd_visible") < 0, "%s", "nor does that one");
	EXPECT_EQ(timer_ms(TMR_OSD_FADE), 0u);
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT_EQ(last_arg("osd_blend", 1), OSD_BLEND_CARD);

	/* a state change of OSD_FADE_PREDICT_MS: the last edge seen is too old, the search */
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_ON), E_OK);
	out_now();
	svc_osd_run(EV_OSD_STEP);
	fake_now = (uint16_t)(fake_now + OSD_FADE_PREDICT_MS);
	fake_forget();
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(timer_ms(TMR_OSD_FADE), 0u);
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);

	/* the next edge just the guard away: it serves */
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_OFF), E_OK);
	out_now();
	svc_osd_run(EV_OSD_STEP);
	before_edge(XF_PLAY_MS, OSD_FADE_EDGE_GUARD_MS);
	fake_forget();
	svc_osd_run(EV_OSD_STEP);
	EXPECT(timer_ms(TMR_OSD_FADE) <= 1u, "%s", "the next pass or the one after it");
	edge_found();
	fade_all();

	/* the next edge nearer than that: the one a frame later */
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_OFF), E_OK);
	out_now();
	svc_osd_run(EV_OSD_STEP);
	before_edge(XF_PLAY_MS, XF_NEAR_MS);
	fake_forget();
	svc_osd_run(EV_OSD_STEP);
	t = timer_ms(TMR_OSD_FADE);
	EXPECT(t + OSD_FADE_EDGE_GUARD_MS >= XF_NEAR_MS + N30_FRAME_US / 1000u &&
		       t + OSD_FADE_EDGE_GUARD_MS <= XF_NEAR_MS + N30_FRAME_US / 1000u + 1u,
	       "edge in %u ms: the next frame's, first wait in %u ms", XF_NEAR_MS, t);
	edge_found();

	/* a page change: the new page's build ends XF_PLAY_MS after the fade-out, predicted */
	fake_forget();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_MENU), E_OK);
	for (t = 0u; t < FADE_PASSES_MAX && last("osd_page_shut") < 0; t++)
		fade_steps(1u);
	EXPECT(at_edge(), "the old page goes at %u ms: at a frame edge", fake_now);
	svc_osd_run(EV_OSD_STEP); /* the build starts */
	svc_osd_run(EV_OSD_STEP); /* its upload step: the engine wait */
	before_edge(XF_PLAY_MS, XF_EDGE_MS);
	fake_forget();
	svc_osd_run(EV_TIMER); /* the engine wait's end: the values are there */
	EXPECT_EQ(timer_ms(TMR_OSD_FADE), 0u);
	fake_now--; /* that pass is the first ms of the wait */
	fade_steps(1u);
	t = timer_ms(TMR_OSD_FADE);
	EXPECT(t + 1u >= XF_EDGE_MS - OSD_FADE_EDGE_GUARD_MS &&
		       t <= XF_EDGE_MS - OSD_FADE_EDGE_GUARD_MS + 1u,
	       "page change: first wait in %u ms", t);
	fade_steps(1u);
	EXPECT_EQ(fake_count("scaler_den_stop_wait"), 1u);
	EXPECT_EQ(fake_count("osd_page_unshut"), 1u);
	EXPECT(at_edge(), "the new page comes at %u ms: at a frame edge", fake_now);

	/* a plain fade-in soon after a fade-out (hidden, then shown): predicted the same way */
	svc_osd_run(EV_OSD_HIDE);
	out_now();
	before_edge(XF_PLAY_MS, XF_EDGE_MS);
	fake_forget();
	svc_osd_run(EV_OSD_SHOW);
	t = timer_ms(TMR_OSD_FADE);
	EXPECT(t + 1u >= XF_EDGE_MS - OSD_FADE_EDGE_GUARD_MS &&
		       t <= XF_EDGE_MS - OSD_FADE_EDGE_GUARD_MS + 1u,
	       "show: first wait in %u ms", t);
	edge_found();
	fake_den_per_us = 0u;
	memset(&svc_in, 0, sizeof(svc_in));
}

/* other services run this long in the pass before the OSD's wait begins */
static uint16_t pass_late_us;

/*
 * a cursor move to @row up to its put: its passes; the put must come at a fake frame edge.
 * Return: the time its first wait is set to (TMR_OSD_FADE)
 */
static uint16_t move_at_edge(uint8_t row, uint8_t passes)
{
	uint16_t wait;
	uint8_t i;

	fake_forget();
	EXPECT_EQ(svc_osd_select(row), E_OK);
	svc_osd_run(EV_OSD_STEP); /* the lists, then the timer */
	wait = timer_ms(TMR_OSD_FADE);
	fake_now = (uint16_t)(fake_now + pass_late_us / 1000u);
	fake_den_t0_us -= pass_late_us % 1000u;
	for (i = 0u; i < FADE_PASSES_MAX && last("osd_page_select_put") < 0; i++)
		fade_steps(1u);
	EXPECT_EQ(fake_count("osd_page_select_put"), 1u);
	EXPECT(i <= passes, "%u passes", i);
	EXPECT(at_edge(), "written at %u ms: at a frame edge", fake_now);
	fake_den_t0_us += pass_late_us % 1000u;
	fake_osd_shows(row);
	svc_osd_run(EV_OSD_STEP); /* posted by the put */
	return wait;
}

/*
 * a cursor move finds its frame edge where the last edge seen predicts it (osd3 p5e; osd3
 * p5d F5: the search alone missed every edge of OSD_FADE_SEEK_MAX_MS at N30 and the move was
 * written in the middle of a frame): soon after a fade and after another move one wait is
 * enough, at every phase of the key. The frames moved, or the last edge too old: the search
 * finds the edge, still no write between two edges.
 */
static void test_move_edge(void)
{
	uint8_t i;
	uint16_t t;
	uint16_t at;

	start();
	set_timing(2048u, 1536u, 2128u, 1545u, 98633u, 0u);
	fake_den_per_us = N30_FRAME_US;
	fake_den_t0_us = N30_PHASE_US;
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	fake_osd_shows(1u);
	(void)move_at_edge(4u, FADE_PASSES_MAX); /* searched: the last fade is long over */
	for (i = 0u; i < N30_FRAME_US / 1000u; i++) {
		before_edge(OSD_FADE_PREDICT_MS / 2u, i);
		t = move_at_edge((i & 1u) != 0u ? 4u : 5u, 1u);
		/* the guard before that edge, or before the next one when it is too near (1 ms) */
		at = i > OSD_FADE_EDGE_GUARD_MS ? i : (uint16_t)(i + N30_FRAME_US / 1000u);
		if (i != OSD_FADE_EDGE_GUARD_MS && i != OSD_FADE_EDGE_GUARD_MS + 1u)
			EXPECT(t + OSD_FADE_EDGE_GUARD_MS + 1u >= at &&
				       t + OSD_FADE_EDGE_GUARD_MS <= at + 1u,
			       "edge in %u ms: first wait set to %u ms", i, t);
	}
	/*
	 * other services first in the pass: one
	 * wait still sees the edge; the move between gives the phase of the edges as they are
	 */
	for (i = OSD_FADE_EDGE_GUARD_MS + 2u; i < N30_FRAME_US / 1000u; i++) {
		pass_late_us = 0u;
		before_edge(OSD_FADE_PREDICT_MS / 2u, XF_EDGE_MS);
		(void)move_at_edge(4u, 1u);
		pass_late_us = PASS_LATE_US;
		before_edge(OSD_FADE_PREDICT_MS / 2u, i);
		(void)move_at_edge(5u, 1u);
		EXPECT_EQ(last_arg("scaler_den_stop_wait", 0), OSD_FADE_EDGE_WAIT_MS);
	}
	/*
	 * so does the one for an edge just the guard away, wherever in its ms that is
	 * (9 of 16 missed edges were such ones, their wait a ms late)
	 */
	for (i = 0u; i < N30_PHASES; i++) {
		pass_late_us = 0u;
		fake_den_t0_us += 1000u / N30_PHASES;
		before_edge(OSD_FADE_PREDICT_MS / 2u, XF_EDGE_MS);
		(void)move_at_edge(4u, FADE_PASSES_MAX);
		pass_late_us = PASS_LATE_US;
		before_edge(OSD_FADE_PREDICT_MS / 2u, OSD_FADE_EDGE_GUARD_MS);
		(void)move_at_edge(5u, 1u);
	}
	pass_late_us = 0u;
	(void)move_at_edge(4u, FADE_PASSES_MAX);
	/* half a frame later: the predicted wait misses, the search goes on */
	fake_den_t0_us += N30_FRAME_US / 2u;
	before_edge(OSD_FADE_PREDICT_MS / 2u, XF_EDGE_MS);
	(void)move_at_edge(5u, FADE_PASSES_MAX);
	/* its shorter wait: the put follows in the same handler call (driver.tsv select_edge_us) */
	EXPECT_EQ(last_arg("scaler_den_stop_wait", 0), OSD_FADE_EDGE_WAIT_MS - 1u);
	before_edge(OSD_FADE_PREDICT_MS / 2u, XF_EDGE_MS);
	(void)move_at_edge(4u, 1u);
	/* the last edge too old: the search from the next pass, at every phase */
	for (i = 0u; i < N30_FRAME_US / 1000u; i++) {
		before_edge(2u * OSD_FADE_PREDICT_MS, i);
		EXPECT_EQ(move_at_edge((i & 1u) != 0u ? 4u : 5u, FADE_PASSES_MAX), 0u);
	}
	fake_den_per_us = 0u;
	memset(&svc_in, 0, sizeof(svc_in));
}

/* @ms go by on a shown page with no key: the looks at an edge come when their timer says */
static void rest_for(uint16_t ms)
{
	uint16_t to = (uint16_t)(fake_now + ms);
	uint16_t t;

	for (;;) {
		t = timer_ms(TMR_OSD_FADE);
		if (t == NO_CALL || t + 1u > (uint16_t)(to - fake_now))
			break;
		fade_steps(1u);
	}
	fake_now = to;
}

/*
 * a key after a long rest (BL-646; 8 of 40 page changes after 1.3 s of rest
 * searched their first edge and began a frame late): a shown page looks at an edge every
 * OSD_FADE_KEEP_MS, so the first edge is predicted after any rest, at every phase, one wait is
 * enough. No display frames: the looks end before the last edge is too old, the next key searches;
 * the backlight off: no wait.
 */
static void test_rest_edge(void)
{
	static const int32_t off_us[] = { 0, 12, -12 }; /* (test): the period is not exact */
	uint16_t rest;
	uint16_t n;
	uint8_t i;

	start();
	set_timing(2048u, 1536u, 2128u, 1545u, 98633u, 0u);
	fake_den_per_us = N30_FRAME_US;
	fake_den_t0_us = N30_PHASE_US;
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	fake_osd_shows(1u);
	for (i = 0u; i < 3u * N30_FRAME_US / 1000u; i++) {
		/* the same edges go on with the other period */
		fake_den_t0_us += ((uint32_t)fake_now * 1000u - fake_den_t0_us) / fake_den_per_us *
				  fake_den_per_us;
		fake_den_per_us = (uint32_t)((int32_t)N30_FRAME_US + off_us[i % 3u]);
		rest = (uint16_t)(OSD_FADE_PREDICT_MS + 100u + 37u * i);
		n = fake_count("scaler_den_stop_wait");
		rest_for(rest);
		n = (uint16_t)(fake_count("scaler_den_stop_wait") - n);
		EXPECT(n >= rest / OSD_FADE_PREDICT_MS && n <= rest / OSD_FADE_KEEP_MS,
		       "%u waits in %u ms of rest", n, rest);
		(void)move_at_edge((i & 1u) != 0u ? 4u : 5u, 1u);
		if (fake_now > 40000u) {
			/* the fake edges count from 0: no wrap of the tick in this test */
			break;
		}
	}
	EXPECT(i >= 9u, "%u keys", i);

	/* no display frames any more: a few tries, then rest without a timer */
	fake_den_per_us = 0u;
	fake_script("scaler_den_stop_wait", one, 1u);
	for (n = 0u; n < 2u * FADE_PASSES_MAX; n++) {
		rest = fake_count("k_timer_start");
		fade_steps(1u);
		if (fake_count("k_timer_start") == rest)
			break;
	}
	EXPECT(n <= (OSD_FADE_PREDICT_MS - OSD_FADE_KEEP_MS) / (N30_FRAME_US / 1000u) + 1u,
	       "%u tries", n);
	EXPECT(last("osd_visible") < 0 && last("osd_blend") < 0, "%s", "nothing written");
	fake_script("scaler_den_stop_wait", zero, 1u);
	fake_den_per_us = N30_FRAME_US;
	fake_now = (uint16_t)(fake_now + OSD_FADE_PREDICT_MS);
	EXPECT_EQ(move_at_edge(1u, FADE_PASSES_MAX), 0u);

	/* the backlight off: the display side may be powered down, no wait */
	bl_lit = false;
	n = fake_count("scaler_den_stop_wait");
	fade_steps(2u);
	EXPECT_EQ(fake_count("scaler_den_stop_wait"), n);
	bl_lit = true;
	fake_den_per_us = 0u;
	memset(&svc_in, 0, sizeof(svc_in));
}

/*
 * EV_OSD_PARK (svc_disp parked the picture): an input gap turned the overlay enable off in the
 * chip, a shown page gets it back, once and at the level it has; a hidden page, one not built
 * yet and a fade-in before its first step do not
 */
static void test_park(void)
{
	start();
	svc_osd_run(EV_OSD_PARK);
	EXPECT(last("osd_visible") < 0, "%s", "nothing built: no overlay write");
	/* svc_osd_at_rest(): the display clock may stop (spec/power/power.md P7) */
	EXPECT(svc_osd_at_rest(), "%s", "nothing built: at rest");

	svc_osd_run(EV_OSD_SHOW);
	fake_forget();
	svc_osd_run(EV_OSD_PARK);
	EXPECT(last("osd_visible") < 0, "%s", "the build runs: no overlay write");
	EXPECT(!svc_osd_at_rest(), "%s", "the build runs: not at rest");
	settle();
	EXPECT(!svc_osd_at_rest(), "%s", "a shown page: not at rest");
	fake_forget();
	svc_osd_run(EV_OSD_PARK);
	EXPECT_EQ(fake_count("osd_visible"), 1u);
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT(last("osd_blend") < 0 && last("k_timer_start") < 0, "%s", "no fade, no level");

	/* during a fade-out: on again at its level, the fade still ends hidden */
	svc_osd_run(EV_OSD_HIDE);
	fade_steps(2u);
	fake_forget();
	svc_osd_run(EV_OSD_PARK);
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	EXPECT(!svc_osd_at_rest(), "%s", "the fade-out runs: not at rest");
	fade_all();
	EXPECT_EQ(last_arg("osd_visible", 0), 0u);
	EXPECT(svc_osd_at_rest(), "%s", "hidden: at rest");

	/* hidden: stays hidden */
	fake_forget();
	svc_osd_run(EV_OSD_PARK);
	EXPECT(last("osd_visible") < 0, "%s", "hidden: no overlay write");

	/* a fade-in: its own first step turns the overlay on, after that the event does */
	svc_osd_run(EV_OSD_SHOW);
	fake_forget();
	svc_osd_run(EV_OSD_PARK);
	EXPECT(last("osd_visible") < 0, "%s", "before the first step: not at the old level");
	fade_steps(1u);
	fake_forget();
	svc_osd_run(EV_OSD_PARK);
	EXPECT_EQ(last_arg("osd_visible", 0), 1u);
	fade_all();
}

/* a ramp without display frames: the ms from step to step (OSD_RAMP_HOLD_MS of svc_osd.c) */
#define RAMP_HOLD_MS 75u

/*
 * a brightness ramp (spec/backlight.md BLD.RAMP) takes one step per display frame, after its edge:
 * alone (no OSD), during a fade, over a key that ends the fade, over a cursor move, without
 * display frames; a new goal during a ramp starts nothing again, and after the last step the
 * timer is not started again
 */
static void test_ramp(void)
{
	static const uint16_t no_edge[] = { 1u };
	static const uint16_t edge[] = { 0u };
	uint16_t t;
	uint8_t i;

	/* no page built: the search, then a step at each frame edge */
	start();
	set_timing(2048u, 1536u, 2128u, 1545u, 98633u, 0u);
	fake_den_per_us = N30_FRAME_US;
	fake_den_t0_us = N30_PHASE_US;
	fake_forget();
	ramp_post(5u);
	EXPECT_EQ(timer_ms(TMR_OSD_FADE), 0u);
	EXPECT_EQ(ramp_steps, 0u);
	for (i = 0u; i < FADE_PASSES_MAX && !at_edge(); i++)
		fade_steps(1u);
	for (i = ramp_left; i != 0u; i--) {
		unsigned int was = ramp_steps;

		fade_steps(1u);
		EXPECT_EQ(ramp_steps, was + 1u);
		EXPECT(at_edge(), "step %u at %u ms: at a frame edge", was, fake_now);
	}
	EXPECT_EQ(ramp_left, 0u);
	i = (uint8_t)ramp_steps;
	fake_forget();
	fade_steps(2u);
	EXPECT_EQ(ramp_steps, i);
	EXPECT_EQ(fake_calls(), 0u);

	/* soon after: predicted; a second goal leaves the running timer alone */
	fake_forget();
	ramp_post(4u);
	EXPECT(timer_ms(TMR_OSD_FADE) > 1u, "%s", "the first edge is predicted");
	fade_steps(1u);
	EXPECT(at_edge() && ramp_steps == 1u, "%s", "the first step at an edge");
	fake_forget();
	svc_osd_run(EV_OSD_RAMP);
	EXPECT_EQ(fake_calls(), 0u);
	EXPECT_EQ(ramp_steps, 2u);
	fade_all();
	EXPECT_EQ(ramp_left, 0u);

	/* a fade-in has the timer: a step per fade edge, the ramp goes on after the fade */
	svc_osd_run(EV_OSD_SHOW);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	fake_forget();
	ramp_post(12u);
	EXPECT_EQ(fake_calls(), 0u);
	for (i = 0u; i < FADE_PASSES_MAX && last_arg("osd_blend", 1) != OSD_BLEND_CARD; i++)
		fade_steps(1u);
	EXPECT(ramp_steps > 1u && ramp_left > 1u, "%u steps during the fade", ramp_steps);
	fade_all();
	EXPECT_EQ(ramp_left, 0u);

	/* a key press ends a fade and stops its timer: the ramp starts it again */
	svc_osd_run(EV_OSD_HIDE);
	ramp_post(8u);
	fade_steps(2u);
	fake_forget();
	svc_osd_key();
	EXPECT(last("k_timer_start") > last("k_timer_stop"), "%s", "the timer runs on");
	EXPECT(timer_ms(TMR_OSD_FADE) != NO_CALL, "%s", "the fade timer, for the ramp");
	fade_all();
	EXPECT_EQ(ramp_left, 0u);
	fake_den_per_us = 0u;

	/* a cursor move has the timer until its write; the ramp goes on after it */
	start();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	fake_osd_shows(1u);
	EXPECT_EQ(svc_osd_select(2u), E_OK);
	svc_osd_run(EV_OSD_STEP);
	fake_forget();
	ramp_post(4u);
	EXPECT_EQ(fake_calls(), 0u);
	fade_steps(1u);
	EXPECT_EQ(fake_count("osd_page_select_put"), 1u);
	EXPECT_EQ(ramp_steps, 0u);
	EXPECT(timer_ms(TMR_OSD_FADE) <= N30_FRAME_US / 1000u + 1u, "%s",
	       "the ramp's next edge in a frame at most");
	fade_all();
	EXPECT_EQ(ramp_left, 0u);

	/* the backlight off: no wait on the display side, the ramp's last step at once */
	start();
	ramp_post(1u);
	bl_lit = false;
	fake_forget();
	fade_steps(1u);
	EXPECT(last("scaler_den_stop_wait") < 0, "%s", "no edge wait");
	EXPECT_EQ(ramp_steps, 1u);
	bl_lit = true;

	/* a wait that ends before the edge: no step, the next frame's has it */
	start();
	ramp_post(4u);
	fade_steps(1u);
	EXPECT_EQ(ramp_steps, 1u);
	fake_script("scaler_den_stop_wait", no_edge, 1u);
	fade_steps(1u);
	EXPECT_EQ(ramp_steps, 1u);
	next_frame();
	fake_script("scaler_den_stop_wait", edge, 1u);
	fade_steps(1u);
	EXPECT_EQ(ramp_steps, 2u);

	/* 30 Hz, the first edge missed whole: no step before the second one, 60 ms after the start
	 */
	start();
	fake_script("scaler_den_stop_wait", no_edge, 1u);
	t = fake_now;
	ramp_post(3u);
	while ((uint16_t)(fake_now - t) < 60u)
		fade_steps(1u);
	EXPECT_EQ(ramp_steps, 0u);
	fake_script("scaler_den_stop_wait", edge, 1u);
	fade_steps(1u);
	EXPECT_EQ(ramp_steps, 1u);

	/* no display frames: a step every RAMP_HOLD_MS, the ramp ends by its time */
	start();
	fake_script("scaler_den_stop_wait", no_edge, 1u);
	t = fake_now;
	ramp_post(3u);
	for (i = 1u; i <= 3u; i++) {
		while (ramp_steps < i && (uint16_t)(fake_now - t) < 2u * RAMP_HOLD_MS) {
			EXPECT_EQ(timer_ms(TMR_OSD_FADE), 0u);
			fade_steps(1u);
		}
		EXPECT_EQ(ramp_steps, i);
		EXPECT((uint16_t)(fake_now - t) >= RAMP_HOLD_MS &&
			       (uint16_t)(fake_now - t) < RAMP_HOLD_MS + 2u * OSD_FADE_EDGE_WAIT_MS,
		       "step %u after %u ms", i, (uint16_t)(fake_now - t));
		t = fake_now;
	}
	EXPECT_EQ(ramp_left, 0u);
	fake_script("scaler_den_stop_wait", edge, 1u);
	memset(&svc_in, 0, sizeof(svc_in));
}

/* forget the log but the last start of the fade timer, which fade_steps() reads */
static void forget_calls(void)
{
	uint16_t ms = timer_ms(TMR_OSD_FADE);

	fake_forget();
	if (ms != NO_CALL)
		k_timer_start(TMR_OSD_FADE, ms);
}

static void glide_shown(void)
{
	start();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	settle();
	fake_forget();
}

/*
 * the slider glide (spec/osd/README.md "Slider glide"): a new value's fill end takes its steps
 * right after display enable stops, as many as the time since the last ones asks for, so its
 * length is the same at 60 and 30 Hz; nothing to move starts no timer; an overlay or a backlight
 * that is off and missing display frames end it at once; a fade, a cursor move and a brightness
 * ramp share the timer with it
 */
static void test_glide(void)
{
	static const uint16_t moving[] = { 1u };
	static const uint16_t still[] = { 0u };
	static const uint16_t no_edge[] = { 1u };
	static const uint16_t edge[] = { 0u };
	static const uint16_t per_us[] = { N30_FRAME_US / 2u, N30_FRAME_US };
	uint16_t sum;
	uint16_t t0;
	uint8_t hz;
	uint8_t i;

	/* a value that moves no fill end (or the same value): asked, no timer */
	glide_shown();
	fake_script("osd_page_bars", still, 1u);
	EXPECT_EQ(osd_value(1u, 40u), E_OK);
	EXPECT_EQ(last_arg("osd_page_bars", 0), 0u);
	EXPECT(timer_ms(TMR_OSD_FADE) == NO_CALL, "%s", "nothing to move: no timer");

	/* one frame after the other: a step (16 ms) per frame at 60 Hz, two at 30 Hz */
	for (hz = 0u; hz < 2u; hz++) {
		glide_shown();
		set_timing(2048u, 1536u, 2128u, 1545u, hz == 0u ? 197266u : 98633u, 0u);
		fake_den_per_us = per_us[hz];
		fake_den_t0_us = N30_PHASE_US;
		fake_script("osd_page_bars", moving, 1u);
		EXPECT_EQ(osd_value(1u, 40u), E_OK);
		sum = 0u;
		t0 = fake_now;
		for (i = 0u; i < 2u * FADE_PASSES_MAX && sum < 12u; i++) {
			forget_calls();
			fade_steps(1u);
			if (last("osd_page_bars") < 0)
				continue;
			EXPECT(at_edge(), "glide step at %u ms: at a frame edge", fake_now);
			/* the first frame one step, then the steps of one frame's time */
			EXPECT(last_arg("osd_page_bars", 0) == (sum == 0u ? 1u : 1u + hz),
			       "%u steps in one frame", last_arg("osd_page_bars", 0));
			if (sum == 0u)
				t0 = fake_now;
			sum = (uint16_t)(sum + last_arg("osd_page_bars", 0));
		}
		t0 = (uint16_t)(fake_now - t0);
		EXPECT(sum >= 12u && t0 + 2u * OSD_PG_GLIDE_MS >= sum * OSD_PG_GLIDE_MS &&
			       t0 <= (sum + 3u) * OSD_PG_GLIDE_MS,
		       "%u steps in %u ms", sum, t0);
		/* another value on the way: the timer that runs is left alone */
		fake_forget();
		EXPECT_EQ(osd_value(1u, 60u), E_OK);
		EXPECT(timer_ms(TMR_OSD_FADE) == NO_CALL, "%s", "a glide that runs goes on");
		/* the last step: the next event finds nothing to do */
		fake_script("osd_page_bars", still, 1u);
		fade_all();
		fake_forget();
		fade_steps(2u);
		EXPECT(last("osd_page_bars") < 0, "%s", "no step");
		EXPECT(at_rest(), "%s", "only the look at a later edge");
	}
	fake_den_per_us = 0u;

	/* a brightness ramp at the same time: both take their steps at every edge */
	glide_shown();
	fake_script("osd_page_bars", moving, 1u);
	EXPECT_EQ(osd_value(1u, 40u), E_OK);
	ramp_post(6u);
	forget_calls();
	fade_steps(4u);
	EXPECT(ramp_steps >= 3u && fake_count("osd_page_bars") >= 3u, "%u ramp, %u glide steps",
	       ramp_steps, fake_count("osd_page_bars"));
	fade_all();
	fake_script("osd_page_bars", still, 1u);
	fade_all();
	EXPECT_EQ(ramp_left, 0u);

	/* a glide began, then the page fades out: no step shares a fade's edge, it ends hidden */
	glide_shown();
	fake_script("osd_page_bars", moving, 1u);
	EXPECT_EQ(osd_value(1u, 40u), E_OK);
	fade_steps(2u);
	svc_osd_run(EV_OSD_HIDE);
	forget_calls();
	for (i = 0u; i < FADE_PASSES_MAX && last_arg("osd_visible", 0) != 0u; i++) {
		EXPECT(last("osd_page_bars") < 0, "%s", "the fade-out has the edges");
		fade_steps(1u);
	}
	fake_script("osd_page_bars", still, 1u);
	fade_all();
	EXPECT_EQ(last_arg("osd_page_bars", 0), OSD_PAGE_BARS_JUMP);

	/* a key value during a fade-in ends the fade: the glide runs from there */
	start();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	fade_steps(2u);
	fake_script("osd_page_bars", moving, 1u);
	EXPECT_EQ(osd_value(1u, 40u), E_OK);
	forget_calls();
	for (i = 0u; i < FADE_PASSES_MAX && last_arg("osd_blend", 1) != OSD_BLEND_CARD; i++)
		fade_steps(1u);
	EXPECT(fake_count("osd_page_bars") > 1u, "%s", "steps during the fade");
	fade_steps(2u);
	forget_calls();
	fade_steps(4u);
	EXPECT(last("osd_blend") < 0 && fake_count("osd_page_bars") >= 3u, "%s",
	       "the glide goes on after the fade");
	fake_script("osd_page_bars", still, 1u);
	fade_all();

	/* the menu's values for a page that fades in: the bars open in place, the fade goes on */
	start();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	svc_osd_run(EV_OSD_STEP);
	svc_osd_run(EV_TIMER);
	fade_steps(2u);
	fake_script("osd_page_bars", still, 1u);
	forget_calls();
	EXPECT_EQ(svc_osd_redraw_value(1u, 40u), E_OK);
	EXPECT_EQ(last_arg("osd_page_bars", 0), OSD_PAGE_BARS_JUMP);
	EXPECT(!timer_stopped(TMR_OSD_FADE), "%s", "a redraw leaves the fade running");
	fade_all();

	/* the overlay off: no glide, the fill end jumps */
	glide_shown();
	svc_osd_run(EV_OSD_HIDE);
	faded();
	fake_forget();
	EXPECT_EQ(osd_value(1u, 40u), E_OK);
	EXPECT_EQ(last_arg("osd_page_bars", 0), OSD_PAGE_BARS_JUMP);
	EXPECT(last("k_timer_start") < 0, "%s", "hidden: no timer");

#if SILMA_BL_PWM
	/* the backlight goes off on the way: all the way at once, no wait on the display side */
	glide_shown();
	fake_script("osd_page_bars", moving, 1u);
	EXPECT_EQ(osd_value(1u, 40u), E_OK);
	fake_script("osd_page_bars", still, 1u);
	bl_lit = false;
	forget_calls();
	fade_steps(1u);
	EXPECT(last("scaler_den_stop_wait") < 0, "%s", "no edge wait");
	EXPECT_EQ(last_arg("osd_page_bars", 0), OSD_PAGE_BARS_JUMP);
	bl_lit = true;
#endif

	/* no display frames: the search runs to its limit, then the fill end jumps */
	glide_shown();
	fake_script("osd_page_bars", moving, 1u);
	EXPECT_EQ(osd_value(1u, 40u), E_OK);
	fake_script("osd_page_bars", still, 1u);
	fake_script("scaler_den_stop_wait", no_edge, 1u);
	fake_forget();
	t0 = fake_now;
	for (i = 0u; i < 4u * FADE_PASSES_MAX && last("osd_page_bars") < 0; i++) {
		forget_calls();
		fade_steps(1u);
	}
	EXPECT_EQ(last_arg("osd_page_bars", 0), OSD_PAGE_BARS_JUMP);
	EXPECT((uint16_t)(fake_now - t0) <= OSD_FADE_SEEK_MAX_MS + 10u, "after %u ms",
	       (uint16_t)(fake_now - t0));
	fake_script("scaler_den_stop_wait", edge, 1u);
	memset(&svc_in, 0, sizeof(svc_in));
}

/* the ms a viewer rests on a row before its bottom line comes (svc_osd.c OSD_LINE_REST_MS) */
#define LINE_REST_MS 250u

/*
 * the viewer rests on the row the shown page has: the timer, then the two tiles of its text, one a
 * step; it is ready then and waits for the next frame edge
 */
static void line_made(void)
{
	fake_script("osd_page_line", (const uint16_t[]){ OSD_LINE_NEW }, 1u);
	fake_script("osd_line_step", (const uint16_t[]){ 0u, 1u }, 2u);
	svc_osd_run(EV_TIMER);
	EXPECT(last("osd_line_step") < 0, "%s", "the timer's handler makes no tile");
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(fake_count("osd_line_step"), 1u);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(fake_count("osd_line_step"), 2u);
	EXPECT(last("osd_line_put") < 0, "%s", "not before a frame edge");
}

/* a menu page shown with its bottom line on */
static void line_shown(void)
{
	start();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	svc_osd_run(EV_OSD_SHOW);
	fake_osd_shows(1u);
	settle();
	fake_forget();
	line_made();
	fade_steps(3u);
	EXPECT(fake_count("osd_line_put") == 1u && last_arg("osd_line_put", 0) == 1u, "%s", "on");
	fake_forget();
}

/*
 * the bottom line of a menu page (spec/osd/STYLE.md "Bottom line"): the page shows without it and
 * waits for nothing; it comes when the viewer rests on a row, all at once at a frame edge; it goes
 * with the cursor, with a choice that has another text and into another state, never on its own
 */
static void test_line(void)
{
	uint8_t both;
	uint8_t i;

	start();
	EXPECT_EQ(svc_osd_page(OSD_PG_PAGE_PICTURE), E_OK);
	EXPECT(timer_ms(TMR_OSD) == NO_CALL, "%s", "hidden: nobody reads a row");
	svc_osd_run(EV_OSD_SHOW);
	fake_osd_shows(1u);
	settle();
	EXPECT(last("osd_visible") >= 0 && last("osd_line_step") < 0, "%s", "the page first");
	EXPECT_EQ(timer_ms(TMR_OSD), LINE_REST_MS);

	/* a row without a text: nothing more */
	fake_forget();
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_OSD_STEP);
	EXPECT(fake_count("osd_page_line") == 1u && last("osd_line_step") < 0 &&
		       timer_ms(TMR_OSD) == NO_CALL,
	       "%s", "no text");

	/* the line goes while a slider glides: never both in the handler call of one edge */
	line_shown();
	fake_script("osd_page_bars", (const uint16_t[]){ 1u }, 1u);
	EXPECT_EQ(osd_value(1u, 40u), E_OK);
	EXPECT_EQ(svc_osd_select(2u), E_OK);
	both = 0u;
	for (i = 0u; i < 8u; i++) {
		forget_calls();
		fade_steps(1u);
		if (last("osd_line_put") >= 0)
			both |= last("osd_page_bars") >= 0 ? 2u : 1u;
		else if (last("osd_page_bars") >= 0 && both == 1u)
			both |= 4u;
	}
	EXPECT(both == 5u, "line, then glide: %u", both);
	fake_script("osd_page_bars", (const uint16_t[]){ 0u }, 1u);
	fade_all();

	/* the cursor goes on while the tiles are made: no more of them, the new row's in its time
	 */
	line_shown();
	fake_script("osd_page_line", (const uint16_t[]){ OSD_LINE_NEW }, 1u);
	EXPECT_EQ(svc_osd_select(2u), E_OK);
	svc_osd_run(EV_OSD_STEP);
	fade_steps(3u);
	EXPECT_EQ(last_arg("osd_line_put", 0), 0u);
	EXPECT(last("osd_line_put") > last("osd_page_select_put"), "%s", "with the cursor");
	EXPECT_EQ(timer_ms(TMR_OSD), LINE_REST_MS);
	svc_osd_run(EV_OSD_STEP);
	fake_forget();
	fake_script("osd_page_line", (const uint16_t[]){ OSD_LINE_NEW }, 1u);
	svc_osd_run(EV_TIMER);
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(fake_count("osd_line_step"), 1u);
	EXPECT_EQ(svc_osd_select(3u), E_OK);
	svc_osd_run(EV_OSD_STEP);
	fade_steps(3u);
	svc_osd_run(EV_OSD_STEP);
	EXPECT(fake_count("osd_line_step") == 1u && last("osd_line_put") < 0, "%s",
	       "the row left: its text is dropped");
	EXPECT_EQ(timer_ms(TMR_OSD), LINE_REST_MS);

	/* the text is in the glyph slots already: on at the next edge without a tile */
	fake_forget();
	fake_script("osd_page_line", (const uint16_t[]){ OSD_LINE_SAME }, 1u);
	svc_osd_run(EV_TIMER);
	fade_steps(3u);
	EXPECT(last("osd_line_step") < 0 && last_arg("osd_line_put", 0) == 1u, "%s", "the same");

	/* a value: the line stays with its text, goes when the choice has another one */
	fake_forget();
	fake_script("osd_page_line", (const uint16_t[]){ OSD_LINE_SAME }, 1u);
	EXPECT_EQ(osd_value(1u, 40u), E_OK);
	fade_steps(2u);
	EXPECT(last("osd_line_put") < 0 && timer_ms(TMR_OSD) == NO_CALL, "%s", "it stays");
	fake_script("osd_page_line", (const uint16_t[]){ OSD_LINE_NEW }, 1u);
	EXPECT_EQ(osd_value(1u, 41u), E_OK);
	fade_steps(2u);
	EXPECT_EQ(last_arg("osd_line_put", 0), 0u);
	EXPECT_EQ(timer_ms(TMR_OSD), LINE_REST_MS);

	/* another state of the page: off once the page is hidden, before the list plays */
	line_shown();
	EXPECT_EQ(osd_edit(1u, SVC_OSD_EDIT_ON), E_OK);
	EXPECT(last("osd_line_put") < 0, "%s", "it fades out with the page");
	fade_all();
	svc_osd_run(EV_OSD_STEP);
	EXPECT_EQ(last_arg("osd_line_put", 0), 0u);
	EXPECT(first("osd_line_put") < first("osd_page_edit"), "%s", "before the list");

	/* the menu goes while the tiles are made: no more of them */
	line_shown();
	fake_script("osd_page_line", (const uint16_t[]){ OSD_LINE_NEW, OSD_LINE_NEW }, 2u);
	EXPECT_EQ(osd_value(1u, 42u), E_OK);
	fade_steps(2u);
	svc_osd_run(EV_TIMER);
	fake_forget();
	svc_osd_run(EV_OSD_HIDE);
	svc_osd_run(EV_OSD_STEP);
	fade_all();
	EXPECT(last("osd_line_step") < 0 && last("osd_line_put") < 0, "%s", "hidden: none");

	/* a pressed row while the line waits for its edge: both come */
	line_shown();
	fake_script("osd_page_line", (const uint16_t[]){ OSD_LINE_NEW }, 1u);
	EXPECT_EQ(osd_value(1u, 43u), E_OK);
	svc_osd_press(1u);
	fade_steps(3u);
	EXPECT(last_arg("osd_page_press", 0) == 1u && last_arg("osd_line_put", 0) == 0u, "%s",
	       "the press and the line");
}

int main(void)
{
	test_line();
	test_quick();
	test_quick_menu();
	test_place();
	test_card_place();
	test_load_late();
	test_load_pass();
	test_orient();
	test_choice();
	test_turn();
	test_turn_edit();
	test_details_hide();
	EXPECT(OSD_CARD_DEFAULT, "%s", "the signal card is on at boot in every build");
	test_card_dly();
	test_card_hide();
	test_card_menu();
	test_nosig();
	test_reset_card();
	test_card_again();
	test_nosig_input();
	test_start_cards();
	set_refusal(POLICY_REASON_F_MIN, POLICY_UNIT_MHZ, 23000uL, 75000uL);
	test_unsupp_card();
	test_refused_rows();
	test_prebuild();
	test_card_off();
	test_compact();
	test_select();
	test_move();
	test_live();
	test_inputs();
	test_vrr_row();
	test_interlaced();
	test_fade();
	test_xfade();
	test_build_engine();
	test_xfade_edge();
	test_move_edge();
	test_rest_edge();
	test_park();
	test_pagechange();
	test_press();
	test_ramp();
	test_glide();
	test_blend();
	return expect_summary(SILMA_DP    ? "test_svc_osd (DEBUG DP)" :
			      SILMA_DEBUG ? "test_svc_osd (DEBUG)" :
					    "test_svc_osd");
}
