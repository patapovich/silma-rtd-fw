// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the display path service (svc/svc_disp.c) against the fake verbs of
 * tests/host/fake_ip: boot -> picture -> loss -> return of the same timing (fast path, no DPLL
 * change), and the failure routes of a handover. The N30 bench mode: 2048x1536, H 2128, V
 * 1545, 98.63 MHz.
 */
#include <string.h>
#include "ip/colour/colour_range.h"
#include "ip/colour/colour_contrast.h"
#include "ip/colour/colour_presets.h"
#include "ip/colour/colour_sharp.h"
#include "ip/colour/colour_srgb.h"
#include "ip/colour/contrast.h"
#include "ip/colour/sathue.h"
#include "ip/colour/srgb.h"
#include "ip/colour/csc.h"
#include "ip/colour/colour_dither.h"
#include "ip/osd/osd_tables.h" /* OSD_FIX_GLOBAL_VOFF */
#include "lib/disp_tune.h"
#include "lib/settings_values.h"
#include "lib/mode_policy.h"
#include "lib/long_div.h"
#include "lib/work_arena.h"
#include "lib/panel.h" /* panel: the window starts */
#include "svc/svc.h"
#include "svc/svc_vrr.h"
#include "ip/dp_rx/dp_rx.h"
#include "svc/svc_disp_dbg.h"
#include "tests/host/expect.h"
#include "tests/host/fake_ip/fake_ip.h"
#include "tests/host/policy_vector.h"
#include "tests/host/policy_vectors.h"

#define T_H_TOTAL      2128u
#define T_V_TOTAL      1545u
#define T_H_ACTIVE     2048u
#define T_V_ACTIVE     1536u
#define T_H_START      71u
#define T_V_START      6u
#define T_PCLK_KHZ     98633u
#define T_H_PERIOD_N60 946u /* N60 line period, N30 totals */

#define ARRAY_SIZE(a)   (sizeof(a) / sizeof((a)[0]))
#define EXPECT_EQ(a, b) EXPECT((a) == (b), "%s == %s", #a, #b)

static const uint16_t one[] = { 1u };

/* the backlight as svc_panel_bl_lit() gives it (the fake's weak one says lit) */
static bool bl_lit = true;

/* the image's data of the panel are bad (svc/svc_panel_data.c) */
static uint8_t no_panel;

uint8_t svc_panel_none(void)
{
	return no_panel;
}

bool svc_panel_bl_lit(void)
{
	return bl_lit;
}

/*
 * svc_disp_run(), then the decision steps the service posts to itself (EV_DISP_PLAN, one per
 * kernel pass on the chip) until none is pending
 */
/*
 * an EV_TIMER here comes after the longest frame wait of a tune (three frames of 20 Hz), so one
 * ends it without frame starts; test_tune_frames() plays the starts
 */
#define PAST_FRAMES_MS 160u

static unsigned int n_steps; /* plan steps disp_run() ran */

static void disp_run(uint8_t ev)
{
	fake_plan_due = false;
	if (ev == EV_TIMER)
		fake_now = (uint16_t)(fake_now + PAST_FRAMES_MS);
	svc_disp_run(ev);
	while (fake_plan_due) {
		fake_plan_due = false;
		n_steps++;
		svc_disp_run(EV_DISP_PLAN);
	}
}

/*
 * the panel's answer to EV_DISP_STREAM: the stream is written; the fine tune of a new DPLL code
 * (region counts) is run to its end with the fake counts (0 by default: refused, the code stays)
 */
static void stream_ok(void)
{
	uint16_t mark = fake_calls();

	svc_stream.err = E_OK;
	disp_run(EV_PNL_STREAM_OK);
	if (fake_find("measure_region_start", mark) >= 0)
		disp_run(EV_TIMER);
}

#define FAKE_CALLS_CMP 512u
static uint8_t field_told; /* SVC_FIELD_* of the published timing */

/* svc_hdmi's part: publish the N30 timing */

static void publish(void)
{
	memset(&svc_in, 0, sizeof(svc_in));
	svc_in.pixel_rep = POLICY_PIXEL_REP_NONE;
	svc_in.field = field_told;
	svc_in.t.h_total = T_H_TOTAL;
	svc_in.t.v_total = T_V_TOTAL;
	svc_in.t.h_active = T_H_ACTIVE;
	svc_in.t.v_active = T_V_ACTIVE;
	svc_in.t.pixel_khz = T_PCLK_KHZ;
	svc_in.w.h_start = T_H_START;
	svc_in.w.h_end = T_H_START + T_H_ACTIVE - 1u;
	svc_in.w.v_start = T_V_START;
	svc_in.w.v_end = T_V_START + T_V_ACTIVE - 1u;
}

/* the newest call of a verb, NULL when none since @from */
static const struct fake_call *last(const char *verb, uint16_t from)
{
	int i = fake_find(verb, from);
	int j = i;

	while (j >= 0) {
		i = j;
		j = fake_find(verb, (uint16_t)(i + 1));
	}
	return i < 0 ? NULL : fake_call_at((uint16_t)i);
}

/* tell whether @ev went to @svc since the last reset */
/* the service @svc got @ev since call @from */
static bool posted(uint8_t svc, uint8_t ev, uint16_t from)
{
	int i = fake_find("k_post", from);

	while (i >= 0) {
		const struct fake_call *c = fake_call_at((uint16_t)i);

		if (c->arg[0] == svc && c->arg[1] == ev)
			return true;
		i = fake_find("k_post", (uint16_t)(i + 1));
	}
	return false;
}

/* the newest scaling since @from bypasses both passes on every axis (the 1:1 picture) */
static bool bypass_since(uint16_t from)
{
	const struct fake_call *c = last("scaler_pass_on", from);

	return c && !c->arg[0] && !c->arg[1];
}

/* bad data of the panel: no input gets a plan, nothing reaches the display path */
static void test_no_panel(void)
{
	static const uint8_t ev[] = { EV_IN_STABLE, EV_IN_TIMING, EV_IN_SHOW,
				      EV_IN_RESUME, EV_IN_QUIET,  EV_IN_GLITCH,
				      EV_IN_AVMUTE, EV_IN_LOST,   EV_DISP_ASPECT };
	unsigned int i;

	fake_reset();
	disp_run(EV_START);
	no_panel = 1u;
	publish();
	for (i = 0u; i < ARRAY_SIZE(ev); i++) {
		disp_run(ev[i]);
		EXPECT(fake_calls() == 0u, "event %u: %u calls", ev[i], fake_calls());
	}
	no_panel = 0u;
}

static void boot_to_active(void)
{
	fake_reset();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	disp_run(EV_START);
	publish();
	disp_run(EV_IN_STABLE);
	EXPECT_EQ(fake_calls(), 0u);
	disp_run(EV_IN_TIMING);
	stream_ok();
	EXPECT(fake_find("scaler_frame_sync", 0) >= 0, "free run first");
	EXPECT_EQ(fake_call_at((uint16_t)fake_find("scaler_frame_sync", 0))->arg[0], 0u);
	EXPECT(fake_find("scaler_frame_sync", 0) < fake_find("scaler_watchdog_disarm", 0),
	       "free run before the watchdog off (design:rx-rules watchdog order)");
	EXPECT(fake_find("scaler_capture_window", 0) < fake_find("scaler_sync_delay", 0),
	       "capture before the sync delay (E_ORDER)");
	EXPECT_EQ(last("scaler_display_timing", 0)->arg[0], 2348u); /* policy plan DH */
	EXPECT_EQ(last("dpll_set_khz_step", 0)->arg[0], (uint16_t)108830u);
	EXPECT_EQ(svc_stream.s.h_total, 2348u); /* policy plan: DH 2348, DV 1545 */
	EXPECT_EQ(svc_stream.s.v_total, 1545u);
	EXPECT_EQ(svc_stream.s.mvid, 0x3398u); /* spec/video/disp_plan.tsv mvid, tu_eighths 77 */
	EXPECT_EQ(svc_stream.s.tu_int, 9u);
	EXPECT_EQ(svc_stream.s.tu_frac, 5u);
	EXPECT_EQ(last("scaler_frame_sync", 0)->arg[0], 1u);
	EXPECT_EQ(fake_count("scaler_background"), 0u); /* background still forced in tune */
	disp_run(EV_TIMER);                             /* clean frames over */
	EXPECT_EQ(last("scaler_free_run_total", 0)->arg[0], 1611u);
	EXPECT(fake_find("scaler_watchdog_arm", 0) >= 0, "watchdog armed");
	EXPECT_EQ(last("scaler_double_buffer", 0)->arg[0], 1u);
	/* the chip may not have taken the conversions of the show yet: the ready bit, last */
	EXPECT(last("scaler_double_buffer_ready", 0) > last("scaler_double_buffer", 0) &&
		       last("scaler_double_buffer_ready", 0) > last("colour_csc_set", 0) &&
		       last("scaler_double_buffer_ready", 0)->arg[0] == 1u,
	       "%s", "the conversions of the show are taken");
	EXPECT_EQ(last("scaler_background", 0)->arg[0], 0u);
	EXPECT_EQ(last("k_timer_start", 0)->arg[1], 1000u);
	EXPECT(posted(SVC_OSD, EV_OSD_SIGNAL, 0u), "the signal-info card");
	EXPECT_EQ(svc_disp_sync_clocks(),
		  (uint32_t)last("scaler_sync_delay", 0)->arg[0] |
			  (uint32_t)last("scaler_sync_delay", 0)->arg[1] << 16);
	EXPECT(svc_disp_sync_clocks() != 0u, "a delay for the info page");
}

/*
 * an image without bob: the field fact of the receiver is for the OSD alone; the same timing with
 * and without it gives the same calls with the same arguments
 */
static void test_field_not_for_picture(void)
{
	static struct fake_call plain[FAKE_CALLS_CMP];
	uint16_t n, i;

	if (POLICY_BOB)
		return;
	boot_to_active();
	n = fake_calls();
	EXPECT(n != 0u && n <= FAKE_CALLS_CMP, "%u calls", n);
	for (i = 0u; i < n && i < FAKE_CALLS_CMP; i++)
		plain[i] = *fake_call_at(i);
	field_told = SVC_FIELD_MAC;
	boot_to_active();
	field_told = SVC_FIELD_NONE;
	EXPECT_EQ(fake_calls(), n);
	for (i = 0u; i < n && i < FAKE_CALLS_CMP; i++)
		EXPECT(!strcmp(plain[i].verb, fake_call_at(i)->verb) &&
			       !memcmp(plain[i].arg, fake_call_at(i)->arg, sizeof(plain[i].arg)),
		       "call %u: %s, without the field %s", i, fake_call_at(i)->verb,
		       plain[i].verb);
}

#if SILMA_VRR
/*
 * design:vrr: with the setting On the watchdog and the free run of the picture come from the
 * longest frame the panel takes: 2.3 ms of 46.35 kHz lines = 106, so 1642 and 1642 + 65
 */
static void test_vary_totals(void)
{
	fake_reset();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	fake_script("svc_set_get", (const uint16_t[]){ 1u }, 1u);
	disp_run(EV_START);
	publish();
	svc_vrr_publish(); /* svc_hdmi, before its event */
	disp_run(EV_IN_TIMING);
	stream_ok();
	disp_run(EV_TIMER);
	EXPECT_EQ(last("scaler_display_wd", 0)->arg[0], 1707u);
	EXPECT_EQ(last("scaler_display_timing", 0)->arg[1], 1546u);
	EXPECT_EQ(last("scaler_free_run_total", 0)->arg[0], 1642u);
	EXPECT_EQ(svc_stream.s.v_total, 1545u); /* the plan itself is the one of the fixed rate */
}

#define T_OWN_V_START 4u /* the measure's, one line before the first */
static uint16_t vary_v = T_V_START;

/* a loss, then the held timing again, @h pixels behind the sync; index of the first call */
static uint16_t vary_relock(uint16_t on, uint16_t h)
{
	uint16_t mark = fake_calls();

	disp_run(EV_IN_LOST);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	fake_script("svc_set_get", &on, 1u);
	publish();
	svc_in.w.h_start = h;
	svc_in.w.v_start = vary_v;
	svc_vrr_publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	disp_run(EV_TIMER);
	return mark;
}

/*
 * design:vrr, the held timing comes back after the setting changed, or with
 * its picture elsewhere behind the source's own sync: a new plan; else the same plan
 */
#define VARY_RELOCKS 7u
static void test_vary_relock(void)
{
	static const struct {
		uint16_t on;
		uint16_t h;
		uint8_t plan;
		uint16_t wd;
	} t[VARY_RELOCKS] = {
		{ 0u, 71u, 0u, 1610u }, { 1u, 71u, 1u, 1707u }, { 1u, 71u, 0u, 1707u },
		{ 1u, 63u, 1u, 1707u }, { 1u, 63u, 0u, 1707u }, { 0u, 71u, 1u, 1610u },
		{ 0u, 72u, 0u, 1610u }, /* made syncs: one pixel of measure jitter is no new plan */
	};
	uint32_t clocks;
	uint16_t mark;
	unsigned int i;

	boot_to_active();
	svc_in.w.h_start = 71u;
	(void)vary_relock(0u, 71u);
	for (i = 0u; i < VARY_RELOCKS; i++) {
		mark = vary_relock(t[i].on, t[i].h);
		EXPECT((fake_find("dpll_set_khz_step", mark) >= 0) == (t[i].plan != 0u),
		       "%u: new plan %u wanted", i, t[i].plan);
		EXPECT_EQ(last("scaler_display_wd", mark)->arg[0], t[i].wd);
	}

	/* own V sync 5 lines before the picture: capture 5 + 0, the display one line less behind */
	mark = vary_relock(1u, 71u);
	EXPECT_EQ(last("scaler_capture_window", mark)->arg[0], 6u);
	EXPECT_EQ(last("scaler_capture_window", mark)->arg[1], 1u);
	clocks = svc_disp_sync_clocks();
	vary_v = T_OWN_V_START;
	mark = vary_relock(1u, 63u);
	EXPECT_EQ(last("scaler_capture_window", mark)->arg[0], T_OWN_V_START + 1u);
	EXPECT_EQ(last("scaler_capture_window", mark)->arg[1], 0u);
	EXPECT_EQ(svc_disp_sync_clocks(), clocks - T_H_TOTAL);
	mark = vary_relock(1u, 63u); /* the same plan again: the same place */
	EXPECT_EQ(last("scaler_capture_window", mark)->arg[0], T_OWN_V_START + 1u);
	EXPECT_EQ(svc_disp_sync_clocks(), clocks - T_H_TOTAL);
	vary_v = T_V_START;
}
#endif

static void test_loss_and_return(void)
{
	uint16_t mark;

	boot_to_active();
	disp_run(EV_TIMER); /* one quiet monitor pass */
	EXPECT_EQ(fake_count("scaler_watchdog_disarm"), 1u);
	mark = fake_calls();
	disp_run(EV_IN_LOST);
	EXPECT_EQ(svc_disp_sync_clocks(), 0u); /* no picture, no delay on the info page */
	EXPECT_EQ(last("scaler_frame_sync", mark)->arg[0], 0u);
	EXPECT(fake_find("scaler_watchdog_disarm", mark) >= 0, "watchdog off on loss");
	EXPECT(fake_find("dpll_set_khz_step", mark) < 0, "DPLL kept on loss");
	EXPECT(fake_find("scaler_display_timing", mark) < 0, "totals kept on loss");
	mark = fake_calls();
	disp_run(EV_IN_LOST); /* second loss: nothing */
	EXPECT_EQ(fake_calls(), mark);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	EXPECT(fake_find("dpll_set_khz_step", mark) < 0, "fast path: no DPLL change");
	EXPECT(fake_find("scaler_capture_window", mark) < fake_find("scaler_faults_clear", mark),
	       "return after a loss: capture again before the tune");
	EXPECT(fake_find("scaler_capture_window", mark) >= 0, "return after a loss: scaler set-up");
	EXPECT(fake_find("scaler_display_timing", mark) >= 0, "return after a loss: totals again");
	EXPECT_EQ(last("scaler_frame_sync", mark)->arg[0], 1u);
	disp_run(EV_TIMER);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 0u);
}

/*
 * ACTIVE -> lost -> the same timing back (V total one line off) ->
 * ACTIVE: fast path, the tune clears the faults before its clean frames, clean frames show the
 * picture and arm the receiver's fault triggers (the return
 * stayed in DS_HOLD E_FIFO on the bench)
 */
