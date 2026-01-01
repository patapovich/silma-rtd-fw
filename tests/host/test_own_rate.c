// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of a display with a frame rate of its own (images with FRAMEMEM=1,
 * spec/board/rtd2556t_97.md "Frame memory"): which inputs get such a plan and which keep the one
 * they had, its numbers, and the way of svc/svc_disp.c into and out of it on the fake verbs.
 */
#ifndef SILMA_FRAMEMEM
#define SILMA_FRAMEMEM 1 /* the style gate reads this file without the Makefile's switch */
#endif
#include <string.h>

#include "ip/scaler/scaler.h"
#include "lib/mode_policy.h"
#include "lib/panel.h"
#include "panel_policy.h"
#include "svc/svc.h"
#include "tests/host/expect.h"
#include "tests/host/fake_ip/fake_ip.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

uint8_t XDATA scaler_store;
uint8_t XDATA svc_mem_state;
struct scaler_fields XDATA scaler_fields;

static int entries, exits, in_memory;
static uint32_t guard_len;
static uint8_t guard_rate;
static uint8_t fields_plans; /* bit SCALER_SHOW_*: that way was planned */

static int turns, too_large; /* entries of a turned picture; 1: it does not fit */
static uint8_t turned_early;

uint8_t scaler_store_in(uint8_t early)
{
	if (scaler_store != SCALER_STORE_TURN || svc_in.field != SVC_FIELD_NONE || too_large)
		return 0u; /* the plain path is another test's (C5 4F) */
	if (in_memory)
		return SCALER_STORE_THERE;
	turns++;
	in_memory = SCALER_STORE_TURN;
	turned_early = early;
	return 1u;
}

void scaler_fields_plan(uint8_t show, const struct scale_pass *up)
{
	(void)up;
	EXPECT(svc_in.field != SVC_FIELD_NONE, "no interlaced input here: %u", show);
	fields_plans |= (uint8_t)(1u << show);
}

uint8_t scaler_store_out(void)
{
	uint8_t was = (uint8_t)in_memory;

	exits += in_memory != 0;
	in_memory = 0;
	return was;
}

void scaler_store_own(uint32_t len, uint8_t rate)
{
	entries++;
	in_memory = 1;
	guard_len = len;
	guard_rate = rate;
}

struct mode {
	const char *id;
	uint32_t khz;
	uint16_t ht, vt, w, h;
	uint8_t own; /* 1: a plan of its own rate with the memory, a refusal without */
	uint16_t win_w, win_h;
	uint8_t rate; /* of the write guard */
	uint32_t len;
};

/* DMT and CVT timings; the lengths: h x floor(101160 x h / win_h) / 1000 */
static const struct mode modes[] = {
	{ "640x480@72", 31500u, 832u, 520u, 640u, 480u, 1u, 2048u, 1536u, 38u, 15173u },
	{ "640x480@75", 31500u, 840u, 500u, 640u, 480u, 1u, 2048u, 1536u, 38u, 15173u },
	{ "720x400@70", 28322u, 900u, 449u, 720u, 400u, 1u, 2048u, 1536u, 32u, 10537u },
	{ "800x600@72", 50000u, 1040u, 666u, 800u, 600u, 1u, 2048u, 1536u, 49u, 23709u },
	{ "800x600@75", 49500u, 1056u, 625u, 800u, 600u, 1u, 2048u, 1536u, 47u, 23709u },
	{ "1024x768@70", 75000u, 1328u, 806u, 1024u, 768u, 1u, 2048u, 1536u, 57u, 38845u },
	{ "1024x768@75", 78750u, 1312u, 800u, 1024u, 768u, 1u, 2048u, 1536u, 61u, 38845u },
	{ "1152x864@75", 108000u, 1600u, 900u, 1152u, 864u, 1u, 2048u, 1536u, 68u, 49163u },
	{ "1280x1024@75", 135000u, 1688u, 1066u, 1280u, 1024u, 1u, 1920u, 1536u, 80u, 69058u },
	/* the panel follows these */
	{ "640x480@60", 25175u, 800u, 525u, 640u, 480u, 0u, 0u, 0u, 0u, 0u },
	{ "1024x768@60", 65000u, 1344u, 806u, 1024u, 768u, 0u, 0u, 0u, 0u, 0u },
	{ "1280x1024@60", 108000u, 1688u, 1066u, 1280u, 1024u, 0u, 0u, 0u, 0u, 0u },
	{ "1920x1080@60", 148500u, 2200u, 1125u, 1920u, 1080u, 0u, 0u, 0u, 0u, 0u },
};