static void test_return_faults_cleared(void)
{
	uint16_t mark;

	boot_to_active();
	disp_run(EV_IN_LOST);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	publish();
	mark = fake_calls();
	disp_run(EV_IN_TIMING);
	EXPECT(fake_find("dpll_set_khz_step", mark) < 0, "return: no DPLL write");
	EXPECT(fake_find("scaler_capture_window", mark) >= 0, "return: scaler set-up again");
	EXPECT(fake_find("scaler_faults_clear", mark) >= 0, "return: faults cleared");
	EXPECT(fake_find("scaler_faults_clear", mark) > fake_find("scaler_frame_sync", mark),
	       "faults cleared after frame sync on");
	disp_run(EV_TIMER); /* clean frames, scaler_faults() = 0 */
	EXPECT(fake_find("scaler_watchdog_arm", mark) >= 0, "return: shown");
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 0u);
	EXPECT_EQ(last("k_post", mark)->arg[1], EV_DISP_ARMED);
}

/* a loss while the panel still applies a new stream: the return plans and sends the stream again */
static void test_lost_in_stream(void)
{
	uint16_t mark;

	fake_reset();
	disp_run(EV_START);
	publish();
	disp_run(EV_IN_TIMING); /* DS_STREAM: no answer yet */
	disp_run(EV_IN_LOST);
	mark = fake_calls();
	disp_run(EV_IN_TIMING);
	EXPECT(fake_find("dpll_set_khz_step", mark) >= 0, "loss in DS_STREAM: full plan again");
	EXPECT_EQ(last("k_post", mark)->arg[1], EV_DISP_STREAM);
}

/* a return one V line off is a new plan, never the stored one */
static void test_return_vtotal_new_plan(void)
{
	uint16_t mark;

	boot_to_active();
	disp_run(EV_IN_LOST);
	publish();
	svc_in.t.v_total = T_V_TOTAL + 1u;
	mark = fake_calls();
	disp_run(EV_IN_TIMING);
	EXPECT(fake_find("scaler_capture_window", mark) >= 0, "V total +1: full set-up");
}

static void test_failures(void)
{
	uint16_t mark;

	/* DPLL refuses the clock: background stays, no frame sync */
	fake_reset();
	fake_script("dpll_set_khz_step", (const uint16_t[]){ STEP_FAIL }, 1u);
	disp_run(EV_START);
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	EXPECT(last("scaler_frame_sync", 0)->arg[0] == 0u, "no frame sync without the clock");
	/* faults in the clean frames: back to black */
	fake_reset();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	fake_script("scaler_faults", one, 1u);
	disp_run(EV_START);
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	mark = fake_calls();
	disp_run(EV_TIMER);
	EXPECT_EQ(last("scaler_frame_sync", mark)->arg[0], 0u);
	EXPECT_EQ(fake_count("scaler_background"), 0u);
	/*
	 * another size: the policy (Auto aspect) places it into a window of its own width, a window
	 * path: the same scaling verb with every axis bypassed, line buffer = input width
	 */
	fake_reset();
	disp_run(EV_START);
	publish();
	svc_in.t.h_active = T_H_ACTIVE / 2u;
	svc_in.w.h_end = T_H_START + T_H_ACTIVE / 2u - 1u;
	disp_run(EV_IN_TIMING);
	stream_ok();
	EXPECT(fake_find("scaler_scaling", 0) >= 0, "scaled plan, scaling written");
	EXPECT_EQ(last("scaler_scaling", 0)->arg[0], T_H_ACTIVE / 2u);
	EXPECT(bypass_since(0), "window plan, passes bypassed");
	/* boot requests are answered with EV_STEP to the panel */
	fake_reset();
	disp_run(EV_DISP_BOOT_TIMING);
	EXPECT_EQ(last("k_post", 0)->arg[0], SVC_PANEL);
	EXPECT_EQ(last("k_post", 0)->arg[1], EV_STEP);
}

static void test_trip(void)
{
	uint16_t mark;

	boot_to_active();
	fake_script("scaler_watchdog_tripped", one, 1u);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	mark = fake_calls();
	disp_run(EV_TIMER);
	EXPECT_EQ(last("scaler_frame_sync", mark)->arg[0], 1u); /* re-tune at the same plan */
	EXPECT(fake_find("dpll_set_khz_step", mark) < 0, "trip: no DPLL change");
	disp_run(EV_TIMER); /* clean frames over: the picture again */
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 0u);
	EXPECT(!posted(SVC_OSD, EV_OSD_SIGNAL, mark), "a tune re-show shows no signal card");
	EXPECT(posted(SVC_OSD, EV_OSD_PARK, mark), "a trip: the OSD overlay on again");
}

/* F2: a failed tune after a trip is tried again on the timer; a real loss stops the retries */
static void test_hold_retry(void)
{
	uint16_t mark;

	boot_to_active();
	fake_script("scaler_watchdog_tripped", one, 1u);
	disp_run(EV_TIMER); /* trip: tune */
	disp_run(EV_TIMER); /* no DVS (input off, TMDS kept): HOLD */
	EXPECT_EQ(last("scaler_frame_sync", 0)->arg[0], 0u);
	EXPECT_EQ(last("k_timer_start", 0)->arg[1], 500u);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	mark = fake_calls();
	disp_run(EV_TIMER); /* retry: tune again */
	EXPECT_EQ(last("scaler_frame_sync", mark)->arg[0], 1u);
	EXPECT(fake_find("scaler_capture_window", mark) < 0, "retry without a loss: no set-up");
	disp_run(EV_TIMER); /* clean frames: shown */
	EXPECT(fake_find("k_post", mark) >= 0, "shown: posts");
	/* EV_DISP_SHOW to the panel, then EV_DISP_ARMED to the receiver (fault triggers on) */
	EXPECT_EQ(last("k_post", mark)->arg[0], SVC_HDMI);
	EXPECT_EQ(last("k_post", mark)->arg[1], EV_DISP_ARMED);
	/* a real loss in the retry hold: no more tunes */
	boot_to_active();
	fake_script("scaler_watchdog_tripped", one, 1u);
	disp_run(EV_TIMER);
	disp_run(EV_TIMER);
	disp_run(EV_IN_LOST);
	mark = fake_calls();
	disp_run(EV_TIMER);
	EXPECT(fake_find("scaler_frame_sync", mark) < 0, "loss: no retry");
}

/*
 * H7: a FIFO fault in the clean frames holds, and the hold retry writes the scaler set-up again
 * before its tune, without a DPLL write (retries without the set-up
 * never showed a picture at N60)
 */
static void test_fifo_retry(void)
{
	uint16_t mark;

	boot_to_active();
	fake_script("scaler_watchdog_tripped", (const uint16_t[]){ 1u, 0u }, 2u);
	fake_script("scaler_faults", (const uint16_t[]){ 0u, 1u, 0u }, 3u);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u, 0u, 1u }, 4u);
	disp_run(EV_TIMER); /* trip: tune */
	disp_run(EV_TIMER); /* FIFO fault in the clean frames: HOLD */
	EXPECT_EQ(last("scaler_frame_sync", 0)->arg[0], 0u);
	mark = fake_calls();
	disp_run(EV_TIMER); /* retry */
	EXPECT(fake_find("scaler_capture_window", mark) >= 0, "FIFO retry: scaler set-up again");
	EXPECT(fake_find("scaler_capture_window", mark) < fake_find("scaler_frame_sync", mark),
	       "FIFO retry: set-up before the tune");
	EXPECT(fake_find("dpll_set_khz_step", mark) < 0, "FIFO retry: no DPLL write");
	disp_run(EV_TIMER); /* clean frames: shown */
	EXPECT(fake_find("scaler_watchdog_arm", mark) >= 0, "FIFO retry: shown");
}

/* the panel refuses the stream, or does not answer: black, no frame sync, no tune timer */
static void test_stream_refused(void)
{
	fake_reset();
	disp_run(EV_START);
	publish();
	disp_run(EV_IN_TIMING);
	EXPECT_EQ(last("k_post", 0)->arg[1], EV_DISP_STREAM);
	EXPECT_EQ(last("k_timer_start", 0)->arg[1], 20u);
	svc_stream.err = E_STREAM;
	disp_run(EV_PNL_STREAM_OK);
	EXPECT_EQ(last("scaler_frame_sync", 0)->arg[0], 0u);
	fake_reset();
	disp_run(EV_START);
	publish();
	disp_run(EV_IN_TIMING);
	disp_run(EV_TIMER); /* 20 ms over, err still E_STREAM */
	EXPECT_EQ(last("scaler_frame_sync", 0)->arg[0], 0u);
	disp_run(EV_PNL_STREAM_OK); /* a late answer in DS_HOLD: nothing */
	EXPECT_EQ(fake_count("scaler_background"), 0u);
}

/*
 * the panel refused the stream (its video not up yet: a C5 03 with the source on, or a cold boot
 * that measured the input first); EV_PNL_VIDEO posts the held plan's stream, its set-up kept (no
 * decision, scaler or DPLL write), and the picture comes; outside an
 * E_STREAM hold the event does nothing
 */
static void test_stream_refused_video(void)
{
	uint16_t mark;

	fake_reset();
	disp_run(EV_START);
	publish();
	disp_run(EV_PNL_VIDEO); /* free run: nothing */
	EXPECT(fake_find("k_post", 0) < 0, "video in free run: no stream");
	disp_run(EV_IN_TIMING);
	svc_stream.err = E_STREAM;
	disp_run(EV_PNL_STREAM_OK); /* refused: DS_HOLD E_STREAM */
	mark = fake_calls();
	disp_run(EV_PNL_VIDEO);
	EXPECT_EQ(last("k_post", mark)->arg[1], EV_DISP_STREAM);
	EXPECT(fake_find("scaler_watchdog_disarm", mark) < 0, "video: no set-up park");
	EXPECT(fake_find("dpll_set_khz_step", mark) < 0, "video: the held clock");
	EXPECT(fake_find("scaler_display_timing", mark) < 0, "video: the held set-up");
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	stream_ok();
	EXPECT_EQ(last("scaler_frame_sync", mark)->arg[0], 1u);
	disp_run(EV_TIMER); /* clean frames: shown */
	EXPECT(fake_find("scaler_watchdog_arm", mark) >= 0, "video: shown");
	mark = fake_calls();
	disp_run(EV_PNL_VIDEO); /* active: nothing */
	EXPECT(fake_find("k_post", mark) < 0, "video in ACTIVE: no stream");
}

/*
 * the stream wait ran out before the panel answered: a late EV_PNL_STREAM_OK
 * that took the stream sets the plan up again; a late refusal does not
 */
static void test_stream_late_ok(void)
{
	uint16_t mark;

	fake_reset();
	disp_run(EV_START);
	publish();
	disp_run(EV_IN_TIMING);
	disp_run(EV_TIMER); /* no answer in DISP_STREAM_MS: DS_HOLD E_STREAM */
	mark = fake_calls();
	svc_stream.err = E_STREAM;
	disp_run(EV_PNL_STREAM_OK); /* late refusal: still held */
	EXPECT(fake_find("k_post", mark) < 0, "late refusal: no stream");
	svc_stream.err = E_OK;
	disp_run(EV_PNL_STREAM_OK); /* late acceptance: the held plan's stream again */
	EXPECT_EQ(last("k_post", mark)->arg[1], EV_DISP_STREAM);
	EXPECT(fake_find("dpll_set_khz_step", mark) < 0, "late ok: the held clock");
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	stream_ok();
	EXPECT_EQ(last("scaler_frame_sync", mark)->arg[0], 1u);
	disp_run(EV_TIMER);
	EXPECT(fake_find("scaler_watchdog_arm", mark) >= 0, "late ok: shown");
	mark = fake_calls();
	disp_run(EV_PNL_STREAM_OK); /* active: nothing */
	EXPECT(fake_find("k_post", mark) < 0, "stream ok in ACTIVE: no stream");
}

/*
 * a panel bring-up (boot timing and clock) between the refusal and the video wrote the display
 * free run and the panel clock over the held set-up: the whole plan again (decision, set-up,
 * plan clock), then the stream
 */
static void test_stream_refused_bringup(void)
{
	uint16_t mark;

	fake_reset();
	disp_run(EV_START);
	publish();
	disp_run(EV_IN_TIMING);
	svc_stream.err = E_STREAM;
	disp_run(EV_PNL_STREAM_OK); /* refused: DS_HOLD E_STREAM */
	disp_run(EV_DISP_BOOT_TIMING);
	disp_run(EV_DISP_BOOT_CLOCK);
	mark = fake_calls();
	disp_run(EV_PNL_VIDEO);
	EXPECT(fake_find("scaler_display_timing", mark) >= 0, "bring-up: set-up again");
	EXPECT(fake_find("dpll_set_khz_step", mark) >= 0, "bring-up: plan clock again");
	EXPECT_EQ(last("k_post", mark)->arg[1], EV_DISP_STREAM);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	stream_ok();
	disp_run(EV_TIMER);
	EXPECT(fake_find("scaler_watchdog_arm", mark) >= 0, "bring-up: shown");
}

/* glitch: park only, then the stored plan again without a DPLL, stream or PHY write */
static void test_glitch(void)
{
	uint16_t mark;

	boot_to_active();
	mark = fake_calls();
	disp_run(EV_IN_GLITCH);
	EXPECT_EQ(last("scaler_frame_sync", mark)->arg[0], 0u);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	disp_run(EV_IN_RESUME);
	EXPECT_EQ(last("scaler_frame_sync", mark)->arg[0], 1u);
	disp_run(EV_TIMER);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 0u);
	EXPECT(fake_find("dpll_set_khz_step", mark) < 0, "glitch: no DPLL write");
	EXPECT(fake_find("scaler_capture_window", mark) < 0, "glitch: no geometry write");
	EXPECT(fake_find("hdmirx_phy_lock_begin", mark) < 0, "glitch: no PHY write");
	EXPECT(fake_find("scaler_display_timing", mark) < 0, "glitch: no totals write");
	EXPECT(!posted(SVC_OSD, EV_OSD_SIGNAL, mark), "a glitch return shows no signal card");
	EXPECT(posted(SVC_OSD, EV_OSD_PARK, mark), "a glitch: the OSD overlay on again");
}

/*
 * A glitch that comes while the picture is in the retry HOLD parks nothing. The retry shows the
 * picture while the receiver is still in RXS_GLITCH, where that EV_DISP_ARMED arms nothing
 * (test_svc_hdmi.c test_arm_in_glitch()); the return arms the shown picture, without a park or a
 * tune. The same for the return of a level-2 re-set.
 */
static void test_glitch_in_hold(void)
{
	static const uint8_t back[] = { EV_IN_RESUME, EV_IN_SHOW };
	uint16_t mark;
	uint8_t i;

	for (i = 0u; i < ARRAY_SIZE(back); i++) {
		boot_to_active();
		disp_run(EV_IN_GLITCH);
		disp_run(EV_IN_RESUME);
		disp_run(EV_TIMER); /* no DVS in the return tune: HOLD E_DVS */
		EXPECT_EQ(last("k_timer_start", 0)->arg[1], 500u);
		mark = fake_calls();
		disp_run(EV_IN_GLITCH);
		EXPECT_EQ(fake_calls(), mark); /* black already: nothing to park */
		fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
		disp_run(EV_TIMER); /* retry: tune */
		disp_run(EV_TIMER); /* clean frames: shown */
		EXPECT(svc_disp_shown(), "hold retry: shown before the receiver's return");
		mark = fake_calls();
		disp_run(back[i]);
		EXPECT(posted(SVC_HDMI, EV_DISP_ARMED, mark), "return %u, shown: armed again", i);
		EXPECT(svc_disp_shown(), "return %u: the picture stays", i);
		EXPECT(fake_find("scaler_background", mark) < 0 &&
			       fake_find("scaler_frame_sync", mark) < 0,
		       "return %u: no park, no tune", i);
	}
}

/* one EV_IN_AVMUTE of svc_hdmi: the source AV mute is now @on */
static void avmute(bool on)
{
	svc_in.avmute = on;
	disp_run(EV_IN_AVMUTE);
}

/* the glitch return of test_glitch(): park, resume, clean frames over */
static void park_and_resume(void)
{
	disp_run(EV_IN_GLITCH);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	disp_run(EV_IN_RESUME);
	disp_run(EV_TIMER);
}

/*
 * AV mute over a park / resume: the returning picture keeps the background forced while the
 * mute is on (svc_in.avmute), a mute end while parked or in the tune releases it at the show,
 * and a mute that starts in the tune is not lost
 */