/* too fast or too large for the memory: refused with it as without */
static const struct mode refused[] = {
	{ "640x480@85", 36000u, 832u, 509u, 640u, 480u, 0u, 0u, 0u, 0u, 0u },
	{ "1280x1024@85", 157500u, 1728u, 1072u, 1280u, 1024u, 0u, 0u, 0u, 0u, 0u },
	{ "1920x1080@75", 174500u, 2080u, 1119u, 1920u, 1080u, 0u, 0u, 0u, 0u, 0u },
	/* 16:9 is a low window: read faster than it is written */
	{ "1280x720@75", 95750u, 1696u, 755u, 1280u, 720u, 0u, 0u, 0u, 0u, 0u },
};

static struct mode_decision dec;

static uint8_t decide(const struct mode *m, uint8_t aspect, uint8_t store)
{
	struct policy_in in;
	struct policy_panel p = { 2048u, 1536u, 6u };

	memset(&in, 0, sizeof(in));
	in.pixel_khz = m->khz;
	in.h_total = m->ht;
	in.v_total = m->vt;
	in.h_active = m->w;
	in.v_active = m->h;
	in.pixel_rep = 1u;
	in.store = store;
	memset(&dec, 0xA5, sizeof(dec));
	return mode_policy_decide(&in, aspect, &p, &dec);
}

static void check_own(const struct mode *m, uint8_t aspect)
{
	uint32_t f_mhz = dec.lr_hz * 1000u / dec.dv;
	uint32_t out_khz = (uint32_t)((uint64_t)dec.lr_hz * dec.dh / 1000u);

	EXPECT(dec.own_rate == 1u, "%s aspect %u: own rate", m->id, aspect);
	EXPECT(f_mhz >= 59900u && f_mhz <= 60100u, "%s: %u mHz", m->id, f_mhz);
	EXPECT(dec.lr_hz <= PANEL_POLICY_VERIFIED_LR_CAP_HZ, "%s: line rate %u", m->id, dec.lr_hz);
	EXPECT(out_khz <= PANEL_POLICY_VERIFIED_DCLK_MAX_KHZ, "%s: %u kHz", m->id, out_khz);
	EXPECT(dec.dh >= PANEL_POLICY_DH_MIN && dec.dh <= PANEL_POLICY_VERIFIED_DH_MAX, "%s: DH %u",
	       m->id, dec.dh);
	EXPECT((dec.dv - 1536u) * 1000000u / dec.lr_hz <= PANEL_POLICY_VERIFIED_VBLANK_MAX_US,
	       "%s: DV %u", m->id, dec.dv);
	EXPECT(dec.cap_w == m->w && dec.cap_h == m->h && !dec.cap_x && !dec.cap_y,
	       "%s: the whole picture", m->id);
	EXPECT(dec.win_x + dec.win_w <= 2048u && dec.win_y + dec.win_h <= 1536u, "%s: window",
	       m->id);
	/* the reading takes a tenth longer than the writing */
	EXPECT((double)dec.win_h / dec.lr_hz >= 1.099 * m->h * m->ht / (m->khz * 1000.0),
	       "%s aspect %u: read too fast, %u lines", m->id, aspect, dec.win_h);
}

static void test_policy(void)
{
	struct mode_decision with;
	unsigned int i;
	uint8_t a;
	uint8_t err;

	for (i = 0u; i < ARRAY_SIZE(modes); i++) {
		for (a = 0u; a < POLICY_ASPECT_COUNT; a++) {
			err = decide(&modes[i], a, 1u);
			EXPECT(err == E_OK, "%s aspect %u: err %02X", modes[i].id, a, err);
			with = dec;
			if (modes[i].own) {
				check_own(&modes[i], a);
				err = decide(&modes[i], a, 0u);
				EXPECT(err == E_POLICY && dec.reason == POLICY_REASON_F_MAX,
				       "%s without the memory", modes[i].id);
				continue;
			}
			EXPECT(with.own_rate == 0u, "%s: follows", modes[i].id);
			(void)decide(&modes[i], a, 0u);
			EXPECT(memcmp(&with, &dec, sizeof(dec)) == 0, "%s aspect %u: as before",
			       modes[i].id, a);
		}
		if (modes[i].own && modes[i].win_w) {
			(void)decide(&modes[i], POLICY_ASPECT_AUTO, 1u);
			EXPECT(dec.win_w == modes[i].win_w && dec.win_h == modes[i].win_h,
			       "%s: window %ux%u", modes[i].id, dec.win_w, dec.win_h);
		}
	}
	for (i = 0u; i < ARRAY_SIZE(refused); i++) {
		err = decide(&refused[i], POLICY_ASPECT_AUTO, 1u);
		with = dec;
		EXPECT(err == E_POLICY, "%s: refused", refused[i].id);
		EXPECT(decide(&refused[i], POLICY_ASPECT_AUTO, 0u) == E_POLICY &&
			       memcmp(&with, &dec, sizeof(dec)) == 0,
		       "%s: the same facts", refused[i].id);
	}
}

/* ---- the display service */
bool svc_panel_bl_lit(void)
{
	return true;
}

static void run(uint8_t ev)
{
	fake_plan_due = false;
	if (ev == EV_TIMER)
		fake_now = (uint16_t)(fake_now + 160u);
	svc_disp_run(ev);
	while (fake_plan_due) {
		fake_plan_due = false;
		svc_disp_run(EV_DISP_PLAN);
	}
}

static void input(const struct mode *m)
{
	memset(&svc_in, 0, sizeof(svc_in));
	svc_in.pixel_rep = POLICY_PIXEL_REP_NONE;
	svc_in.t.h_total = m->ht;
	svc_in.t.v_total = m->vt;
	svc_in.t.h_active = m->w;
	svc_in.t.v_active = m->h;
	svc_in.t.pixel_khz = m->khz;
	svc_in.w.h_start = 100u;
	svc_in.w.h_end = 100u + m->w - 1u;
	svc_in.w.v_start = 20u;
	svc_in.w.v_end = 20u + m->h - 1u;
}

static const struct fake_call *last(const char *verb, uint16_t from)
{
	static const struct fake_call none = { "none", { 0xFFFFu, 0xFFFFu } };
	const struct fake_call *c = &none;
	int i = fake_find(verb, from);

	while (i >= 0) {
		c = fake_call_at((uint16_t)i);
		i = fake_find(verb, (uint16_t)(i + 1));
	}
	return c;
}

static void frames(void)
{
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u, 1u }, 2u);
	run(EV_TIMER); /* the cut frames */
	run(EV_TIMER); /* the clean ones */
}

static void show(const struct mode *m)
{
	input(m);
	run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	frames();
}

static void test_show(const struct mode *m)
{
	uint16_t mark;

	fake_reset();
	entries = 0;
	run(EV_START);
	show(m);
	EXPECT(svc_disp_shown() && entries == 1 && in_memory, "%s: shown out of the memory", m->id);
	EXPECT(guard_rate == m->rate, "%s: rate %u", m->id, guard_rate);
	EXPECT(!m->len || guard_len == m->len, "%s: length %u", m->id, guard_len);
	EXPECT(fake_find("measure_region_start", 0) < 0, "no fine tune: nothing to follow");
	EXPECT(last("scaler_frame_sync", 0)->arg[0] == 0u, "the display runs free");
	EXPECT(last("scaler_free_run_total", 0)->arg[0] == svc_stream.s.v_total,
	       "its free run is the planned frame");
	EXPECT(last("scaler_display_wd", 0)->arg[0] > svc_stream.s.v_total, "watchdog behind it");
	EXPECT(last("scaler_background", 0)->arg[0] == 0u, "the picture");
	EXPECT(svc_disp_sync_clocks() == 0u, "no delay to tell");

	/* a loss and the same input again: no new clock, no new stream */
	mark = fake_calls();
	run(EV_IN_LOST);
	input(m);
	run(EV_IN_TIMING);
	frames();
	EXPECT(svc_disp_shown() && entries == 2, "%s: back", m->id);
	EXPECT(fake_find("dpll_set_khz_step", mark) < 0, "the clock stays");

	/* a fault that stays: three entries, then the hold, which tries again */
	entries = 0;
	run(EV_IN_LOST);
	fake_script("scaler_faults", (const uint16_t[]){ SCALER_FAULT_FIFO }, 1u);
	input(m);
	run(EV_IN_TIMING);
	frames();
	frames();
	frames();
	EXPECT(!svc_disp_shown() && !in_memory && entries == 3, "%s: %d entries, then black", m->id,
	       entries);
	fake_script("scaler_faults", (const uint16_t[]){ 0u }, 1u);
	run(EV_TIMER);
	frames();
	EXPECT(svc_disp_shown() && in_memory, "%s: again", m->id);
}