static void test_avmute_park(void)
{
	uint16_t mark;

	boot_to_active();
	mark = fake_calls();
	avmute(true);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 1u);
	EXPECT(fake_find("scaler_frame_sync", mark) < 0, "AV mute: background only");
	mark = fake_calls();
	park_and_resume();
	EXPECT_EQ(last("scaler_frame_sync", mark)->arg[0], 1u);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 1u); /* still muted: kept black */
	mark = fake_calls();
	avmute(false);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 0u);

	avmute(true); /* mute, then it ends while the picture is parked */
	disp_run(EV_IN_GLITCH);
	mark = fake_calls();
	avmute(false);
	EXPECT_EQ(fake_calls(), mark); /* parked: nothing written */
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	disp_run(EV_IN_RESUME);
	avmute(true); /* starts in the tune: the show takes it */
	EXPECT(fake_find("scaler_background", mark) < 0, "tune: no background write");
	disp_run(EV_TIMER);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 1u);

	mark = fake_calls(); /* level-2 re-set while muted: park and return, mute kept */
	disp_run(EV_IN_QUIET);
	EXPECT_EQ(last("scaler_frame_sync", mark)->arg[0], 0u);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	disp_run(EV_IN_SHOW);
	disp_run(EV_TIMER);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 1u);

	disp_run(EV_IN_GLITCH); /* mute ends while parked: the show releases it */
	avmute(false);
	mark = fake_calls();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	disp_run(EV_IN_RESUME);
	disp_run(EV_TIMER);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 0u);
}

/* N30 -> N60: same totals, other line rate = stream update with the DPLL in place */
static void test_rate_change(void)
{
	uint16_t mark;

	boot_to_active();
	disp_run(EV_IN_LOST);
	mark = fake_calls();
	publish();
	svc_in.t.h_period = T_H_PERIOD_N60;
	svc_in.t.pixel_khz = 2u * T_PCLK_KHZ;
	disp_run(EV_IN_TIMING);
	EXPECT(fake_find("dpll_set_khz_step", mark) >= 0, "rate change: DPLL in place");
	EXPECT(fake_find("scaler_capture_window", mark) >= 0, "rate change: new set-up");
}

/* the reference decision of grid mode @id at aspect Auto (tests/host/policy_vectors.h) */
static const struct policy_vector *grid_mode(const char *id)
{
	size_t i;

	for (i = 0u; i < ARRAY_SIZE(policy_vectors); i++) {
		if (strcmp(policy_vectors[i].id, id) == 0 &&
		    policy_vectors[i].aspect == POLICY_ASPECT_AUTO)
			return &policy_vectors[i];
	}
	EXPECT(0, "grid row %s missing", id);
	return &policy_vectors[0];
}

/* svc_hdmi's part for a grid mode: its totals and clock, the window at the N30 start */
static void publish_mode(const struct policy_vector *v)
{
	publish();
	svc_in.t.h_total = v->h_total;
	svc_in.t.v_total = v->v_total;
	svc_in.t.h_active = v->h_active;
	svc_in.t.v_active = v->v_active;
	svc_in.t.pixel_khz = v->pixel_khz;
	svc_in.w.h_end = T_H_START + v->h_active - 1u;
	svc_in.w.v_end = T_V_START + v->v_active - 1u;
}

/* scripted mode change N30 -> N54 -> R50 (policy-OOR: no set-up) -> N30 (gamma, design:mode-policy)
 */
static void test_mode_change(void)
{
	uint16_t mark;

	boot_to_active();
	disp_run(EV_IN_LOST);
	mark = fake_calls();
	publish_mode(grid_mode("N54"));
	disp_run(EV_IN_TIMING);
	stream_ok();
	EXPECT(bypass_since(mark), "N54: 1:1 bypass");
	EXPECT_EQ(last("scaler_display_timing", mark)->arg[0], grid_mode("N54")->dh);
	disp_run(EV_IN_LOST);
	mark = fake_calls();
	publish_mode(grid_mode("R50"));
	disp_run(EV_IN_TIMING);
	EXPECT_EQ(grid_mode("R50")->ret, E_POLICY);
	EXPECT(fake_find("scaler_capture_window", mark) < 0, "R50: policy-OOR, no set-up");
	EXPECT(fake_find("dpll_set_khz_step", mark) < 0, "R50: policy-OOR, no DPLL step");
	EXPECT(posted(SVC_OSD, EV_OSD_UNSUPP, mark), "R50: the unsupported card");
	EXPECT(!posted(SVC_OSD, EV_OSD_SIGNAL, mark), "R50: no signal card");
	disp_run(EV_IN_LOST);
	mark = fake_calls();
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	EXPECT(bypass_since(mark), "N30 again: 1:1 bypass");
	EXPECT(!posted(SVC_OSD, EV_OSD_UNSUPP, mark), "N30 again: no unsupported card");
	EXPECT_EQ(last("scaler_display_timing", mark)->arg[0], grid_mode("N30")->dh);
}

/*
 * every mode of the grid at every aspect: the OSD gets the lines the display timing went down by,
 * and they fit the 8 bits of its offset beside the back porch
 */
static void test_osd_shift(void)
{
	const uint16_t room = 0xFFu - OSD_FIX_GLOBAL_VOFF;
	uint16_t most = 0u;
	uint16_t seen = 0u;
	size_t i;

	for (i = 0u; i < ARRAY_SIZE(policy_vectors); i++) {
		const struct policy_vector *v = &policy_vectors[i];
		const struct fake_call *shift;
		const struct fake_call *at;
		uint16_t lines;

		if (v->ret != E_OK)
			continue;
		disp_run(EV_IN_LOST);
		fake_reset();
		publish_mode(v);
		EXPECT_EQ(svc_disp_aspect_set(v->aspect), E_OK);
		disp_run(EV_IN_TIMING);
		shift = last("osd_shift", 0);
		at = last("scaler_display_bg_at", 0);
		if (!shift || !at)
			continue; /* the plan held is still right: nothing written */
		seen++;
		lines = at->arg[1] - panel.v_start;
		EXPECT(shift->arg[0] == lines, "%s aspect %u: the OSD %u lines, the timing %u",
		       v->id, v->aspect, shift->arg[0], lines);
		EXPECT(lines <= room, "%s: %u lines", v->id, lines);
		if (lines > most)
			most = lines;
	}
	EXPECT(most != 0u, "a mode of the grid with a shift");
	printf("osd shift: %u timings, up to %u lines of %u\n", seen, most, room);
}

/*
 * design:aspect, 1:1 of an input larger than the panel on both axes: the middle of it, not scaled
 * (the plan of the input's own size refused it: a black panel without a card)
 */
static void test_cut_1to1(void)
{
	static const struct {
		uint16_t w, h, h_total, v_total;
		uint32_t khz;
	} big[] = { { 2560u, 1600u, 2720u, 1637u, 213500u },
		    { 3840u, 1600u, 4000u, 1619u, 194250u },
		    { 2560u, 1536u, 2720u, 1573u, 205500u } };
	const struct fake_call *cap;
	const struct fake_call *act;
	size_t i;

	for (i = 0u; i < ARRAY_SIZE(big); i++) {
		boot_to_active();
		EXPECT_EQ(svc_disp_aspect_set(POLICY_ASPECT_NATIVE), E_OK);
		disp_run(EV_IN_LOST);
		fake_reset();
		publish();
		svc_in.t.h_total = big[i].h_total;
		svc_in.t.v_total = big[i].v_total;
		svc_in.t.h_active = big[i].w;
		svc_in.t.v_active = big[i].h;
		svc_in.t.pixel_khz = big[i].khz;
		svc_in.w.h_end = T_H_START + big[i].w - 1u;
		svc_in.w.v_end = T_V_START + big[i].h - 1u;
		disp_run(EV_IN_TIMING);
		stream_ok();
		cap = last("scaler_capture_window", 0);
		act = last("scaler_display_act", 0);
		EXPECT(cap && act, "%u x %u at 1:1: a plan", big[i].w, big[i].h);
		if (!cap || !act)
			continue;
		EXPECT(bypass_since(0), "%u x %u at 1:1: not scaled", big[i].w, big[i].h);
		EXPECT_EQ(act->arg[0], panel.h_active);
		EXPECT_EQ(act->arg[1], panel.v_active);
		/* the first captured line is that of the crop, as with a whole picture */
		EXPECT_EQ(cap->arg[0] + cap->arg[1],
			  T_V_START + (big[i].h - panel.v_active) / 2u + 1u);
		EXPECT_EQ(svc_disp_aspect_set(POLICY_ASPECT_DEFAULT), E_OK);
	}
}

/*
 * a fixed rate with a very short V blank: the display's lead never moves the capture past the first
 * line the crop of the policy leaves. @first and @lead as reckoned from the plan formulas; before
 * BL-574 4 lines at 1536 and 5 at 1600 had the picture one line high
 */
static void test_short_blank(void)
{
	static const struct {
		uint16_t w, h, h_total, blank, first, lead;
	} in[] = { { 2048u, 1536u, 2128u, 4u, 5u, 3354u },
		   { 2048u, 1536u, 2128u, 5u, 6u, 5484u },
		   { 2048u, 1536u, 2128u, 7u, 7u, 5489u },
		   { 2048u, 1536u, 2128u, 8u, 7u, 5490u },
		   { 2560u, 1600u, 2640u, 5u, 5u, 3346u } };
	const struct fake_call *cap;
	size_t i;

	for (i = 0u; i < ARRAY_SIZE(in); i++) {
		boot_to_active();
		disp_run(EV_IN_LOST);
		fake_reset();
		publish();
		svc_in.t.h_total = in[i].h_total;
		svc_in.t.v_total = in[i].h + in[i].blank;
		svc_in.t.h_active = in[i].w;
		svc_in.t.v_active = in[i].h;
		svc_in.t.pixel_khz = (uint32_t)in[i].h_total * svc_in.t.v_total * 30u / 1000u;
		svc_in.w.h_end = T_H_START + in[i].w - 1u;
		/* the measure's start behind the made V sync: three lines less than the blank */
		svc_in.w.v_start = in[i].blank - (T_V_TOTAL - T_V_ACTIVE - T_V_START);
		svc_in.w.v_end = svc_in.w.v_start + in[i].h - 1u;
		disp_run(EV_IN_TIMING);
		stream_ok();
		cap = last("scaler_capture_window", 0);
		EXPECT(cap, "%u lines + %u: a plan", in[i].h, in[i].blank);
		if (!cap)
			continue;
		EXPECT(cap->arg[0] + cap->arg[1] == in[i].first, "%u lines + %u: line %u", in[i].h,
		       in[i].blank, cap->arg[0] + cap->arg[1]);
		EXPECT(svc_disp_sync_clocks() == in[i].lead, "%u lines + %u: lead %lu", in[i].h,
		       in[i].blank, (unsigned long)svc_disp_sync_clocks());
	}
}

/*
 * design:refusal-card: a refused input in the dark (power-on, or it woke the panel): the card waits
 * for the backlight; a loss ends the wait, and an input its receiver cannot measure
 * (svc_disp_oor_card()) never takes the place of a refusal that is there
 */
static void test_refused_dark(void)
{
	uint16_t mark;

	fake_reset();
	disp_run(EV_START);
	bl_lit = false;
	EXPECT(!svc_disp_oor_card(), "no card in the dark");
	publish_mode(grid_mode("R50"));
	disp_run(EV_IN_TIMING);
	disp_run(EV_TIMER);
	EXPECT(!posted(SVC_OSD, EV_OSD_UNSUPP, 0u), "dark: no card yet");
	EXPECT(last("k_timer_start", 0u)->arg[0] == TMR_DISP, "dark: it looks again");
	bl_lit = true;
	EXPECT(!svc_disp_oor_card(), "the refusal's own facts stay");
	mark = fake_calls();
	disp_run(EV_TIMER);
	EXPECT(posted(SVC_OSD, EV_OSD_UNSUPP, mark), "lit: the card");
	mark = fake_calls();
	disp_run(EV_TIMER);
	EXPECT(fake_calls() == mark, "one card, no more looks");

	bl_lit = false;
	disp_run(EV_IN_LOST);
	disp_run(EV_IN_TIMING);
	disp_run(EV_IN_LOST);
	bl_lit = true;
	mark = fake_calls();
	disp_run(EV_TIMER);
	EXPECT(fake_calls() == mark, "the input went in the dark: no card");
	EXPECT(svc_disp_oor_card() && posted(SVC_OSD, EV_OSD_UNSUPP, mark), "OOR, lit: its card");
}

/* the reference decision of aspect-grid mode @id at setting @aspect (tests/host/aspect_grid.tsv) */
static const struct policy_vector *aspect_mode(const char *id, uint8_t aspect)
{
	size_t i;

	for (i = 0u; i < ARRAY_SIZE(policy_vectors); i++) {
		if (strcmp(policy_vectors[i].id, id) == 0 && policy_vectors[i].aspect == aspect)
			return &policy_vectors[i];
	}
	EXPECT(0, "aspect row %s / %u missing", id, aspect);
	return &policy_vectors[0];
}

/* the newest picture window since @from is the decision's (panel start + window place) */
static void expect_window(const struct policy_vector *v, uint16_t from)
{
	const struct fake_call *c = last("scaler_display_act", from);
	const struct fake_call *at = last("scaler_display_act_at", from);

	EXPECT(c && at, "a display timing write");
	if (!c || !at)
		return;
	EXPECT_EQ(c->arg[0], v->win_w);
	EXPECT_EQ(c->arg[1], v->win_h);
	EXPECT_EQ(at->arg[0], panel.h_start + v->win_x);
	EXPECT_EQ(at->arg[1], panel.v_start + v->win_y);
}

/* the conversions and the Sharpness step the picture has: written last at a show, else by change()
 */
static uint8_t chip_form;
static uint8_t chip_step;

/*
 * the newest conversion write since @from is that of a show: all enables with the double buffer
 * off, the buffer on again after them
 */
static void expect_show(uint16_t from, uint8_t form, uint8_t step, const char *what)
{
	const struct fake_call *csc = last("colour_csc_set", from);
	const struct fake_call *shp = last("colour_sharp", from);

	EXPECT(csc && shp, "%s: conversion and sharpness writes", what);
	if (!csc || !shp)
		return;
	EXPECT_EQ(csc->arg[0], form);
	EXPECT_EQ(shp->arg[0], step);
	EXPECT(strcmp((csc - 3)->verb, "scaler_double_buffer") == 0 && (csc - 3)->arg[0] == 0u &&
		       strcmp((csc - 2)->verb, "colour_csc_prepare") == 0 &&
		       strcmp((csc - 1)->verb, "colour_csc_first") == 0 && shp == csc + 1,
	       "%s: buffer off, tables, first and second conversion, sharpness", what);
	EXPECT(last("scaler_double_buffer", from) > shp &&
		       last("scaler_double_buffer", from)->arg[0] == 1u,
	       "%s: the double buffer on again", what);
	chip_form = form;
	chip_step = step;
}

/*
 * run_change() - run the passes of a change under a shown picture and follow what the chip does
 *
 * The enables go through the double buffer: written after ready(false), taken together after
 * ready(true), for certain once a blank has passed. The peaking, the gains and the offsets of a
 * running conversion act at once: in the display blank only. The peaking needs the luma form.
 */