/* ten bits a component: the frame in the memory has eight, the line buffer still ten */
static void test_deep(void)
{
	fake_reset();
	run(EV_START);
	input(&modes[1]);
	svc_in.deep = true;
	run(EV_IN_TIMING);
	EXPECT(!scaler_deep, "eight bits through the memory");
	run(EV_IN_LOST);
	input(&modes[9]);
	svc_in.deep = true;
	run(EV_IN_TIMING);
	EXPECT(scaler_deep, "ten bits through the line buffer");
	run(EV_IN_LOST);
}

/* to an input the panel follows and back: the line buffer in between */
static void test_change(void)
{
	uint16_t mark = fake_calls();

	show(&modes[9]);
	EXPECT(!in_memory && last("scaler_frame_sync", mark)->arg[0] == 1u, "60 Hz follows");
	fake_reset();
	entries = 0;
	show(&modes[1]);
	EXPECT(svc_disp_shown() && in_memory && entries == 1, "and back");
}

/* the memory is ready after the input was refused */
static void test_late(void)
{
	fake_reset();
	svc_mem_state = 5u;
	run(EV_START);
	input(&modes[1]);
	run(EV_IN_TIMING);
	EXPECT(svc_disp_refused() && svc_disp_undecided(), "refused so far");
	EXPECT(fake_count("k_timer_start") == 1u, "the card waits for the memory");
	svc_mem_state = MEM_READY;
	run(EV_DISP_ASPECT);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	frames();
	EXPECT(svc_disp_shown() && in_memory && !svc_disp_undecided(), "shown after all");
}

/*
 * the memory is ready after an interlaced picture was planned for the line buffer, as at a start
 * with the source already there: planned again, now for the memory
 */
static void test_late_fields(void)
{
	static const struct mode m = { .id = "1080i60", 74250u, 2200u, 562u, 1920u, 540u };

	fake_reset();
	svc_mem_state = 5u;
	fields_plans = 0u;
	run(EV_START);
	show(&modes[9]);
	EXPECT(svc_disp_shown() && !svc_disp_undecided(), "a whole frame stays where it is");
	run(EV_IN_LOST);
	input(&m);
	svc_in.field = SVC_FIELD_MAC;
	run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	frames();
	EXPECT(svc_disp_shown() && fields_plans == 0u, "%s: shown out of the line buffer", m.id);
	EXPECT(svc_disp_undecided(), "%s: the memory would change that", m.id);
	svc_mem_state = MEM_READY;
	run(EV_DISP_ASPECT);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	frames();
	EXPECT(svc_disp_shown() && fields_plans == 3u, "%s: shown, planned %u", m.id, fields_plans);
}

/* ---- a picture turned by 180 degrees */
static const struct mode follows[] = {
	{ .id = "640x480@60", 25175u, 800u, 525u, 640u, 480u },
	{ .id = "720x480@60", 27000u, 858u, 525u, 720u, 480u },
	{ .id = "720x576@50", 27000u, 864u, 625u, 720u, 576u },
	{ .id = "800x600@60", 40000u, 1056u, 628u, 800u, 600u },
	{ .id = "1024x768@60", 65000u, 1344u, 806u, 1024u, 768u },
	{ .id = "1280x720@60", 74250u, 1650u, 750u, 1280u, 720u },
	{ .id = "1280x720@50", 74250u, 1980u, 750u, 1280u, 720u },
	{ .id = "1280x1024@60", 108000u, 1688u, 1066u, 1280u, 1024u },
	{ .id = "1600x1200@60", 162000u, 2160u, 1250u, 1600u, 1200u },
	{ .id = "1680x1050@60RB", 119000u, 1840u, 1080u, 1680u, 1050u },
	{ .id = "1920x1080@60", 148500u, 2200u, 1125u, 1920u, 1080u },
	{ .id = "1920x1080@50", 148500u, 2640u, 1125u, 1920u, 1080u },
	{ .id = "1920x1080@60RB", 138500u, 2080u, 1111u, 1920u, 1080u },
	{ .id = "1920x1080@30", 74250u, 2200u, 1125u, 1920u, 1080u },
};

#define AHEAD_PIXELS                                                     \
	5120.0        /* what the display side reads before it shows it, \
		       */
#define TURN_ROOM 6.0 /* input lines: the least on either side */

/*
 * Every line of the memory is read for the frame before and then written for the next one. In input
 * lines from the start of the writing: line i of the picture is read at shown + i x step, and
 * written at i. It was written for the frame before as its line h - 1 - i
 */