static void run_change(uint16_t from, uint8_t form, uint8_t step, const char *what)
{
	bool blank = false;  /* between the display stop and the end of the writes */
	bool gather = false; /* between ready(false) and ready(true) */
	bool waits = false;  /* the chip has not taken @next for certain */
	uint8_t next = chip_form;
	uint8_t offsets = chip_form & COLOUR_CSC_EXPAND;
	uint16_t i, n;

	for (i = 0u; i < 12u; i++) {
		n = fake_calls();
		svc_disp_pic_sync();
		if (fake_calls() == n)
			break;
	}
	EXPECT(i < 12u, "%s: the passes end", what);
	for (i = from; i < fake_calls(); i++) {
		const struct fake_call *c = fake_call_at(i);

		if (strcmp(c->verb, "scaler_blank_enter") == 0) {
			if (waits)
				chip_form = next;
			waits = false;
		} else if (strcmp(c->verb, "scaler_blank_show") == 0) {
			blank = true;
		} else if (strcmp(c->verb, "scaler_blank_leave") == 0) {
			blank = false;
		} else if (strcmp(c->verb, "scaler_double_buffer") == 0) {
			EXPECT(false, "%s: the double buffer stays on", what);
		} else if (strcmp(c->verb, "scaler_double_buffer_ready") == 0) {
			EXPECT(gather == (c->arg[0] != 0u) && !waits && !blank,
			       "%s: one group at a time", what);
			gather = c->arg[0] == 0u;
			waits = !gather;
			if (waits && chip_step != SHARP_OFF)
				EXPECT((next & COLOUR_CSC_LUMA) != 0u, "%s: peaking off first",
				       what);
		} else if (strcmp(c->verb, "colour_csc_prepare") == 0 ||
			   strcmp(c->verb, "colour_csc_first") == 0) {
			EXPECT(gather, "%s: %s waits in the double buffer", what, c->verb);
			next = c->arg[0];
		} else if (strcmp(c->verb, "colour_csc_set") == 0) {
			EXPECT(gather || blank, "%s: the second conversion", what);
			if (chip_form != 0u && c->arg[0] != 0u &&
			    (c->arg[0] & COLOUR_CSC_EXPAND) != offsets)
				EXPECT(blank, "%s: other offsets in the blank", what);
			if (c->arg[0] != 0u)
				offsets = c->arg[0] & COLOUR_CSC_EXPAND;
		} else if (strcmp(c->verb, "colour_sharp") == 0) {
			EXPECT(blank, "%s: the peaking in the blank", what);
			chip_step = c->arg[0];
			EXPECT(chip_step == SHARP_OFF ||
				       (!waits &&
					(chip_form & (COLOUR_CSC_LUMA | COLOUR_CSC_YCC)) != 0u),
			       "%s: the peaking works on luma", what);
		} else if (strcmp(c->verb, "colour_contrast") == 0) {
			EXPECT(blank, "%s: the gains in the blank", what);
		}
	}
	EXPECT(!waits && !gather && !blank, "%s: nothing left open", what);
	EXPECT_EQ(chip_form, form);
	EXPECT_EQ(chip_step, step);
	if (form != 0u)
		EXPECT_EQ(offsets, form & COLOUR_CSC_EXPAND);
}

/*
 * design:range: auto follows the source (svc_in.fmt) at each show; limited and full override
 * it; a setting change while the picture shows is written at once, out of the picture it waits
 * for the next show; an unknown setting changes nothing
 */
static void test_range(void)
{
	uint16_t mark;

	svc_in.fmt = 0u;
	boot_to_active();
	expect_show(0u, 0u, SHARP_OFF, "auto, full-range source");
	mark = fake_calls();
	EXPECT_EQ(svc_disp_range_set(RANGE_LIMITED), E_OK);
	run_change(mark, COLOUR_CSC_EXPAND, SHARP_OFF, "limited while shown");
	mark = fake_calls();
	EXPECT_EQ(svc_disp_range_set(RANGE_SETTING_MAX + 1u), E_ARG);
	EXPECT_EQ(fake_calls(), mark);
	EXPECT_EQ(svc_disp_range_set(RANGE_FULL), E_OK);
	run_change(mark, 0u, SHARP_OFF, "full while shown");
	/* out of the picture: stored, written at the next show (auto, a limited source now) */
	disp_run(EV_IN_LOST);
	mark = fake_calls();
	EXPECT_EQ(svc_disp_range_set(RANGE_AUTO), E_OK);
	EXPECT(fake_find("colour_csc_set", mark) < 0, "no write out of the picture");
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	publish();
	svc_in.fmt = SVC_FMT_LIMITED; /* after publish(): it writes the whole record */
	disp_run(EV_IN_TIMING);
	stream_ok();
	disp_run(EV_TIMER);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 0u); /* shown */
	expect_show(mark, COLOUR_CSC_EXPAND, SHARP_OFF, "auto, limited source at the show");
	mark = fake_calls();
	EXPECT_EQ(svc_disp_range_set(RANGE_FULL), E_OK);
	run_change(mark, 0u, SHARP_OFF, "full over a limited source");
	mark = fake_calls();
	EXPECT_EQ(svc_disp_range_set(RANGE_AUTO), E_OK);
	run_change(mark, COLOUR_CSC_EXPAND, SHARP_OFF, "auto again");
	svc_in.fmt = 0u;
}

/* the store's Contrast and Sharpness as svc/svc_set.c hands them over */
static uint8_t store_live[SV_COUNT] = {
	[SV_CONTRAST] = CONTRAST_UNITY,
	[SV_GAIN_RED] = U8_MAX,
	[SV_GAIN_GREEN] = U8_MAX,
	[SV_GAIN_BLUE] = U8_MAX,
	[SV_BLACK_RED] = CONTRAST_BLACK_ZERO,
	[SV_BLACK_GREEN] = CONTRAST_BLACK_ZERO,
	[SV_BLACK_BLUE] = CONTRAST_BLACK_ZERO,
	[SV_SATURATION] = COLOUR_SATHUE_OFF,
	[SV_HUE] = COLOUR_SATHUE_OFF,
};

/* one value of the store changes */
static void value_set(uint8_t id, uint8_t v)
{
	store_live[id] = v;
	svc_disp_values(store_live);
}

/* a change of the matrix values, whatever they are */
static void sat_change(void)
{
	value_set(SV_SATURATION, store_live[SV_SATURATION] == 60u ? 70u : 60u);
}

static void sharp_set(uint8_t v)
{
	store_live[SV_SHARPNESS] = v;
	svc_disp_values(store_live);
}

static void contrast_set(uint8_t v)
{
	store_live[SV_CONTRAST] = v;
	svc_disp_values(store_live);
}

/* one pass of the seek that meets the blank: the gains straight after the display stop */
static void gain_in_blank(uint16_t mark)
{
	EXPECT(fake_find("colour_contrast", mark) < 0 && posted(SVC_SET, EV_SET_PICTURE, mark),
	       "%s", "shown: the seek is posted, no gain yet");
	svc_disp_pic_sync();
	EXPECT(last("colour_contrast", mark) &&
		       last("colour_contrast", mark) == last("scaler_blank_show", mark) + 1 &&
		       last("colour_contrast", mark) == last("scaler_blank_enter", mark) + 2,
	       "%s", "the gains straight after the display stop");
	EXPECT(last("colour_contrast_prepare", mark) < last("scaler_blank_enter", mark), "%s",
	       "the codes computed before the blank");
	EXPECT(last("scaler_blank_leave", mark) > last("colour_contrast", mark), "%s",
	       "the blank left after the last write");
}

/*
 * design:colour "Sharpness": off at every show by default; a step while the picture shows: the
 * luma form through the double buffer, then the peaking in a blank, off the other way round; out
 * of the picture it waits for the next show
 */
static void test_sharp(void)
{
	uint16_t mark;

	svc_in.fmt = 0u;
	boot_to_active();
	expect_show(0u, 0u, SHARP_OFF, "default at the show");
	mark = fake_calls();
	sharp_set(2u);
	EXPECT(posted(SVC_SET, EV_SET_PICTURE, mark) && fake_find("colour_csc_set", mark) < 0, "%s",
	       "shown: the change is posted, nothing written yet");
	run_change(mark, COLOUR_CSC_LUMA, 2u, "step 2 while shown");
	/* step to step: the peaking only */
	mark = fake_calls();
	sharp_set(1u);
	run_change(mark, COLOUR_CSC_LUMA, 1u, "step 1");
	EXPECT(fake_find("scaler_double_buffer_ready", mark) < 0, "%s", "step 1: no conversion");
	/* the range with the luma form on: the step kept */
	mark = fake_calls();
	value_set(SV_INPUT_RANGE, RANGE_LIMITED);
	run_change(mark, COLOUR_CSC_LUMA | COLOUR_CSC_EXPAND, 1u, "limited, step 1");
	/* a sharpness change keeps the expansion that is on */
	mark = fake_calls();
	sharp_set(3u);
	run_change(mark, COLOUR_CSC_LUMA | COLOUR_CSC_EXPAND, 3u, "step 3, limited");
	mark = fake_calls();
	sharp_set(SHARP_OFF);
	run_change(mark, COLOUR_CSC_EXPAND, SHARP_OFF, "off, limited");
	mark = fake_calls();
	sharp_set(4u);
	run_change(mark, COLOUR_CSC_LUMA | COLOUR_CSC_EXPAND, 4u, "step 4, limited");
	/* both at once, each way */
	mark = fake_calls();
	value_set(SV_INPUT_RANGE, RANGE_FULL);
	sharp_set(SHARP_OFF);
	run_change(mark, 0u, SHARP_OFF, "full and off");
	mark = fake_calls();
	value_set(SV_INPUT_RANGE, RANGE_LIMITED);
	run_change(mark, COLOUR_CSC_EXPAND, SHARP_OFF, "limited alone");
	mark = fake_calls();
	value_set(SV_INPUT_RANGE, RANGE_FULL);
	sharp_set(2u);
	run_change(mark, COLOUR_CSC_LUMA, 2u, "full and step 2");
	/* a newer value while the enables wait */
	mark = fake_calls();
	sharp_set(SHARP_OFF);
	svc_disp_pic_sync(); /* the peaking off, the conversions wait */
	sharp_set(4u);
	run_change(mark, COLOUR_CSC_LUMA, 4u, "off and on again at once");
	value_set(SV_INPUT_RANGE, RANGE_LIMITED);
	/* out of the picture: stored, written at the next show */
	disp_run(EV_IN_LOST);
	mark = fake_calls();
	sharp_set(SHARP_SETTING_MAX);
	sharp_set(3u);
	EXPECT_EQ(fake_calls(), mark);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	disp_run(EV_TIMER);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 0u); /* shown */
	expect_show(mark, COLOUR_CSC_LUMA | COLOUR_CSC_EXPAND, 3u, "the next show");
	/* no frames any more: everything at once when the search ends */
	mark = fake_calls();
	fake_script("scaler_blank_enter", (const uint16_t[]){ 1u }, 1u);
	value_set(SV_INPUT_RANGE, RANGE_AUTO);
	sharp_set(SHARP_OFF);
	while (!last("scaler_double_buffer", mark) && fake_calls() < mark + 400u)
		svc_disp_pic_sync();
	expect_show(mark, 0u, SHARP_OFF, "no frames");
	fake_script("scaler_blank_enter", (const uint16_t[]){ 0u }, 1u);
}

/*
 * design:ycc: the matrix of a YCbCr input at the show, its range by the setting as for RGB; a
 * sharpness step finds luma there already: the peaking alone, no conversion changes
 */
static void test_ycc(void)
{
	static const uint8_t fmt[] = {
		SVC_FMT_YCC_601 | SVC_FMT_LIMITED,
		SVC_FMT_YCC_709 | SVC_FMT_LIMITED | SVC_FMT_HALF,
		SVC_FMT_YCC_2020,
	};
	uint16_t mark;
	uint8_t i;

	for (i = 0u; i < sizeof(fmt); i++) {
		svc_in.fmt = 0u;
		boot_to_active();
		disp_run(EV_IN_LOST);
		mark = fake_calls();
		fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
		publish();
		svc_in.fmt = fmt[i];
		disp_run(EV_IN_TIMING);
		stream_ok();
		disp_run(EV_TIMER);
		expect_show(mark, fmt[i], SHARP_OFF, "YCbCr at the show");
		mark = fake_calls();
		sharp_set(2u);
		run_change(mark, fmt[i], 2u, "YCbCr, step 2 while shown");
		EXPECT(fake_find("scaler_double_buffer_ready", mark) < 0, "%s",
		       "YCbCr, step 2: no conversion");
		mark = fake_calls();
		sharp_set(SHARP_OFF);
		run_change(mark, fmt[i], SHARP_OFF, "YCbCr, off again");
		mark = fake_calls();
		value_set(SV_INPUT_RANGE, RANGE_FULL);
		value_set(SV_INPUT_RANGE, RANGE_LIMITED);
		run_change(mark, fmt[i] | COLOUR_CSC_EXPAND, SHARP_OFF, "YCbCr, limited");
		mark = fake_calls();
		value_set(SV_INPUT_RANGE, RANGE_FULL);
		run_change(mark, (uint8_t)(fmt[i] & ~COLOUR_CSC_EXPAND), SHARP_OFF, "YCbCr, full");
		value_set(SV_INPUT_RANGE, RANGE_AUTO);
	}
	svc_in.fmt = 0u;
}

/*
 * svc_disp_values() (the settings store): only a value that differs is written; out of the picture
 * the values wait for the next show
 */
static void test_values(void)
{
	uint8_t *live = store_live;
	uint16_t mark;

	live[SV_CONTRAST] = CONTRAST_UNITY;
	live[SV_SHARPNESS] = SHARP_OFF;
	svc_in.fmt = 0u;
	boot_to_active();
	expect_show(0u, 0u, SHARP_OFF, "the show");
	mark = fake_calls();
	svc_disp_values(live);
	EXPECT_EQ(fake_calls(), mark); /* the values in use */
	live[SV_SHARPNESS] = 4u;
	svc_disp_values(live);
	run_change(mark, COLOUR_CSC_LUMA, 4u, "step 4 from the store");
	EXPECT(fake_find("colour_contrast", mark) < 0, "%s", "no contrast write");
	mark = fake_calls();
	live[SV_CONTRAST] = 30u;
	svc_disp_values(live);
	gain_in_blank(mark);
	EXPECT(fake_find("colour_sharp", mark) < 0 && fake_find("colour_csc_set", mark) < 0, "%s",
	       "contrast alone: no sharpness write");
	mark = fake_calls();
	live[SV_CONTRAST] = 70u;
	live[SV_SHARPNESS] = 1u;
	svc_disp_values(live);
	run_change(mark, COLOUR_CSC_LUMA, 1u, "both");
	EXPECT(last("colour_contrast", mark) == last("colour_sharp", mark) + 2 &&
		       last("colour_contrast_prepare", mark)->arg[0] == 70u,
	       "%s", "both in one blank");
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT_EQ(fake_calls(), mark); /* nothing waits any more */
	/* no stop in this pass: nothing written, the next pass */
	fake_script("scaler_blank_enter", (const uint16_t[]){ 1u, 0u }, 2u);
	live[SV_SHARPNESS] = 2u;
	svc_disp_values(live);
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT(fake_find("colour_csc_set", mark) < 0 && fake_find("colour_sharp", mark) < 0 &&
		       posted(SVC_SET, EV_SET_PICTURE, mark),
	       "%s", "no stop: nothing written, the next pass");
	/* the picture goes during the seek: the show writes both */
	disp_run(EV_IN_LOST);
	live[SV_CONTRAST] = CONTRAST_UNITY;
	mark = fake_calls();
	svc_disp_values(live);
	svc_disp_pic_sync();
	EXPECT(fake_calls() == mark + 1u && last("colour_srgb_load", mark)->arg[1] == 1u, "%s",
	       "no picture: only the look at the tables of the next show");
	fake_script("scaler_blank_enter", (const uint16_t[]){ 0u }, 1u);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	disp_run(EV_TIMER);
	expect_show(mark, COLOUR_CSC_LUMA, 2u, "the show after the seek");
	EXPECT_EQ(last("colour_contrast_prepare", mark)->arg[0], CONTRAST_UNITY);
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT_EQ(fake_calls(), mark); /* the show wrote all that waited */
	live[SV_SHARPNESS] = SHARP_OFF;
	svc_disp_values(live);
	run_change(mark, 0u, SHARP_OFF, "off again");
}

/* the newest contrast write since @from; -1 = none */
static int contrast_at(uint16_t from)
{
	const struct fake_call *c = last("colour_contrast_prepare", from);

	return c && last("colour_contrast", from) > c ? (int)c->arg[0] : -1;
}

/*
 * design:colour "Contrast": 50 at every show by default, before the background goes; a change
 * while the picture shows waits for the vertical blank, a pass at a time, and takes the newest
 * value; without frames it is written after CONTRAST_SEEK_PASSES passes; out of the picture it
 * waits for the next show
 */