static void check_turned(const struct mode *m, uint8_t aspect)
{
	double frame = (double)m->vt * m->ht;
	const struct fake_call *c = last("scaler_sync_delay", 0);
	double delay = c->arg[0] + 65536.0 * c->arg[1];
	const struct fake_call *win = last("scaler_display_act", 0);
	double plan = svc_disp_sync_clocks();
	double shown = dec.dt_x256 / 256.0;
	double step = (double)m->vt * win->arg[1] / svc_stream.s.v_total / dec.cap_h;
	double least = 1e9;
	double after = 1e9;
	double room;
	unsigned int i;

	EXPECT(delay < frame, "%s aspect %u: delay %.0f", m->id, aspect, delay);
	EXPECT(turned_early == (delay > plan), "%s aspect %u: early %u", m->id, aspect,
	       turned_early);
	shown -= (plan - delay + (delay > plan ? frame : 0.0)) / m->ht;
	for (i = 0u; i < dec.cap_h; i++) {
		room = i - (shown + i * step);
		if (room < least)
			least = room;
		room = shown + i * step - AHEAD_PIXELS / dec.cap_w -
		       ((double)dec.cap_h - i - m->vt);
		if (room < after)
			after = room;
	}
	EXPECT(least >= TURN_ROOM, "%s aspect %u: read %.1f lines before it is written", m->id,
	       aspect, least);
	EXPECT(after >= TURN_ROOM, "%s aspect %u: read %.1f lines behind its writing", m->id,
	       aspect, after);
}

static void test_turned(void)
{
	unsigned int i;
	uint16_t fault;
	uint8_t a;

	scaler_store = SCALER_STORE_TURN;
	for (i = 0u; i < ARRAY_SIZE(follows); i++) {
		for (a = 0u; a < POLICY_ASPECT_COUNT; a++) {
			fake_reset();
			(void)svc_disp_aspect_set(a);
			turns = 0;
			run(EV_START);
			show(&follows[i]);
			frames();
			EXPECT(svc_disp_shown() && turns == 1 && in_memory,
			       "%s aspect %u: %d entries", follows[i].id, a, turns);
			EXPECT(decide(&follows[i], a, 1u) == E_OK, "%s", follows[i].id);
			check_turned(&follows[i], a);
		}
	}
	(void)svc_disp_aspect_set(POLICY_ASPECT_AUTO);
	/* what does not fit stays, with the delay of the plan */
	fake_reset();
	too_large = 1;
	run(EV_START);
	show(&follows[0]);
	frames();
	EXPECT(svc_disp_shown() && !in_memory, "too large: shown as it comes");
	EXPECT(last("scaler_sync_delay", 0)->arg[0] == (uint16_t)svc_disp_sync_clocks(),
	       "with the plan's delay");
	too_large = 0;
	/* never clean there: three entries, then as it comes */
	fake_reset();
	turns = 0;
	run(EV_START);
	input(&follows[0]);
	run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	for (i = 0u; i < 20u && !svc_disp_shown(); i++) {
		fault = in_memory ? SCALER_FAULT_FIFO : 0u;
		fake_script("scaler_faults", &fault, 1u);
		/* the fine tune; then clean, the cut frames, the fault: 0 behind each clear */
		fake_script("scaler_dvs_seen",
			    i == 0u || i % 3u == 2u ? (const uint16_t[]){ 0u, 0u } :
						      (const uint16_t[]){ 1u, 0u },
			    2u);
		run(EV_TIMER);
	}
	fake_script("scaler_faults", (const uint16_t[]){ 0u }, 1u);
	EXPECT(svc_disp_shown() && !in_memory && turns == 3, "%d entries, then as it comes", turns);
	EXPECT(scaler_store == SCALER_STORE_TURN, "the choice stays");
	/* the next input is tried again */
	run(EV_IN_LOST);
	show(&follows[1]);
	frames();
	EXPECT(svc_disp_shown() && in_memory && turns == 4, "the next one is turned");
	scaler_store = 0u;
	run(EV_IN_LOST);
}

int main(void)
{
	unsigned int i;

	test_policy();
	svc_mem_state = MEM_READY;
	for (i = 0u; i < ARRAY_SIZE(modes); i++) {
		if (modes[i].own)
			test_show(&modes[i]);
	}
	test_deep();
	test_change();
	test_late();
	test_late_fields();
	test_turned();
	return expect_summary("own_rate");
}