static void test_contrast(void)
{
	uint16_t mark;
	uint8_t i;

	boot_to_active();
	EXPECT_EQ(contrast_at(0u), CONTRAST_UNITY);
	EXPECT(last("colour_contrast", 0u) < last("scaler_background", 0u),
	       "show: the contrast before the background goes");
	mark = fake_calls();
	contrast_set(CONTRAST_UNITY);
	EXPECT_EQ(fake_calls(), mark);
	/* no stop in the first pass, a newer value, then the stop */
	contrast_set(30u);
	EXPECT(contrast_at(mark) < 0 && posted(SVC_SET, EV_SET_PICTURE, mark),
	       "shown: the seek is posted, nothing written yet");
	fake_script("scaler_blank_enter", (const uint16_t[]){ 1u, 0u }, 2u);
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT(contrast_at(mark) < 0 && posted(SVC_SET, EV_SET_PICTURE, mark),
	       "no stop: the next pass, nothing written");
	contrast_set(80u);
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT_EQ(contrast_at(mark), 80);
	EXPECT(!posted(SVC_SET, EV_SET_PICTURE, mark), "written: the seek ends");
	EXPECT(last("colour_contrast", mark) == last("scaler_blank_enter", mark) + 2 &&
		       last("colour_contrast", mark) == last("scaler_blank_show", mark) + 1,
	       "nothing between the stops and the write");
	/* no display frames: written after the last pass */
	fake_script("scaler_blank_enter", (const uint16_t[]){ 1u }, 1u);
	contrast_set(0u);
	for (i = 0u; i < CONTRAST_SEEK_PASSES; i++) {
		mark = fake_calls();
		svc_disp_pic_sync();
		EXPECT(contrast_at(mark) < 0, "pass %u: nothing written", i);
	}
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT_EQ(contrast_at(mark), 0);
	fake_script("scaler_blank_enter", (const uint16_t[]){ 0u }, 1u);
	/* the picture goes during the seek: the show writes the setting */
	contrast_set(100u);
	disp_run(EV_IN_LOST);
	mark = fake_calls();
	svc_disp_pic_sync();
	contrast_set(65u);
	EXPECT(fake_calls() == mark + 1u && last("colour_srgb_load", mark), "%s",
	       "no picture: no write");
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	disp_run(EV_TIMER);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 0u); /* shown */
	EXPECT_EQ(contrast_at(mark), 65);
	contrast_set(CONTRAST_UNITY);
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT_EQ(contrast_at(mark), CONTRAST_UNITY);
}

/*
 * design:colour "Colour presets": Native (the exact picture) until the store hands its values over;
 * a preset goes with the Contrast in one write, in the vertical blank while the picture shows, and
 * again at every show
 */
static void test_colour_preset(void)
{
	uint16_t mark;

	boot_to_active();
	EXPECT_EQ(last("colour_contrast_prepare", 0u)->arg[1], COLOUR_PRESET_NATIVE);
	mark = fake_calls();
	store_live[SV_COLOUR] = COLOUR_PRESET_WARM;
	svc_disp_values(store_live);
	gain_in_blank(mark);
	EXPECT(last("colour_contrast_prepare", mark)->arg[0] == CONTRAST_UNITY &&
		       last("colour_contrast_prepare", mark)->arg[1] == COLOUR_PRESET_WARM,
	       "%s", "warm while shown, the contrast kept");
	EXPECT(fake_find("colour_sharp", mark) < 0 && fake_find("colour_csc_set", mark) < 0, "%s",
	       "the preset alone: no sharpness write");
	mark = fake_calls();
	svc_disp_values(store_live);
	EXPECT_EQ(fake_calls(), mark); /* the preset in use */
	contrast_set(40u);
	svc_disp_pic_sync();
	EXPECT(last("colour_contrast_prepare", mark)->arg[0] == 40u &&
		       last("colour_contrast_prepare", mark)->arg[1] == COLOUR_PRESET_WARM,
	       "%s", "a contrast change keeps the preset");
	EXPECT_EQ(sv_max[SV_COLOUR], COLOUR_PRESET_CALIBRATED);
	/* the user colours: new values under the same preset are written too */
	mark = fake_calls();
	store_live[SV_COLOUR] = COLOUR_PRESET_USER;
	svc_disp_values(store_live);
	gain_in_blank(mark);
	EXPECT(last("colour_contrast_prepare", mark)->arg[1] == COLOUR_PRESET_USER &&
		       last("colour_srgb_set", mark)->arg[0] == COLOUR_TABLES_NONE,
	       "%s", "the user colours");
	mark = fake_calls();
	svc_disp_values(store_live);
	EXPECT_EQ(fake_calls(), mark);
	value_set(SV_BLACK_GREEN, 140u);
	gain_in_blank(mark);
	EXPECT(colour_user[COLOUR_USER_BLACK + 1u] == (140u ^ CONTRAST_BLACK_ZERO) &&
		       colour_user[0] == 0u && colour_user[COLOUR_USER_SAT] == 0u,
	       "%s", "each value in its place, the zero its default");
	value_set(SV_GAIN_BLUE, 200u);
	EXPECT_EQ(colour_user[2], 55u);
	value_set(SV_HUE, 0u);
	EXPECT_EQ(colour_user[COLOUR_USER_HUE], COLOUR_SATHUE_OFF);
	value_set(SV_HUE, COLOUR_SATHUE_OFF);
	value_set(SV_GAIN_BLUE, U8_MAX);
	value_set(SV_BLACK_GREEN, CONTRAST_BLACK_ZERO);
	svc_disp_pic_sync();
	store_live[SV_COLOUR] = COLOUR_PRESET_USER;
	mark = 0u;
	EXPECT_EQ(last("colour_contrast_prepare", mark)->arg[1], COLOUR_PRESET_USER);
	EXPECT_EQ(sv_default[SV_COLOUR], COLOUR_PRESET_NEUTRAL);
	/* out of the picture: kept, written at the next show */
	disp_run(EV_IN_LOST);
	mark = fake_calls();
	store_live[SV_COLOUR] = COLOUR_PRESET_COOL;
	svc_disp_values(store_live);
	EXPECT_EQ(fake_calls(), mark);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	disp_run(EV_TIMER);
	EXPECT(last("colour_contrast_prepare", mark)->arg[0] == 40u &&
		       last("colour_contrast_prepare", mark)->arg[1] == COLOUR_PRESET_COOL,
	       "%s", "the next show writes both");
	store_live[SV_COLOUR] = COLOUR_PRESET_NATIVE;
	contrast_set(CONTRAST_UNITY);
	svc_disp_pic_sync();
}

/*
 * the preset sRGB: the tables in a pass of their own, then the three stages with the gain stage in
 * the blank, the gain left to the Contrast; off in the blank; loaded again at every show
 */
static void test_colour_srgb(void)
{
	uint16_t mark;

	boot_to_active();
	EXPECT(last("colour_srgb_set", 0u)->arg[0] == COLOUR_TABLES_NONE &&
		       last("colour_srgb_load", 0u)->arg[1] == 0u,
	       "%s", "a show with the native preset");
	mark = fake_calls();
	fake_script("colour_srgb_load", (const uint16_t[]){ 1u, 0u }, 2u);
	store_live[SV_COLOUR] = COLOUR_PRESET_SRGB;
	svc_disp_values(store_live);
	svc_disp_pic_sync();
	EXPECT(last("colour_srgb_load", mark) && fake_find("scaler_blank_enter", mark) < 0 &&
		       fake_find("colour_srgb_set", mark) < 0,
	       "%s", "the load alone in its pass");
	mark = (uint16_t)fake_find("colour_srgb_load", mark);
	EXPECT(posted(SVC_SET, EV_SET_PICTURE, mark), "%s", "the next pass is posted");
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT(last("colour_contrast", mark) == last("scaler_blank_show", mark) + 1 &&
		       last("colour_srgb_set", mark) == last("colour_contrast", mark) + 1 &&
		       last("colour_srgb_set", mark)->arg[0] == COLOUR_TABLES_CHAIN &&
		       last("colour_sathue_set", mark) == last("colour_srgb_set", mark) + 1 &&
		       last("scaler_blank_leave", mark) == last("colour_sathue_set", mark) + 1,
	       "%s", "the stages and the gain in the blank");
	EXPECT_EQ(last("colour_contrast_prepare", mark)->arg[1],
		  U16(COLOUR_TABLES_CHAIN, COLOUR_PRESET_SRGB));
	/* no picture: the tables again, a part a pass, nothing else */
	disp_run(EV_IN_LOST);
	mark = fake_calls();
	fake_script("colour_srgb_load", (const uint16_t[]){ 1u, 0u }, 2u);
	svc_disp_pic_sync();
	EXPECT(last("colour_srgb_load", mark)->arg[1] == 1u &&
		       posted(SVC_SET, EV_SET_PICTURE, mark),
	       "%s", "a part, the next pass is posted");
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT(fake_calls() == mark + 1u, "%s", "the last part ends it");
	/* a new show: the stages on with the background still forced; it asks for the tables first
	 */
	mark = fake_calls();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	disp_run(EV_TIMER);
	EXPECT(last("colour_srgb_set", mark)->arg[0] == COLOUR_TABLES_CHAIN &&
		       last("colour_srgb_load", mark)->arg[0] == COLOUR_TABLES_CHAIN &&
		       last("colour_srgb_load", mark)->arg[1] == 0u &&
		       last("colour_srgb_load", mark) < last("colour_srgb_set", mark) &&
		       last("colour_srgb_set", mark) < last("scaler_background", mark),
	       "%s", "the show turns the stages on");
	EXPECT(posted(SVC_SET, EV_SET_PICTURE, mark), "%s",
	       "the clean-frame wait asks for the tables");
	mark = fake_calls();
	store_live[SV_COLOUR] = COLOUR_PRESET_NEUTRAL;
	svc_disp_values(store_live);
	svc_disp_pic_sync();
	EXPECT(last("colour_srgb_set", mark)->arg[0] == COLOUR_TABLES_NONE &&
		       last("colour_contrast_prepare", mark)->arg[1] == COLOUR_PRESET_NEUTRAL,
	       "%s", "off in the blank with the gains of the next preset");
	store_live[SV_COLOUR] = COLOUR_PRESET_NATIVE;
	svc_disp_values(store_live);
	svc_disp_pic_sync();
}

/* a pass of the stored table: nothing goes to the picture, the part @part is fetched and loaded */
static void calib_part(uint8_t part, uint16_t mark, const char *what)
{
	EXPECT(last("svc_calib_points", mark)->arg[0] == part &&
		       last("colour_srgb_points", mark)->arg[0] == part &&
		       fake_find("scaler_blank_show", mark) < 0 &&
		       fake_find("colour_srgb_set", mark) < 0 &&
		       posted(SVC_SET, EV_SET_PICTURE, mark),
	       "%s", what);
}

/*
 * design:colour "Calibrated": Neutral without a stored table; with one its curves go in parts, then
 * on with no gain cut; another table takes a picture without tables; a show does not wait for them
 */
static void test_colour_calibrated(void)
{
	uint16_t mark;

	boot_to_active();
	mark = fake_calls();
	svc_disp_calib();
	EXPECT_EQ(fake_calls(), mark); /* another preset: the table is no matter */
	fake_script("svc_calib_table", (const uint16_t[]){ 0u }, 1u);
	store_live[SV_COLOUR] = COLOUR_PRESET_CALIBRATED;
	svc_disp_values(store_live);
	svc_disp_pic_sync();
	EXPECT(last("colour_contrast_prepare", mark)->arg[1] == COLOUR_PRESET_NEUTRAL &&
		       last("colour_srgb_set", mark)->arg[0] == COLOUR_TABLES_NONE,
	       "%s", "no table: Neutral");
	/* the check after a boot found one */
	fake_script("svc_calib_table", (const uint16_t[]){ 1u }, 1u);
	mark = fake_calls();
	svc_disp_calib();
	EXPECT(posted(SVC_SET, EV_SET_PICTURE, mark), "%s", "a table: the next pass");
	fake_script("colour_srgb_load", (const uint16_t[]){ COLOUR_LOAD_POINTS + 95u }, 1u);
	fake_script("colour_srgb_points", (const uint16_t[]){ COLOUR_LOAD_MORE }, 1u);
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT_EQ(last("colour_srgb_load", mark)->arg[0], COLOUR_TABLES_CAL_A);
	calib_part(95u, mark, "a part alone in its pass");
	fake_script("colour_srgb_points", (const uint16_t[]){ COLOUR_LOAD_READY }, 1u);
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT(last("colour_contrast_prepare", mark)->arg[1] ==
			       U16(COLOUR_TABLES_CAL_A, COLOUR_PRESET_NATIVE) &&
		       last("colour_srgb_set", mark)->arg[0] == COLOUR_TABLES_CAL_A &&
		       last("scaler_blank_show", mark) < last("colour_srgb_set", mark) &&
		       !posted(SVC_SET, EV_SET_PICTURE, mark),
	       "%s", "on in the blank, no gain cut");
	/* a new table: from the other place */
	fake_script("svc_calib_table", (const uint16_t[]){ 2u }, 1u);
	svc_disp_calib();
	fake_script("colour_srgb_load",
		    (const uint16_t[]){ COLOUR_LOAD_CLEAR, COLOUR_LOAD_POINTS, COLOUR_LOAD_READY },
		    3u);
	fake_script("colour_srgb_points", (const uint16_t[]){ COLOUR_LOAD_MORE }, 1u);
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT(last("colour_srgb_load", mark)->arg[0] == COLOUR_TABLES_CAL_B &&
		       last("colour_contrast_prepare", mark)->arg[1] == COLOUR_PRESET_NEUTRAL &&
		       last("colour_srgb_set", mark)->arg[0] == COLOUR_TABLES_NONE &&
		       posted(SVC_SET, EV_SET_PICTURE, mark),
	       "%s", "the old one off first, with the white of Neutral");
	mark = fake_calls();
	svc_disp_pic_sync();
	calib_part(0u, mark, "then the parts");
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT_EQ(last("colour_srgb_set", mark)->arg[0], COLOUR_TABLES_CAL_B);
	/* a show before the table is loaded: Neutral at once, one part in it, the rest after it */
	disp_run(EV_IN_LOST);
	fake_script("colour_srgb_load", (const uint16_t[]){ COLOUR_LOAD_POINTS + 7u }, 1u);
	mark = fake_calls();
	svc_disp_pic_sync();
	calib_part(7u, mark, "no picture: a part for the next show");
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	mark = fake_calls();
	disp_run(EV_TIMER);
	EXPECT(last("colour_contrast_prepare", mark)->arg[1] ==
			       U16(COLOUR_TABLES_CAL_B, COLOUR_PRESET_NEUTRAL) &&
		       last("colour_srgb_points", mark) ==
			       fake_call_at((uint16_t)fake_find("colour_srgb_points", mark)) &&
		       posted(SVC_SET, EV_SET_PICTURE, mark),
	       "%s", "the show does not wait for the table");
	fake_script("colour_srgb_load", (const uint16_t[]){ COLOUR_LOAD_READY }, 1u);
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT(last("colour_contrast_prepare", mark)->arg[1] ==
			       U16(COLOUR_TABLES_CAL_B, COLOUR_PRESET_NATIVE) &&
		       last("colour_srgb_set", mark)->arg[0] == COLOUR_TABLES_CAL_B,
	       "%s", "then it goes on under the picture");
	/* a table with a matrix: its rows come with the first part, before the plan takes them */
	fake_script("svc_calib_table", (const uint16_t[]){ 3u }, 1u);
	svc_disp_calib();
	fake_script("colour_srgb_load",
		    (const uint16_t[]){ COLOUR_LOAD_POINTS, COLOUR_LOAD_POINTS + 1u,
					COLOUR_LOAD_READY },
		    3u);
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT(last("colour_srgb_load", mark)->arg[0] == COLOUR_TABLES_CAL_MX_A &&
		       last("colour_sathue_plan", mark)->arg[0] == COLOUR_TABLES_CAL_MX_A,
	       "%s", "the forms with a matrix");
	calib_part(0u, mark, "the first part of a table with a matrix");
	EXPECT(last("svc_calib_row", mark)->arg[0] == 2u &&
		       last("colour_sathue_row", mark)->arg[0] == 2u &&
		       last("colour_sathue_row", mark)->arg[1] == 2u &&
		       fake_find("colour_sathue_row", mark) < fake_find("svc_calib_points", mark),
	       "%s", "its matrix, before the buffer has the points");
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT(fake_find("colour_sathue_row", mark) < 0, "%s", "once");
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT(last("colour_contrast_prepare", mark)->arg[1] ==
			       U16(COLOUR_TABLES_CAL_MX_A, COLOUR_PRESET_NATIVE) &&
		       last("colour_srgb_set", mark)->arg[0] == COLOUR_TABLES_CAL_MX_A,
	       "%s", "on, no gain cut");
	/* a show before it is loaded: neither the table nor its matrix */
	disp_run(EV_IN_LOST);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	fake_script("colour_srgb_load", (const uint16_t[]){ COLOUR_LOAD_POINTS + 5u }, 1u);
	mark = fake_calls();
	disp_run(EV_TIMER);
	EXPECT(fake_find("colour_sathue_skip", mark) >= 0 &&
		       fake_find("colour_sathue_skip", mark) <
			       fake_find("colour_contrast_prepare", mark) &&
		       last("colour_contrast_prepare", mark)->arg[1] ==
			       U16(COLOUR_TABLES_CAL_MX_A, COLOUR_PRESET_NEUTRAL),
	       "%s", "a show without the matrix");
	fake_script("colour_srgb_load", (const uint16_t[]){ COLOUR_LOAD_READY }, 1u);
	svc_disp_pic_sync();
	fake_script("svc_calib_table", (const uint16_t[]){ 0u }, 1u);
	store_live[SV_COLOUR] = COLOUR_PRESET_NATIVE;
	svc_disp_values(store_live);
	svc_disp_pic_sync();
}

/* one gamma choice under a shown picture: the pass @load gives, then what goes in the blank */
static void gamma_pass(uint16_t load, uint8_t form, uint8_t preset, uint8_t tables, bool more,
		       const char *what)
{
	uint16_t mark = fake_calls();
	int blank;

	fake_script("colour_srgb_load", &load, 1u);
	svc_disp_pic_sync();
	EXPECT(last("colour_srgb_load", mark)->arg[0] == form, "%s", what);
	blank = fake_find("scaler_blank_show", mark);
	if (load == COLOUR_LOAD_MORE) {
		EXPECT(blank < 0 && fake_find("colour_srgb_set", mark) < 0, "%s", what);
	} else {
		EXPECT(last("colour_contrast_prepare", mark)->arg[1] == U16(tables, preset) &&
			       last("colour_srgb_set", mark)->arg[0] == tables && blank >= 0 &&
			       fake_find("colour_srgb_set", mark) > blank,
		       "%s", what);
	}
	EXPECT(posted(SVC_SET, EV_SET_PICTURE, mark) == more, "%s: the next pass", what);
}

/*
 * design:colour "Gamma": other tables than those in use take two blanks: the stages off with the
 * gains of the panel's own gamma, the parts, then on with the gains of the new table
 */
static void test_gamma_choice(void)
{
	static const uint8_t forms[COLOUR_GAMMA_CHOICES] = { COLOUR_TABLES_NONE, COLOUR_TABLES_LOW,
							     COLOUR_TABLES_NONE, COLOUR_TABLES_HIGH,
							     COLOUR_TABLES_SRGB };
	static const uint8_t chain[COLOUR_GAMMA_CHOICES] = {
		COLOUR_TABLES_CHAIN, COLOUR_TABLES_CHAIN_LOW, COLOUR_TABLES_CHAIN_MID,
		COLOUR_TABLES_CHAIN_HIGH, COLOUR_TABLES_CHAIN
	};
	uint16_t mark;
	uint8_t g;

	boot_to_active();
	store_live[SV_COLOUR] = COLOUR_PRESET_WARM;
	svc_disp_values(store_live);
	svc_disp_pic_sync();
	for (g = 0u; g < COLOUR_GAMMA_CHOICES; g++) {
		value_set(SV_GAMMA, g);
		if (g == COLOUR_GAMMA_NATIVE)
			continue; /* the choice in use */
		if (forms[g] != COLOUR_TABLES_NONE)
			gamma_pass(COLOUR_LOAD_MORE, forms[g], 0u, 0u, true, "a part");
		gamma_pass(COLOUR_LOAD_READY, forms[g], COLOUR_PRESET_WARM, forms[g], false,
			   "the table on with its gains");
	}
	/* sRGB law to 2.4: the table in use goes off first */
	value_set(SV_GAMMA, COLOUR_GAMMA_HIGH);
	gamma_pass(COLOUR_LOAD_CLEAR, COLOUR_TABLES_HIGH, COLOUR_PRESET_WARM, COLOUR_TABLES_NONE,
		   true, "off first");
	gamma_pass(COLOUR_LOAD_MORE, COLOUR_TABLES_HIGH, 0u, 0u, true, "then a part");
	gamma_pass(COLOUR_LOAD_READY, COLOUR_TABLES_HIGH, COLOUR_PRESET_WARM, COLOUR_TABLES_HIGH,
		   false, "then on");
	/* the preset sRGB with each law; its own white while its tables change */
	store_live[SV_COLOUR] = COLOUR_PRESET_SRGB;
	for (g = 0u; g < COLOUR_GAMMA_CHOICES; g++) {
		value_set(SV_GAMMA, g);
		gamma_pass(COLOUR_LOAD_CLEAR, chain[g], COLOUR_PRESET_NEUTRAL, COLOUR_TABLES_NONE,
			   true, "the chain off");
		gamma_pass(COLOUR_LOAD_READY, chain[g], COLOUR_PRESET_SRGB, chain[g], false,
			   "the chain on");
	}
	/* no blank comes: the tables in use go off outside it, the rest is written at once */
	value_set(SV_GAMMA, COLOUR_GAMMA_LOW);
	mark = fake_calls();
	fake_script("scaler_blank_enter", (const uint16_t[]){ 1u }, 1u);
	for (g = 0u; g < CONTRAST_SEEK_PASSES; g++)
		svc_disp_pic_sync();
	EXPECT(fake_find("colour_srgb_set", mark) < 0, "%s", "nothing before the seek ends");
	mark = fake_calls();
	fake_script("colour_srgb_load",
		    (const uint16_t[]){ COLOUR_LOAD_CLEAR, COLOUR_LOAD_MORE, COLOUR_LOAD_READY },
		    3u);
	svc_disp_pic_sync();
	EXPECT(fake_find("colour_srgb_set", mark) >= 0 &&
		       fake_call_at((uint16_t)fake_find("colour_srgb_set", mark))->arg[0] ==
			       COLOUR_TABLES_NONE &&
		       last("colour_srgb_set", mark)->arg[0] == COLOUR_TABLES_CHAIN_LOW &&
		       fake_find("scaler_blank_show", mark) < 0,
	       "%s", "at once");
	fake_script("scaler_blank_enter", (const uint16_t[]){ 0u }, 1u);
	store_live[SV_GAMMA] = COLOUR_GAMMA_NATIVE;
	store_live[SV_COLOUR] = COLOUR_PRESET_NATIVE;
	svc_disp_values(store_live);
	svc_disp_pic_sync();
}

/*
 * design:hdr: the transfer function of the source picks the chain of tables without an input event,
 * whatever the preset, the gamma choice and the Contrast are; they come back with an SDR signal
 */
static void test_hdr_signal(void)
{
	uint16_t mark;
	uint8_t i;

	boot_to_active();
	store_live[SV_COLOUR] = COLOUR_PRESET_WARM;
	store_live[SV_CONTRAST] = 70u;
	value_set(SV_GAMMA, COLOUR_GAMMA_HIGH);
	gamma_pass(COLOUR_LOAD_READY, COLOUR_TABLES_HIGH, COLOUR_PRESET_WARM, COLOUR_TABLES_HIGH,
		   false, "SDR");
	for (i = SVC_HDR_PQ; i <= SVC_HDR_HLG; i++) {
		uint8_t form = i == SVC_HDR_PQ ? COLOUR_TABLES_HDR : COLOUR_TABLES_HLG;

		svc_in.hdr = i;
		gamma_pass(COLOUR_LOAD_CLEAR, form, COLOUR_PRESET_NEUTRAL, COLOUR_TABLES_NONE, true,
			   "HDR: the tables in use off");
		gamma_pass(COLOUR_LOAD_READY, form, COLOUR_PRESET_SRGB, form, false, "HDR on");
		mark = fake_calls();
		svc_disp_pic_sync();
		EXPECT(fake_find("colour_srgb_load", mark) < 0, "%s", "no change: nothing done");
	}
	mark = fake_calls();
	contrast_set(80u);
	svc_disp_pic_sync();
	EXPECT(last("colour_contrast_prepare", mark)->arg[0] == CONTRAST_UNITY, "%s",
	       "the Contrast waits for an SDR signal");
	/* the preset Calibrated: the chain again, its parts before the picture as under any preset
	 */
	fake_script("svc_calib_table", (const uint16_t[]){ 1u }, 1u);
	store_live[SV_COLOUR] = COLOUR_PRESET_CALIBRATED;
	svc_disp_values(store_live);
	gamma_pass(COLOUR_LOAD_MORE, COLOUR_TABLES_HLG, 0u, 0u, true, "HDR under Calibrated");
	gamma_pass(COLOUR_LOAD_READY, COLOUR_TABLES_HLG, COLOUR_PRESET_SRGB, COLOUR_TABLES_HLG,
		   false, "HDR under Calibrated: its white");
	fake_script("svc_calib_table", (const uint16_t[]){ 0u }, 1u);
	store_live[SV_COLOUR] = COLOUR_PRESET_WARM;
	svc_disp_values(store_live);
	gamma_pass(COLOUR_LOAD_READY, COLOUR_TABLES_HLG, COLOUR_PRESET_SRGB, COLOUR_TABLES_HLG,
		   false, "HDR under Warm");
	svc_in.hdr = SVC_HDR_NONE;
	gamma_pass(COLOUR_LOAD_CLEAR, COLOUR_TABLES_HIGH, COLOUR_PRESET_WARM, COLOUR_TABLES_NONE,
		   true, "SDR again: the chain off");
	mark = fake_calls();
	gamma_pass(COLOUR_LOAD_READY, COLOUR_TABLES_HIGH, COLOUR_PRESET_WARM, COLOUR_TABLES_HIGH,
		   false, "the settings are back");
	EXPECT(last("colour_contrast_prepare", mark)->arg[0] == 80u, "%s", "the Contrast too");
	store_live[SV_CONTRAST] = CONTRAST_UNITY;
	store_live[SV_GAMMA] = COLOUR_GAMMA_NATIVE;
	store_live[SV_COLOUR] = COLOUR_PRESET_NATIVE;
	svc_disp_values(store_live);
	svc_disp_pic_sync();
}

/* one pass of a saturation change: what the matrix stage answers and what the pass does with it */
static uint16_t matrix_pass(uint16_t state, bool load, bool stages, bool more, const char *what)
{
	uint16_t mark = fake_calls();
	int show;

	fake_script("colour_sathue_prepare", &state, 1u);
	svc_disp_pic_sync();
	show = fake_find("scaler_blank_show", mark);
	EXPECT((show >= 0 && fake_find("colour_sathue_load", mark) > show) == load, "%s: load",
	       what);
	EXPECT((show >= 0 && fake_find("colour_sathue_set", mark) > show) == stages, "%s: stages",
	       what);
	EXPECT((fake_find("colour_contrast", mark) >= 0) == stages, "%s: gains", what);
	EXPECT(posted(SVC_SET, EV_SET_PICTURE, mark) == more, "%s: the next pass", what);
	return mark;
}

/*
 * design:colour "Saturation and hue": the values are computed in a pass of their own; under a
 * running stage they go a blank before the gains and the enables, which act a frame sooner
 */
static void test_sathue(void)
{
	uint16_t mark;
	uint8_t n;

	boot_to_active();
	EXPECT(last("colour_sathue_forget", 0u), "%s", "a show loads the values again");
	sat_change();
	(void)matrix_pass(COLOUR_MATRIX_MORE, false, false, true, "computed");
	(void)matrix_pass(COLOUR_MATRIX_MORE, false, false, true, "the next row");
	mark = matrix_pass(COLOUR_MATRIX_READY, false, true, false, "off to on");
	EXPECT(last("colour_sathue_set", mark) < last("scaler_blank_leave", mark) &&
		       last("colour_sathue_prepare", mark) > last("colour_contrast_prepare", mark),
	       "%s", "in the blank, after the white");
	sat_change();
	(void)matrix_pass(COLOUR_MATRIX_MORE, false, false, true, "computed again");
	/* no blank in this pass: nothing is written */
	fake_script("scaler_blank_enter", (const uint16_t[]){ 1u }, 1u);
	(void)matrix_pass(COLOUR_MATRIX_BLANK, false, false, true, "no blank");
	fake_script("scaler_blank_enter", (const uint16_t[]){ 0u }, 1u);
	mark = matrix_pass(COLOUR_MATRIX_BLANK, true, false, true, "the values alone");
	EXPECT(last("colour_sathue_load", mark) < last("scaler_blank_leave", mark), "%s",
	       "inside the blank");
	(void)matrix_pass(COLOUR_MATRIX_READY, false, true, false, "the rest in the next");
	/* the matrix runs beside other tables: a picture without both, then the change again */
	sat_change();
	fake_script("colour_sathue_plan", (const uint16_t[]){ 1u }, 1u);
	mark = matrix_pass(COLOUR_MATRIX_READY, false, true, true, "without the matrix");
	EXPECT(fake_find("colour_sathue_plan", mark) < fake_find("colour_contrast_prepare", mark) &&
		       last("colour_sathue_plan", mark)->arg[1] == 1u &&
		       last("colour_srgb_set", mark)->arg[0] == COLOUR_TABLES_NONE,
	       "%s", "planned before the gains, no tables");
	fake_script("colour_sathue_plan", (const uint16_t[]){ 0u }, 1u);
	(void)matrix_pass(COLOUR_MATRIX_READY, false, true, false, "with the new one");
	/* no blank comes at all: everything at once */
	fake_script("scaler_blank_enter", (const uint16_t[]){ 1u }, 1u);
	sat_change();
	for (n = 0u; n < CONTRAST_SEEK_PASSES; n++)
		(void)matrix_pass(COLOUR_MATRIX_BLANK, false, false, true, "seeks");
	mark = fake_calls();
	svc_disp_pic_sync();
	EXPECT(fake_find("colour_sathue_load", mark) >= 0 &&
		       fake_find("colour_sathue_load", mark) < fake_find("colour_sathue_set", mark),
	       "%s", "at once");
	/* a show: computed and written in one call */
	mark = fake_calls();
	fake_script("colour_sathue_prepare",
		    (const uint16_t[]){ COLOUR_MATRIX_MORE, COLOUR_MATRIX_MORE,
					COLOUR_MATRIX_READY },
		    3u);
	svc_disp_pic_show();
	EXPECT(fake_find("colour_sathue_forget", mark) >= 0 &&
		       fake_find("colour_sathue_set", mark) >
			       fake_find("colour_sathue_forget", mark),
	       "%s", "a show");
	fake_script("scaler_blank_enter", (const uint16_t[]){ 0u }, 1u);
}

/* the newest D-dither write since @from: on or off */
static void expect_dither(uint16_t from, bool on, const char *what)
{
	const struct fake_call *c = last("colour_dither", from);

	EXPECT(c, "%s: a dither write", what);
	if (c)
		EXPECT_EQ(c->arg[0], on);
}

/*
 * design:dither: on at every show by default; off at once in any state, on again at once while
 * shown and else at the next show; an unknown setting changes nothing
 */
static void test_dither(void)
{
	uint16_t mark;

	boot_to_active();
	expect_dither(0u, true, "default at the show");
	mark = fake_calls();
	EXPECT_EQ(svc_disp_dither_set(DITHER_SETTING_MAX + 1u), E_ARG);
	EXPECT_EQ(fake_calls(), mark);
	EXPECT_EQ(svc_disp_dither_set(DITHER_OFF), E_OK);
	expect_dither(mark, false, "off while shown");
	mark = fake_calls();
	EXPECT_EQ(svc_disp_dither_set(DITHER_ON), E_OK);
	expect_dither(mark, true, "on while shown");
	/* out of the picture: off at once, on waits for the show */
	disp_run(EV_IN_LOST);
	mark = fake_calls();
	EXPECT_EQ(svc_disp_dither_set(DITHER_OFF), E_OK);
	expect_dither(mark, false, "off out of the picture");
	mark = fake_calls();
	EXPECT_EQ(svc_disp_dither_set(DITHER_ON), E_OK);
	EXPECT(fake_find("colour_dither", mark) < 0, "on: no write out of the picture");
	EXPECT_EQ(svc_disp_dither_set(DITHER_OFF), E_OK);
	mark = fake_calls();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	disp_run(EV_TIMER);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 0u); /* shown */
	expect_dither(mark, false, "off kept at the next show");
	EXPECT_EQ(svc_disp_dither_set(DITHER_ON), E_OK);
}

/* a shown picture through one aspect change: plan again, no receiver write, no signal card */
static void aspect_change(uint8_t aspect, const char *id)
{
	uint16_t mark = fake_calls();

	EXPECT_EQ(svc_disp_aspect_set(aspect), E_OK);
	EXPECT(posted(SVC_DISP, EV_DISP_ASPECT, mark), "a new setting posts EV_DISP_ASPECT");
	disp_run(EV_DISP_ASPECT);
	EXPECT(posted(SVC_PANEL, EV_DISP_STREAM, mark), "stream update of the new plan");
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	stream_ok();
	disp_run(EV_TIMER);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 0u); /* shown again */
	expect_window(aspect_mode(id, aspect), mark);
	EXPECT(fake_find("hdmirx_phy_lock_begin", mark) < 0, "no receiver re-lock");
	EXPECT(!posted(SVC_OSD, EV_OSD_SIGNAL, mark), "a setting change shows no signal card");
}

/*
 * design:aspect: the setting re-plans a shown picture (1080p with V total 1560: Keep aspect
 * 2048 x 1152 letter box, 1:1 1920 x 1080, Full); an unchanged or unknown id posts nothing; a
 * change during the set-up or a hold is planned before the picture is shown
 */
static void test_aspect(void)
{
	const struct policy_vector *v = aspect_mode("A1080c", POLICY_ASPECT_AUTO);
	const struct policy_vector *b = aspect_mode("A1080b", POLICY_ASPECT_AUTO);
	uint16_t mark;

	boot_to_active();
	EXPECT_EQ(svc_disp_aspect(), POLICY_ASPECT_DEFAULT);
	disp_run(EV_IN_LOST);
	mark = fake_calls();
	publish_mode(v);
	disp_run(EV_IN_TIMING);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	stream_ok();
	disp_run(EV_TIMER);
	expect_window(v, mark);
	aspect_change(POLICY_ASPECT_NATIVE, "A1080c");
	aspect_change(POLICY_ASPECT_FULL, "A1080c");
	mark = fake_calls();
	EXPECT_EQ(svc_disp_aspect_set(POLICY_ASPECT_FULL), E_OK);
	EXPECT(!posted(SVC_DISP, EV_DISP_ASPECT, mark), "the same setting posts nothing");
	EXPECT_EQ(svc_disp_aspect_set(POLICY_ASPECT_COUNT), E_ARG);
	EXPECT_EQ(svc_disp_aspect(), POLICY_ASPECT_FULL);
	EXPECT(!posted(SVC_DISP, EV_DISP_ASPECT, mark), "an unknown setting posts nothing");
	/* a change while the panel writes the stream of another timing: that plan is never shown */
	disp_run(EV_IN_LOST);
	publish_mode(b);
	disp_run(EV_IN_TIMING); /* DS_STREAM: no answer yet */
	EXPECT_EQ(svc_disp_aspect_set(POLICY_ASPECT_AUTO), E_OK);
	disp_run(EV_DISP_ASPECT);
	mark = fake_calls();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	stream_ok();
	disp_run(EV_TIMER); /* the show plans again instead */
	EXPECT(posted(SVC_PANEL, EV_DISP_STREAM, mark), "planned again before the show");
	EXPECT(fake_find("scaler_watchdog_arm", mark) < 0, "the old plan is not shown");
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	stream_ok();
	disp_run(EV_TIMER);
	expect_window(b, mark);
	/* a change in a hold: the return of the same timing is not the fast path */
	disp_run(EV_IN_LOST);
	EXPECT_EQ(svc_disp_aspect_set(POLICY_ASPECT_NATIVE), E_OK);
	disp_run(EV_DISP_ASPECT);
	mark = fake_calls();
	disp_run(EV_IN_TIMING);
	EXPECT(posted(SVC_PANEL, EV_DISP_STREAM, mark), "a new set-up, not the fast path");
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	stream_ok();
	disp_run(EV_TIMER);
	expect_window(aspect_mode("A1080b", POLICY_ASPECT_NATIVE), mark);
	/* the AVI picture aspect changed in a hold: not the fast path either; then back to none */
	disp_run(EV_IN_LOST);
	svc_in.pic_aspect = POLICY_PIC_4_3;
	mark = fake_calls();
	disp_run(EV_IN_TIMING);
	EXPECT(posted(SVC_PANEL, EV_DISP_STREAM, mark), "a new picture aspect: a stream update");
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	stream_ok();
	disp_run(EV_TIMER);
	disp_run(EV_IN_LOST);
	svc_in.pic_aspect = POLICY_PIC_NONE;
	mark = fake_calls();
	disp_run(EV_IN_TIMING);
	EXPECT(posted(SVC_PANEL, EV_DISP_STREAM, mark),
	       "picture aspect none again: a stream update");
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	stream_ok();
	disp_run(EV_TIMER);
	expect_window(aspect_mode("A1080b", POLICY_ASPECT_NATIVE), mark);
	/* a plan that failed under one setting is made again at the next one (no new timing comes)
	 */
	fake_script("dpll_set_khz_step", (const uint16_t[]){ STEP_DONE + 1u }, 1u);
	EXPECT_EQ(svc_disp_aspect_set(POLICY_ASPECT_FULL), E_OK);
	disp_run(EV_DISP_ASPECT);
	mark = fake_calls();
	EXPECT_EQ(svc_disp_aspect_set(POLICY_ASPECT_AUTO), E_OK);
	disp_run(EV_DISP_ASPECT);
	EXPECT(fake_find("scaler_capture_window", mark) >= 0, "the failed plan is made again");
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	stream_ok();
	disp_run(EV_TIMER);
	expect_window(aspect_mode("A1080b", POLICY_ASPECT_AUTO), mark);
}

/* the region counts of an N30 frame whose display clock runs @ppm fast against the target */
static void fine_counts(double ppm)
{
	const double in_region = (T_V_ACTIVE - 1.0) * T_H_TOTAL + T_H_ACTIVE;
	const double in_frame = (double)T_V_TOTAL * T_H_TOTAL;
	/* the policy plan at N30: DH 2348, DV = the input V total, window = the input size */
	const double d_region = (T_V_ACTIVE - 1.0) * 2348.0 + T_H_ACTIVE;
	const double d_frame = (double)T_V_TOTAL * 2348.0 - DISP_TUNE_LAST_SHORT;

	fake_region_count[0] = 3000000u;
	fake_region_count[1] = (uint32_t)(3000000.0 * (d_region / d_frame) /
						  (in_region / in_frame) / (1.0 + ppm / 1e6) +
					  0.5);
}

/*
 * a new plan: frame sync on, the region counts over two input frames + slack, read, the code steps
 * of lib/disp_tune applied with dpll_trim() before the clean frames; the same steps as the math
 * with the plan's geometry (a field of the wrong plan value changes them); once per DPLL code: a
 * return after a loss and a glitch return run no counts, a refused read keeps the code
 */
/* one tick of the frame wait: did it end (the clean frames were judged)? */
static bool tune_tick(uint16_t mark)
{
	fake_now++;
	svc_disp_run(EV_TIMER);
	return fake_find("scaler_faults", mark) >= 0;
}

/* ticks until the clean-frame wait of a glitch return ends, with the frame starts of @seen */
static uint16_t tune_ticks(const uint16_t *seen, uint8_t len)
{
	uint16_t mark;
	uint16_t n = 0u;

	boot_to_active(); /* and an empty call log: a wait logs two calls a tick */
	disp_run(EV_IN_GLITCH);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	fake_script("scaler_frame_seen", seen, len);
	mark = fake_calls();
	disp_run(EV_IN_RESUME);
	EXPECT(fake_find("scaler_frame_seen", mark) > fake_find("scaler_faults_clear", mark), "%s",
	       "the wait begins after the faults are cleared");
	do
		n++;
	while (!tune_tick(mark) && n < 1000u);
	EXPECT_EQ(last("scaler_background", mark)->arg[0], 0u);
	return n;
}

/*
 * the frame wait of a tune: two frame periods when two frame starts came in them; a start before
 * the wait does not count. With less it ends after three frames by the clock.
 * N30: 1000 x 2128 x 1545 / 98633 kHz = 33.4 ms -> 34 ms
 */
static void test_tune_frames(void)
{
	/* the first look is the one at the start of the wait */
	EXPECT_EQ(tune_ticks((const uint16_t[]){ 0u, 1u, 0u, 1u, 0u }, 5u), 34u * 2u + 1u);
	EXPECT_EQ(tune_ticks((const uint16_t[]){ 1u, 1u, 0u }, 3u), 34u * 3u + 1u);
	EXPECT_EQ(tune_ticks((const uint16_t[]){ 0u }, 1u), 34u * 3u + 1u);
}

/* the panel's CRC copy cleared the DVS event in the wait: the counted frame starts show the picture
 */
static void test_tune_dvs_taken(void)
{
	uint16_t mark;
	uint16_t n = 0u;

	boot_to_active();
	disp_run(EV_IN_GLITCH);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 0u }, 2u);
	fake_script("scaler_frame_seen", (const uint16_t[]){ 0u, 1u, 0u, 1u, 0u }, 5u);
	mark = fake_calls();
	disp_run(EV_IN_RESUME);
	while (!tune_tick(mark) && n < 1000u)
		n++;
	EXPECT_EQ(svc_disp_shown(), true);

	/* no frame start counted and no DVS event: not shown */
	disp_run(EV_IN_GLITCH);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 0u }, 2u);
	fake_script("scaler_frame_seen", (const uint16_t[]){ 0u }, 1u);
	disp_run(EV_IN_RESUME);
	disp_run(EV_TIMER);
	EXPECT_EQ(svc_disp_shown(), false);
}

static void test_fine_tune(void)
{
	struct disp_tune_in in;
	int16_t want = 0;
	uint16_t mark;
	int16_t got;

	fake_reset();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	fine_counts(300.0);
	disp_run(EV_START);
	publish();
	disp_run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	disp_run(EV_PNL_STREAM_OK);
	EXPECT(fake_find("measure_region_start", 0) > fake_find("scaler_frame_sync", 0),
	       "counts start after frame sync on");
	EXPECT(fake_find("scaler_faults_clear", 0) < 0, "no clean-frame wait during the counts");
	EXPECT_EQ(last("k_timer_start", 0)->arg[1], 0u); /* the frame starts are polled */
	mark = fake_calls();
	disp_run(EV_TIMER);
	memset(&in, 0, sizeof(in));
	in.count_in = fake_region_count[0];
	in.count_disp = fake_region_count[1];
	in.in_h_total = T_H_TOTAL;
	in.in_v_total = T_V_TOTAL;
	in.in_h_active = T_H_ACTIVE;
	in.in_v_active = T_V_ACTIVE;
	in.dh_total = 2348u;
	in.dv_total = T_V_TOTAL;
	in.win_w = T_H_ACTIVE;
	in.win_h = T_V_ACTIVE;
	in.code = 0u; /* dpll_code() of the fake */
	EXPECT_EQ(disp_tune_steps(&in, &want), E_OK);
	EXPECT(want < 0, "300 ppm fast: steps down (%d)", want);
	EXPECT(fake_find("measure_region_read", mark) >= 0, "counts read");
	EXPECT(fake_find("dpll_trim", mark) > fake_find("measure_region_read", mark),
	       "trim after the read");
	got = fake_find("dpll_trim", mark) >= 0 ? (int16_t)last("dpll_trim", mark)->arg[0] : 0;
	EXPECT_EQ(got, want);
	EXPECT(fake_find("scaler_faults_clear", mark) > fake_find("dpll_trim", mark),
	       "clean frames after the trim");
	disp_run(EV_TIMER); /* clean frames: shown */
	EXPECT(fake_find("scaler_watchdog_arm", mark) >= 0, "shown after the fine tune");

	/* a return after a loss (same plan, no DPLL write): no counts */
	disp_run(EV_IN_LOST);
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	publish();
	mark = fake_calls();
	disp_run(EV_IN_TIMING);
	EXPECT(fake_find("measure_region_start", mark) < 0, "return: no fine tune");
	disp_run(EV_TIMER);
	/* a glitch return: no counts */
	disp_run(EV_IN_GLITCH);
	mark = fake_calls();
	disp_run(EV_IN_RESUME);
	EXPECT(fake_find("measure_region_start", mark) < 0, "glitch return: no fine tune");

	/* a new plan whose counts are refused: no trim, the clean frames follow */
	fake_reset();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	fake_script("measure_region_read", (const uint16_t[]){ E_MEAS }, 1u);
	disp_run(EV_START);
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	EXPECT(fake_find("measure_region_read", 0) >= 0, "refused: counts read");
	EXPECT(fake_find("dpll_trim", 0) < 0, "refused read: no trim");
	EXPECT(fake_find("scaler_faults_clear", 0) >= 0, "refused read: clean frames");
	/* counts of other units (display count half the input): the math refuses, no trim */
	fake_reset();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	fake_region_count[0] = 0x162C41u; /* pair */
	fake_region_count[1] = 0x0B15DAu;
	disp_run(EV_START);
	publish();
	disp_run(EV_IN_TIMING);
	stream_ok();
	EXPECT(fake_find("dpll_trim", 0) < 0, "half count: no trim");
}

/*
 * the repetition factor goes to the policy only when the measure still has the copies: a factor the
 * receiver took out leaves the set-up of the picture as without one
 */
static uint16_t repeat_window(uint8_t rep)
{
	const struct fake_call *c;

	fake_reset();
	disp_run(EV_START);
	publish();
	svc_in.pixel_rep = rep;
	disp_run(EV_IN_TIMING);
	c = last("scaler_display_act", 0);
	return c ? c->arg[0] : 0u;
}

static void test_repeat(void)
{
	uint16_t w = repeat_window(POLICY_PIXEL_REP_NONE);

	EXPECT(w != 0u, "a window (%u)", w);
	EXPECT_EQ(repeat_window(2u), w);
	EXPECT(repeat_window(2u | SVC_REP_KEPT) != w, "copies kept: a window for half the pixels");
}

/*
 * the decision runs in steps (design:mode-policy cost): nothing is written before its end; a loss
 * in between ends it; a new timing, a new aspect setting or another decision in the work arena
 * (svc_dp in DP builds, the updater) starts it again, with the same plan at the end
 */
static void test_plan_steps(void)
{
	uint16_t mark;
	uint8_t steps = 0u;
	uint8_t passes;
	struct policy_in in = { T_PCLK_KHZ, T_H_TOTAL, T_V_TOTAL, T_H_ACTIVE, T_V_ACTIVE,
				1u,         false,     false,     0u };
	struct policy_panel pan = { 640u, 480u, 10u };
	struct mode_decision d;

	fake_reset();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	disp_run(EV_START);
	publish();
	fake_plan_due = false;
	svc_disp_run(EV_IN_TIMING);
	EXPECT(fake_plan_due, "the first step posted");
	EXPECT_EQ(fake_find("scaler_capture_window", 0), -1);
	while (fake_plan_due && steps < 100u) {
		fake_plan_due = false;
		svc_disp_run(EV_DISP_PLAN);
		steps++;
	}
	EXPECT(steps > 2u && steps < 100u, "a few steps (%u)", steps);
	EXPECT(fake_find("scaler_capture_window", 0) >= 0, "set-up after the last step");

	/*
	 * after the decision's end the plan, the sync delay and the set-up, each a pass of its
	 * own: a foreign write into the decision's values after its end starts nothing again
	 * (three passes left); the plan and the delay are kept outside the arena, so another arena
	 * user before the set-up changes nothing
	 */
	fake_reset();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	disp_run(EV_START);
	publish();
	fake_plan_due = false;
	svc_disp_run(EV_IN_TIMING);
	for (passes = 3u; passes < steps; passes++) {
		fake_plan_due = false;
		svc_disp_run(EV_DISP_PLAN);
	}
	work_arena.bytes[sizeof(struct long_div) + 7u] ^= 0x5Au;
	EXPECT(fake_plan_due, "the plan pass posted");
	fake_plan_due = false;
	svc_disp_run(EV_DISP_PLAN);
	EXPECT(fake_plan_due, "the sync delay pass posted");
	mark = fake_calls();
	fake_plan_due = false;
	svc_disp_run(EV_DISP_PLAN);
	EXPECT(fake_plan_due, "the set-up pass posted");
	/* the delay is worked out only: no register write */
	EXPECT_EQ(fake_find("scaler_sync_delay", mark), -1);
	EXPECT_EQ(fake_find("scaler_capture_window", 0), -1);
	(void)mode_policy_decide(&in, POLICY_ASPECT_FULL, &pan, &d);
	mark = fake_calls();
	fake_plan_due = false;
	svc_disp_run(EV_DISP_PLAN);
	EXPECT(!fake_plan_due, "no pass after the set-up");
	EXPECT(fake_find("scaler_capture_window", mark) >= 0, "set-up in the last pass");
	stream_ok();
	EXPECT_EQ(last("scaler_display_timing", 0)->arg[0], 2348u);
	EXPECT_EQ(svc_stream.s.v_total, 1545u);

	/* a loss between the plan and its set-up: no set-up, the return plans again */
	fake_reset();
	disp_run(EV_START);
	publish();
	fake_plan_due = false;
	svc_disp_run(EV_IN_TIMING);
	for (passes = 1u; passes < steps; passes++) {
		fake_plan_due = false;
		svc_disp_run(EV_DISP_PLAN);
	}
	svc_disp_run(EV_IN_LOST);
	mark = fake_calls();
	fake_plan_due = false;
	disp_run(EV_DISP_PLAN);
	EXPECT_EQ(fake_find("scaler_capture_window", mark), -1);
	fake_plan_due = false;
	svc_disp_run(EV_IN_TIMING);
	EXPECT(fake_plan_due, "a new decision after the loss");
	disp_run(EV_DISP_PLAN);
	stream_ok();
	EXPECT_EQ(last("scaler_display_timing", 0)->arg[0], 2348u);

	/* a loss between two steps: the next step does nothing, the return plans again */
	fake_reset();
	disp_run(EV_START);
	publish();
	fake_plan_due = false;
	svc_disp_run(EV_IN_TIMING);
	svc_disp_run(EV_IN_LOST);
	mark = fake_calls();
	disp_run(EV_DISP_PLAN);
	EXPECT_EQ(fake_find("scaler_capture_window", mark), -1);
	EXPECT(!fake_plan_due, "no step after the loss");
	disp_run(EV_IN_TIMING);
	stream_ok();
	EXPECT_EQ(last("scaler_display_timing", 0)->arg[0], 2348u);

	/* another decision in the arena between two steps: started again, the same plan; then a
	 * foreign write into the arena the same
	 */
	fake_reset();
	disp_run(EV_START);
	publish();
	fake_plan_due = false;
	svc_disp_run(EV_IN_TIMING);
	fake_plan_due = false;
	svc_disp_run(EV_DISP_PLAN);
	(void)mode_policy_decide(&in, POLICY_ASPECT_FULL, &pan, &d);
	mark = fake_calls();
	disp_run(EV_DISP_PLAN);
	stream_ok();
	EXPECT(fake_find("scaler_capture_window", mark) >= 0, "set-up after the new start");
	EXPECT_EQ(last("scaler_display_timing", 0)->arg[0], 2348u);
	EXPECT_EQ(svc_stream.s.v_total, 1545u);
	fake_reset();
	disp_run(EV_START);
	publish();
	fake_plan_due = false;
	svc_disp_run(EV_IN_TIMING);
	fake_plan_due = false;
	svc_disp_run(EV_DISP_PLAN);
	/* a value of the decision (the long division operands before them are scratch) */
	work_arena.bytes[sizeof(struct long_div) + 7u] ^= 0x5Au;
	disp_run(EV_DISP_PLAN);
	stream_ok();
	EXPECT_EQ(last("scaler_display_timing", 0)->arg[0], 2348u);
	EXPECT_EQ(svc_stream.s.v_total, 1545u);

	/* a new setting between two steps: the decision starts again with it */
	fake_reset();
	disp_run(EV_START);
	publish();
	fake_plan_due = false;
	svc_disp_run(EV_IN_TIMING);
	EXPECT_EQ(svc_disp_aspect_set(POLICY_ASPECT_FULL), E_OK);
	EXPECT(posted(SVC_DISP, EV_DISP_ASPECT, 0u), "aspect event");
	disp_run(EV_DISP_ASPECT);
	stream_ok();
	EXPECT(fake_find("scaler_capture_window", 0) >= 0, "set-up with the new setting");
	EXPECT_EQ(svc_disp_aspect_set(POLICY_ASPECT_DEFAULT), E_OK);
	disp_run(EV_DISP_ASPECT);
}

#if SILMA_DP
/* the input service of the DP build as far as the display service asks it */
static uint8_t in_refused;  /* svc_input_refused() answer */
static unsigned int n_long; /* svc_dp_long() calls */

void svc_dp_long(void)
{
	n_long++;
}

uint8_t svc_input_refused(struct mode_decision XDATA *d)
{
	if (in_refused != 0u) {
		memset(d, 0, sizeof(*d));
		d->reason = POLICY_REASON_HT_COUNTER;
		d->unit = POLICY_UNIT_PX;
		d->lim_hi = 4095u;
	}
	return in_refused;
}

uint8_t svc_input_glitch_old(void)
{
	return 0u;
}

void svc_input_armed(void)
{
	k_post(SVC_HDMI, EV_DISP_ARMED);
}

struct dprx_mode XDATA dprx_mode;
struct svc_in_timing XDATA svc_in_dp;
static uint8_t in_named = SVC_NAMED_HDMI;

uint8_t svc_input_named(void)
{
	return in_named;
}

/*
 * The window's start behind the display V sync, whole display lines: these gave the picture of the
 * fixed timing on the board, at 60 Hz. 1920x1200 at 10 bits only with 3
 */
static void test_vary_dp_scaled(void)
{
	static const struct {
		uint32_t khz;
		uint16_t h_total;
		uint16_t h_active;
		uint16_t v_total;
		uint16_t v_active;
		uint16_t start;
	} m[] = {
		{ 197266u, 2128u, 2048u, 1545u, 1536u, 3u },
		{ 148500u, 2200u, 1920u, 1125u, 1080u, 4u },
		{ 189700u, 2080u, 1920u, 1520u, 1200u, 3u }, /* 1280 lines of the panel */
		{ 162000u, 2160u, 1600u, 1250u, 1200u, 3u },
		{ 154000u, 2080u, 1920u, 1235u, 1200u, 3u },
		{ 65000u, 1344u, 1024u, 806u, 768u, 5u },
		{ 88750u, 1600u, 1440u, 926u, 900u, 4u },
		{ 268500u, 2720u, 2560u, 1646u, 1600u, 2u },
		{ 74250u, 1650u, 1280u, 750u, 720u, 6u },
	};
	uint16_t mark;
	unsigned int i;

	in_named = SVC_NAMED_DP;
	dprx_mode.vary = 0x80u;
	for (i = 0u; i < ARRAY_SIZE(m); i++) {
		mark = fake_calls();
		disp_run(EV_IN_LOST);
		fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
		publish();
		svc_in.t.h_total = m[i].h_total;
		svc_in.t.h_active = m[i].h_active;
		svc_in.t.v_total = m[i].v_total;
		svc_in.t.v_active = m[i].v_active;
		svc_in.t.pixel_khz = m[i].khz;
		svc_in.t.h_period = (uint16_t)(CHIP_MEAS_CLK_KHZ * m[i].h_total / m[i].khz);
		svc_in.w.h_start = 18u;
		svc_in.w.h_end = 17u + m[i].h_active;
		svc_in.w.v_start = 0u;
		svc_in.w.v_end = m[i].v_active - 1u;
		svc_in_dp = svc_in;
		disp_run(EV_IN_TIMING);
		EXPECT(last("scaler_display_bg_at", mark) &&
			       last("scaler_display_bg_at", mark)->arg[1] == m[i].start,
		       "%u x %u: window %d lines after the V sync", m[i].h_active, m[i].v_active,
		       last("scaler_display_bg_at", mark) ?
			       (int)last("scaler_display_bg_at", mark)->arg[1] :
			       -1);
	}
}

/*
 * design:vrr on the DP input: a stream whose V blank may change. The watchdog and the free run
 * come from the longest frame (2.3 ms of 46.35 kHz lines = 106, 1642 lines), the display's V sync
 * follows the input's at once and the panel's first line stands 3 lines behind it
 */
static void test_vary_dp(void)
{
	static const struct {
		uint8_t named;
		uint8_t vary;
		uint8_t plan; /* a new plan: the line time first known, another kind of made syncs
			       */
		uint16_t wd;
	} t[] = {
		{ SVC_NAMED_DP, 0u, 1u, 1610u },      { SVC_NAMED_DP, 0x80u, 1u, 1707u },
		{ SVC_NAMED_DP, 0x80u, 0u, 1707u },   { SVC_NAMED_DP, 0u, 1u, 1610u },
		{ SVC_NAMED_HDMI, 0x80u, 0u, 1610u }, /* the other input is shown */
	};
	uint16_t mark;
	unsigned int i;
	bool on;

	boot_to_active();
	for (i = 0u; i < ARRAY_SIZE(t); i++) {
		mark = fake_calls();
		in_named = t[i].named;
		dprx_mode.state = DPRX_MODE_OK;
		dprx_mode.vary = t[i].vary;
		on = t[i].wd != 1610u;
		disp_run(EV_IN_LOST);
		fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
		publish();
		if (on) {
			svc_in.w.h_start = 18u;
			svc_in.w.v_start = 0u;
		}
		/* its start is measured: a line more or less is no other plan */
		if (t[i].named == SVC_NAMED_HDMI)
			svc_in.w.v_start++;
		/* as the receiver's stream part gives it: measure clocks of a line */
		svc_in.t.h_period = (uint16_t)(CHIP_MEAS_CLK_KHZ * T_H_TOTAL / T_PCLK_KHZ);
		svc_in_dp = svc_in;
		disp_run(EV_IN_TIMING);
		stream_ok();
		disp_run(EV_TIMER);
		EXPECT(svc_disp_shown(), "%u: no picture", i);
		EXPECT((fake_find("dpll_set_khz_step", mark) >= 0) == (t[i].plan != 0u),
		       "%u: new plan %u wanted", i, t[i].plan);
		EXPECT_EQ(last("scaler_display_wd", mark)->arg[0], t[i].wd);
		EXPECT_EQ(last("scaler_free_run_total", mark)->arg[0], (on ? 1642u : 1611u));
		/* the OSD goes with the window, its line offset (OSD_FIX_GLOBAL_VOFF) never below 0
		 */
		EXPECT_EQ(last("osd_shift", mark)->arg[0],
			  (uint8_t)(last("scaler_display_bg_at", mark)->arg[1] - panel.v_start));
		if (on) {
			EXPECT_EQ(last("scaler_display_bg_at", mark)->arg[1], 3u);
			EXPECT(panel.v_start - 2u <= OSD_FIX_GLOBAL_VOFF,
			       "%u: OSD above the V sync", i);
			/* the first line of the picture, one after the receiver's V start 0 */
			EXPECT_EQ(last("scaler_capture_window", mark)->arg[0], 1u);
			EXPECT_EQ(last("scaler_capture_window", mark)->arg[1], 0u);
			EXPECT_EQ(svc_disp_sync_clocks(), 80u);
		}
	}
	test_vary_dp_scaled();
	in_named = SVC_NAMED_HDMI;
}

/* a timing its receiver refused: black, the refused card, no plan, even for the held timing */
static void test_receiver_refused(void)
{
	uint16_t from;

	boot_to_active();
	EXPECT(!svc_disp_refused(), "%s", "a picture: not refused");
	from = fake_calls();
	in_refused = 1u;
	disp_run(EV_IN_TIMING); /* the same timing, now on a link too slow for it */
	EXPECT(svc_disp_refused(), "%s", "refused: said so");
	EXPECT(!svc_disp_shown() && last("scaler_frame_sync", from) &&
		       last("scaler_frame_sync", from)->arg[0] == 0u,
	       "%s", "refused: the picture goes black");
	EXPECT(posted(SVC_OSD, EV_OSD_UNSUPP, from) && !posted(SVC_OSD, EV_OSD_SIGNAL, from), "%s",
	       "refused: its card");
	EXPECT(!posted(SVC_PANEL, EV_DISP_STREAM, from) && !posted(SVC_DISP, EV_DISP_PLAN, from),
	       "%s", "refused: no plan, no stream");
	EXPECT(svc_disp_refusal()->reason == POLICY_REASON_HT_COUNTER &&
		       svc_disp_refusal()->lim_hi == 4095u,
	       "%s", "the card's facts are the receiver's");
	from = fake_calls();
	disp_run(EV_TIMER);
	EXPECT(fake_calls() == from, "%s", "nothing is tried again by itself");
	(void)svc_disp_aspect_set(POLICY_ASPECT_NATIVE);
	disp_run(EV_DISP_ASPECT);
	EXPECT(!posted(SVC_OSD, EV_OSD_UNSUPP, from) && !posted(SVC_PANEL, EV_DISP_STREAM, from),
	       "%s", "a new aspect: still refused, no second card");
	(void)svc_disp_aspect_set(POLICY_ASPECT_DEFAULT);
	EXPECT(svc_disp_refused(), "%s", "a new aspect: still refused");
	disp_run(EV_IN_LOST);
	EXPECT(!svc_disp_refused(), "%s", "the refused source is gone: nothing is refused");
	in_refused = 0u;
	from = fake_calls();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	n_long = 0u;
	n_steps = 0u;
	disp_run(EV_IN_TIMING);
	EXPECT(n_steps > 2u && n_long == n_steps, "each of %u plan steps holds the DP source (%u)",
	       n_steps, n_long);
	stream_ok();
	disp_run(EV_TIMER);
	EXPECT(svc_disp_shown() && posted(SVC_OSD, EV_OSD_SIGNAL, from), "%s",
	       "the same timing accepted: planned anew and shown");
}

/* the sync delay of the mode @v with @deep, planned from a lost input */
static uint32_t deep_delay(const struct policy_vector *v, bool deep)
{
	disp_run(EV_IN_LOST);
	publish_mode(v);
	svc_in.deep = deep;
	disp_run(EV_IN_TIMING);
	stream_ok();
	EXPECT(scaler_deep == deep, "%s: line buffer format", v->id);
	return svc_disp_sync_clocks();
}

/*
 * more than 8 bits a component: the 30-bit line buffer, planned anew also at the held timing; the
 * sync delay stays that of 8 bits, with a height scale-up too (spec/video/disp_plan.tsv sync_dt_up)
 */
static void test_deep(void)
{
	const struct policy_vector *up = NULL;
	uint32_t plain;
	uint16_t from;
	size_t i;

	boot_to_active();
	plain = svc_disp_sync_clocks();
	EXPECT(!scaler_deep, "%s", "8 bits: 24-bit line buffer");
	disp_run(EV_IN_LOST);
	svc_in.deep = true;
	from = fake_calls();
	disp_run(EV_IN_TIMING);
	EXPECT(posted(SVC_PANEL, EV_DISP_STREAM, from), "%s", "held timing, deeper: a new plan");
	stream_ok();
	EXPECT(scaler_deep && svc_disp_sync_clocks() == plain, "%s", "1:1: 30 bits, the same Dt");
	disp_run(EV_IN_LOST);
	svc_in.w.h_start += 2u;
	svc_in.w.h_end += 2u;
	from = fake_calls();
	disp_run(EV_IN_TIMING);
	EXPECT(posted(SVC_PANEL, EV_DISP_STREAM, from), "%s", "10 to 12 bits: another start");
	stream_ok();
	disp_run(EV_IN_LOST);
	from = fake_calls();
	disp_run(EV_IN_TIMING);
	EXPECT(!posted(SVC_PANEL, EV_DISP_STREAM, from), "%s", "same depth: the fast return");
	for (i = 0u; i < ARRAY_SIZE(policy_vectors) && !up; i++)
		if (policy_vectors[i].aspect == POLICY_ASPECT_AUTO &&
		    policy_vectors[i].ret == E_OK && policy_vectors[i].h_active == 1920u &&
		    policy_vectors[i].v_active == 1080u)
			up = &policy_vectors[i];
	EXPECT(up, "%s", "a 1920x1080 row");
	if (!up)
		return;
	plain = deep_delay(up, false);
	EXPECT(deep_delay(up, true) == plain, "%s: the same Dt at both depths", up->id);
	EXPECT(deep_delay(up, false) == plain, "%s", "back at 8 bits: as before");
}
#else
static void test_deep(void)
{
}

static void test_receiver_refused(void)
{
}

static void test_vary_dp(void)
{
}
#endif

int main(void)
{
	/* design:aspect: no EV_START reaches the service at boot, the cleared memory is the default
	 */
	EXPECT_EQ(svc_disp_aspect(), POLICY_ASPECT_DEFAULT);
	test_no_panel();
#if SILMA_VRR
	test_vary_totals();
	test_vary_relock();
#endif
	test_loss_and_return();
	test_refused_dark();
	test_return_faults_cleared();
	test_lost_in_stream();
	test_return_vtotal_new_plan();
	test_failures();
	test_field_not_for_picture();
	test_trip();
	test_hold_retry();
	test_fifo_retry();
	test_stream_refused();
	test_stream_refused_video();
	test_stream_late_ok();
	test_stream_refused_bringup();
	test_glitch();
	test_glitch_in_hold();
	test_avmute_park();
	test_rate_change();
	test_mode_change();
	test_aspect();
	test_cut_1to1();
	test_short_blank();
	test_range();
	test_deep();
	test_values();
	test_sharp();
	test_ycc();
	test_contrast();
	test_colour_preset();
	test_colour_srgb();
	test_colour_calibrated();
	test_gamma_choice();
	test_hdr_signal();
	test_sathue();
	test_dither();
	test_tune_frames();
	test_tune_dvs_taken();
	test_fine_tune();
	test_repeat();
	test_plan_steps();
	test_receiver_refused();
	test_vary_dp();
	test_osd_shift(); /* last: it leaves another mode and aspect behind */
	return expect_summary("svc_disp");
}
