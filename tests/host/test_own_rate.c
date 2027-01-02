// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of a display with a frame rate of its own (images with SILMA_FRAMEMEM=1,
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
#include "svc/svc_vrr.h"
#include "tests/host/expect.h"
#include "tests/host/fake_ip/fake_ip.h"

#define VARY          (POLICY_STORE_ON | POLICY_STORE_VARY)
#define TURNED        (POLICY_STORE_ON | POLICY_STORE_TURN)
#define TURNED_VARY   (TURNED | POLICY_STORE_VARY)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

uint8_t XDATA scaler_store;
uint8_t XDATA svc_mem_state;
struct scaler_fields XDATA scaler_fields;

static int entries, exits, in_memory;
static uint32_t guard_len;
static uint8_t guard_rate;
static uint16_t read_top;    /* the picture's first line, as told to the scaler */
static uint16_t read_from;   /* the same for a turned picture with bars, 0: never told */
static uint8_t fields_plans; /* bit SCALER_SHOW_*: that way was planned */

static int turns, too_large; /* entries of a turned picture; 1: it does not fit */
static uint8_t turned_early;
static uint8_t fields_early; /* bit 0: a field turned behind the V sync, bit 1: before it */
static int turner;           /* the block that turns the lines runs */
static int upright;          /* entries that had to go in as they are */
uint8_t XDATA scaler_store_lead;

uint8_t scaler_store_in(uint8_t early)
{
	if (early == SCALER_STORE_MUST) {
		EXPECT(!in_memory, "in the memory already");
		upright++;
		in_memory = 1;
		scaler_store_lead = 9u;
		return 1u;
	}
	if (scaler_store != SCALER_STORE_TURN || too_large)
		return 0u; /* the plain path is another test's (C5 4F) */
	if (in_memory)
		return SCALER_STORE_THERE;
	turns++;
	in_memory = SCALER_STORE_TURN;
	scaler_store_lead = 0xFEu;
	turner = 1;
	turned_early = early;
	return 1u;
}

void scaler_fields_plan(uint8_t show, const struct scale_pass *up)
{
	EXPECT(svc_in.field != SVC_FIELD_NONE, "no interlaced input here: %u", show);
	EXPECT(up->on[SCALE_V], "way %u has no scale-up: it would stay in the line buffer", show);
	fields_plans |= (uint8_t)(1u << show);
}

void scaler_store_read_from(uint16_t top)
{
	EXPECT(!in_memory, "told behind the entry: too late");
	read_from = top;
}

uint8_t scaler_store_out(void)
{
	uint8_t was = (uint8_t)in_memory;

	read_from = 0u;

	exits += in_memory != 0;
	in_memory = 0;
	scaler_store_lead = 0u;
	turner = 0;
	return was;
}

void scaler_turn_stop(void)
{
	turner = 0;
}

void scaler_store_own(uint32_t len, uint8_t rate, uint16_t top)
{
	entries++;
	in_memory = 1;
	scaler_store_lead = 0xFFu;
	guard_len = len;
	guard_rate = rate;
	read_top = top;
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
	{ "1600x1200@60", 162000u, 2160u, 1250u, 1600u, 1200u, 0u, 0u, 0u, 0u, 0u },
	/* its own rate again, and too large to be stored whole */
	{ "1600x1200@75", 202500u, 2160u, 1250u, 1600u, 1200u, 1u, 2048u, 1536u, 94u, 94837u },
	{ "2048x1536@75RB", 252170u, 2128u, 1580u, 2048u, 1536u, 1u, 2048u, 1536u, 119u, 0u },
	/* a low window is read faster than it is written: the length is h x rate */
	{ "1280x720@75", 95750u, 1696u, 755u, 1280u, 720u, 1u, 2048u, 1152u, 57u, 41040u },
	{ "1920x1080@75", 185625u, 2200u, 1125u, 1920u, 1080u, 1u, 2048u, 1152u, 85u, 91800u },
	{ "1920x1080@75RB", 174500u, 2080u, 1119u, 1920u, 1080u, 1u, 2048u, 1152u, 84u, 90720u },
	{ "1920x1080@70RB", 162250u, 2080u, 1114u, 1920u, 1080u, 1u, 2048u, 1152u, 79u, 85320u },
};

/* too fast, too low a window or more lines than the panel has: refused with it as without */
static const struct mode refused[] = {
	{ "640x480@85", 36000u, 832u, 509u, 640u, 480u, 0u, 0u, 0u, 0u, 0u },
	{ "1280x1024@85", 157500u, 1728u, 1072u, 1280u, 1024u, 0u, 0u, 0u, 0u, 0u },
	/* 21:9: the reading would have to start 447 display lines behind the writing */
	{ "2560x1080@75", 228000u, 2720u, 1119u, 2560u, 1080u, 0u, 0u, 0u, 0u, 0u },
};

/* what the memory takes and gives, as lib/mode_policy.c has it */
#define PIXELS_S   258e6
#define ROOM_LINES 110.0

static struct mode_decision dec;
static uint8_t pic; /* the picture aspect the source sends, 0: none */
static uint8_t il;  /* 1: decide() and input() take the mode as one field of an interlaced input */

static uint8_t decide_as(const struct mode *m, uint8_t aspect, uint8_t store, uint8_t interlaced)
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
	in.pic_aspect = pic;
	in.store = store;
	in.interlaced = interlaced != 0u;
	in.bob = true;
	memset(&dec, 0xA5, sizeof(dec));
	return mode_policy_decide(&in, aspect, &p, &dec);
}

static uint8_t decide(const struct mode *m, uint8_t aspect, uint8_t store)
{
	return decide_as(m, aspect, store, il);
}

static void check_own(const struct mode *m, uint8_t aspect)
{
	uint32_t f_mhz = dec.lr_hz * 1000u / dec.dv;
	uint32_t out_khz = (uint32_t)((uint64_t)dec.lr_hz * dec.dh / 1000u);

	double in = m->khz * 1000.0 / m->ht; /* picture lines a second, written and read */
	double out = (double)dec.lr_hz * m->h / dec.win_h;
	double most = PIXELS_S / (in + out);

	EXPECT(dec.own_rate != 0u, "%s aspect %u: own rate", m->id, aspect);
	if (dec.own_rate == POLICY_OWN_ALL)
		EXPECT(m->w <= most + POLICY_OWN_COLUMNS, "%s aspect %u: %u columns, most %.0f",
		       m->id, aspect, m->w, most);
	else
		EXPECT(dec.own_rate * POLICY_OWN_COLUMNS <= most + 1.0 &&
			       dec.own_rate * POLICY_OWN_COLUMNS >= most - POLICY_OWN_COLUMNS - 1.0,
		       "%s aspect %u: %u columns, most %.0f", m->id, aspect,
		       dec.own_rate * POLICY_OWN_COLUMNS, most);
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
	/* read faster than written: the display lines above the window are enough for the lead */
	EXPECT(dec.win_h * (out - in) / in <= (1536.0 - dec.win_h) / 2.0 + ROOM_LINES + 1.0,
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
	svc_in.pic_aspect = pic;
	svc_in.field = il != 0u ? SVC_FIELD_MAC : SVC_FIELD_NONE;
	svc_in.t.h_total = m->ht;
	svc_in.t.v_total = m->vt;
	svc_in.t.h_active = m->w;
	svc_in.t.v_active = m->h;
	svc_in.t.pixel_khz = m->khz;
	svc_in.w.h_start = 100u;
	svc_in.w.h_end = 100u + m->w - 1u;
	/* inside the blank, also the 9 lines of the panel's own mode */
	svc_in.w.v_start = m->vt < m->h + 24u ? (uint16_t)(m->vt - m->h - 3u) : 20u;
	svc_in.w.v_end = (uint16_t)(svc_in.w.v_start + m->h - 1u);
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
	const struct fake_call *c;
	uint32_t khz, want;
	uint16_t mark;

	fake_reset();
	entries = 0;
	run(EV_START);
	show(m);
	/* what the panel gets is the decision, also at the panel's own size */
	EXPECT(decide(m, POLICY_ASPECT_AUTO, 1u) == E_OK, "%s: decision", m->id);
	c = last("dpll_set_khz_step", 0);
	khz = c->arg[0] | (uint32_t)c->arg[1] << 16;
	/* the line's length times the line rate, which is in whole Hz */
	want = (uint32_t)((uint64_t)dec.dh * dec.lr_hz / 1000u);
	EXPECT(khz + 3u >= want && khz <= want + 3u && khz <= PANEL_POLICY_VERIFIED_DCLK_MAX_KHZ,
	       "%s: display clock %u kHz, decision %u", m->id, khz, want);
	EXPECT(svc_stream.s.v_total == dec.dv, "%s: %u lines, decision %u", m->id,
	       svc_stream.s.v_total, dec.dv);
	EXPECT(svc_disp_shown() && entries == 1 && in_memory, "%s: shown out of the memory", m->id);
	EXPECT(guard_rate == m->rate, "%s: rate %u", m->id, guard_rate);
	EXPECT(!m->len || guard_len == m->len, "%s: length %u", m->id, guard_len);
	EXPECT(guard_len <= 0xFFFFFu, "%s: length %u has 20 bits", m->id, guard_len);
	EXPECT(read_top == last("scaler_display_act_at", 0)->arg[1], "%s: first line %u", m->id,
	       read_top);
	/* the room the decision counts on is there, and the panel's last line is before the V sync
	 */
	EXPECT(dec.win_h == 1536u || read_top >= dec.win_y + ROOM_LINES + 20.0,
	       "%s: first line %u, window %u", m->id, read_top, dec.win_y);
	EXPECT(read_top - dec.win_y + 1536u + 10u <= dec.dv, "%s: first line %u of %u", m->id,
	       read_top, dec.dv);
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
	pic = POLICY_PIC_4_3; /* no bars: the whole panel both times */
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
	pic = 0u;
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
	/* stored narrower */
	{ .id = "1920x1200@60", 193250u, 2592u, 1245u, 1920u, 1200u },
	{ .id = "1920x1200@60RB", 154000u, 2080u, 1235u, 1920u, 1200u },
	{ .id = "2048x1536@60", 197270u, 2128u, 1545u, 2048u, 1536u },
	{ .id = "2048x1536@30", 98635u, 2128u, 1545u, 2048u, 1536u },
};

#define AHEAD_PIXELS                                                     \
	5120.0        /* what the display side reads before it shows it, \
		       */
#define TURN_ROOM 6.0 /* input lines: the least on either side */
#define VARY_ROOM 3.0 /* the same with variable refresh On: the start is right behind the frame */
#define FULL_ROOM 2.5 /* the same with the 9 lines of blank of the panel's own mode */

static double turn_room = TURN_ROOM;

#define TURN_PIXELS_MS 131000.0 /* written; as many are read */
#define TURN_BYTES     8388608u
#define TURN_PITCH     256u

/*
 * the stored columns of a turned picture: at most those the memory has room and time for, all of
 * them where it has. Returns their number
 */
static uint16_t check_columns(const struct mode *m, uint8_t aspect)
{
	uint16_t n = last("scaler_scaling", 0)->arg[0];
	uint16_t all = dec.cap_w < dec.win_w ? dec.cap_w : dec.win_w;
	uint32_t pitches = (n * 3u + TURN_PITCH - 1u) / TURN_PITCH;
	double fast = TURN_PIXELS_MS * m->ht / m->khz;
	double fits = TURN_BYTES / TURN_PITCH / dec.cap_h * (TURN_PITCH / 3u);
	double most = fast < fits ? fast : fits;

	EXPECT(pitches * TURN_PITCH * dec.cap_h <= TURN_BYTES, "%s aspect %u: %u columns, no room",
	       m->id, aspect, n);
	EXPECT(n == all || (n < all && n + 8.0 > most && n % 8u == 0u),
	       "%s aspect %u: %u columns of %u, most %.0f", m->id, aspect, n, all, most);
	EXPECT(n <= most, "%s aspect %u: %u columns, most %.0f", m->id, aspect, n, most);
	return n;
}

/*
 * Every line of the memory is read for the frame before and then written for the next one. In input
 * lines from the start of the writing: line i of the picture is read at shown + i x step, and
 * written at i. It was written for the frame before as its line h - 1 - i. @v: the lines of every
 * frame, those of the plan are in @m
 */
static void check_turned(const struct mode *m, uint8_t aspect, uint16_t v)
{
	double frame = (double)v * m->ht;
	const struct fake_call *c = last("scaler_sync_delay", 0);
	double delay = c->arg[0] + 65536.0 * c->arg[1];
	const struct fake_call *win = last("scaler_display_act", 0);
	double plan = svc_disp_sync_clocks();
	double shown = dec.dt_x256 / 256.0;
	double step = (double)m->vt * win->arg[1] / svc_stream.s.v_total / dec.cap_h;
	double least = 1e9;
	double after = 1e9;
	double room;
	double ahead = AHEAD_PIXELS / check_columns(m, aspect);
	double want = m->vt < m->h + 10u ? FULL_ROOM : turn_room;
	unsigned int i;

	EXPECT(delay < frame, "%s aspect %u: delay %.0f", m->id, aspect, delay);
	EXPECT(turned_early == (delay > plan), "%s aspect %u: early %u", m->id, aspect,
	       turned_early);
	shown -= (plan - delay + (delay > plan ? frame : 0.0)) / m->ht;
	for (i = 0u; i < dec.cap_h; i++) {
		room = i - (shown + i * step);
		if (room < least)
			least = room;
		room = shown + i * step - ahead - ((double)dec.cap_h - i - v);
		if (room < after)
			after = room;
	}
	EXPECT(least >= want, "%s aspect %u: %u lines, read %.1f before it is written", m->id,
	       aspect, v, least);
	EXPECT(after >= want, "%s aspect %u: %u lines, read %.1f behind its writing", m->id, aspect,
	       v, after);
}

/* the least room between writing and reading of a turned picture with bars, input lines */
#define TURNED_BARS_ROOM 4.0
/* the same for the end of its showing; it is read SCALER_STORE_BEFORE display lines sooner
 */
#define TURNED_BARS_SHOWN 1.0

/*
 * with bars: every line is read behind the end of its own frame's writing and before the one of the
 * next frame, and the display side reads nothing before its start line. Input lines from the V sync
 * of the frame that is shown, frames of @v lines; see check_bars_time()
 */
static void check_turned_bars(const struct mode *m, uint8_t aspect, uint16_t v)
{
	const struct fake_call *c = last("scaler_sync_delay", 0);
	double delay = (c->arg[0] + 65536.0 * c->arg[1]) / m->ht;
	double half = il != 0u ? 0.5 : 0.0;
	double line = (m->vt + half) / svc_stream.s.v_total;
	uint16_t top = last("scaler_display_act_at", 0)->arg[1];
	uint16_t high = last("scaler_display_act", 0)->arg[1];
	unsigned int lines = m->h < high ? m->h : high;
	double each = (double)m->h / lines;
	double step = line * high / lines;
	double first = svc_in.w.v_start + 1.0;
	uint16_t n = last("scaler_scaling", 0)->arg[0];
	double behind =
		delay + line * (read_from - (double)SCALER_STORE_BEFORE) - (first + m->h) - half;
	double before = 1e9, room;
	unsigned int i;

	EXPECT(svc_disp_shown() && turns == 1 && upright == 0, "%s aspect %u: %d turned", m->id,
	       aspect, turns);
	EXPECT(read_from == top && turned_early == 1u, "%s aspect %u: read from %u of %u", m->id,
	       aspect, read_from, top);
	EXPECT((n * 3u + TURN_PITCH - 1u) / TURN_PITCH * TURN_PITCH * lines <= TURN_BYTES,
	       "%s aspect %u: %u columns, no room", m->id, aspect, n);
	EXPECT(delay >= 2.0 && delay <= m->vt - 2.0, "%s aspect %u: V sync at %.1f", m->id, aspect,
	       delay);
	for (i = 0u; i < lines; i++) {
		room = v + first + i * each - (delay + line * top + (i + 1.0) * step) - half;
		before = room < before ? room : before;
	}
	EXPECT(behind >= TURNED_BARS_ROOM && behind <= 12.0,
	       "%s aspect %u: read %.1f lines behind its writing", m->id, aspect, behind);
	EXPECT(before >= TURNED_BARS_SHOWN, "%s aspect %u: read %.1f lines before the next at %u",
	       m->id, aspect, before, v);
}

static void slow_frames(unsigned int i);

static void test_turned(void)
{
	unsigned int i;
	unsigned int with_bars = 0u;
	uint16_t fault;
	uint8_t a;

	scaler_store = SCALER_STORE_TURN;
	for (i = 0u; i < ARRAY_SIZE(follows); i++) {
		for (a = 0u; a < POLICY_ASPECT_COUNT; a++) {
			fake_reset();
			(void)svc_disp_aspect_set(a);
			turns = 0;
			upright = 0;
			EXPECT(decide(&follows[i], a, TURNED) == E_OK, "%s", follows[i].id);
			EXPECT(dec.meas == 0u, "%s aspect %u: bars", follows[i].id, a);
			run(EV_START);
			show(&follows[i]);
			if (dec.own_rate == POLICY_OWN_BARS)
				slow_frames(0u);
			else
				frames();
			EXPECT(svc_disp_shown() && turns == 1 && in_memory,
			       "%s aspect %u: %d entries", follows[i].id, a, turns);
			if (dec.own_rate == POLICY_OWN_BARS) {
				with_bars++;
				check_turned_bars(&follows[i], a, follows[i].vt);
				continue;
			}
			EXPECT(dec.own_rate == 0u && read_from == 0u, "%s aspect %u: no bars",
			       follows[i].id, a);
			check_turned(&follows[i], a, follows[i].vt);
		}
	}
	EXPECT(with_bars >= 18u, "%u with bars", with_bars);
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
	/* black: the block that turns lines hides an input with shorter ones from the measure */
	EXPECT(turner == 1, "it runs");
	run(EV_IN_GLITCH);
	EXPECT(turner == 0, "off in a glitch");
	run(EV_IN_RESUME);
	frames();
	frames();
	EXPECT(svc_disp_shown() && turner == 1, "on again with the picture");
	run(EV_IN_LOST);
	EXPECT(turner == 0, "off behind a loss");
	scaler_store = 0u;
}

/*
 * an interlaced input turned: each field by the rule of a whole picture, never two of them put
 * together. V total is the shorter field's, as the receiver tells it. The delay has to be one that
 * the two delays of a bob can be made of: half a line at least (lib/disp_plan.c disp_sync_bob())
 */
static const struct mode fields[] = {
	{ .id = "480i", 27000u, 1716u, 262u, 1440u, 240u },
	{ .id = "480i 720", 13500u, 858u, 262u, 720u, 240u },
	{ .id = "576i", 27000u, 1728u, 312u, 1440u, 288u },
	{ .id = "576i 720", 13500u, 864u, 312u, 720u, 288u },
	{ .id = "1080i60", 74250u, 2200u, 562u, 1920u, 540u },
	{ .id = "1080i50", 74250u, 2640u, 562u, 1920u, 540u },
};

#define FIELD_ROOM                                                                               \
	4.0            /* input lines: the least on either side, 2 of TURN_ROOM go to the V sync \
			*/
#define FIELD_AWAY 2.0 /* and so far from the V sync the display's frame starts at least */

/* @start: input lines from the V sync to the picture; sources and the receiver put it anywhere */
static void turned_field(const struct mode *m, uint8_t aspect, uint16_t start)
{
	const struct fake_call *c;
	struct sync_bob two;
	uint32_t delay;
	double at;

	fake_reset();
	(void)svc_disp_aspect_set(aspect);
	turns = 0;
	upright = 0;
	fields_plans = 0u;
	EXPECT(decide_as(m, aspect, TURNED, 1u) == E_OK, "%s", m->id);
	run(EV_START);
	input(m);
	svc_in.field = SVC_FIELD_MAC;
	svc_in.w.v_start = start;
	svc_in.w.v_end = (uint16_t)(start + m->h - 1u);
	run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	if (dec.own_rate == POLICY_OWN_BARS) {
		slow_frames(0u);
	} else {
		frames();
		frames();
	}
	EXPECT(svc_disp_shown() && turns == 1 && in_memory, "%s aspect %u at %u: %d entries", m->id,
	       aspect, start, turns);
	EXPECT(fields_plans == 0u && scaler_fields.ready == 0u, "%s aspect %u: one field at a time",
	       m->id, aspect);
	if (dec.own_rate == POLICY_OWN_BARS) {
		il = 1u;
		check_turned_bars(m, aspect, m->vt);
		il = 0u;
	} else {
		turn_room = FIELD_ROOM;
		check_turned(m, aspect, m->vt);
		turn_room = TURN_ROOM;
	}
	c = last("scaler_sync_delay", 0);
	delay = c->arg[0] | (uint32_t)c->arg[1] << 16;
	at = (double)delay / m->ht;
	EXPECT(at >= FIELD_AWAY && at <= m->vt - FIELD_AWAY, "%s aspect %u at %u: %.1f lines",
	       m->id, aspect, start, at);
	EXPECT(disp_sync_bob((uint16_t)(delay / m->ht), (uint16_t)(delay % m->ht), m->ht, &two) ==
		       E_OK,
	       "%s aspect %u at %u: no two delays of %u", m->id, aspect, start, delay);
	fields_early |= (uint8_t)(1u << turned_early);
}

static void test_turned_fields(void)
{
	const struct mode *m;
	unsigned int i;
	uint16_t start;
	uint8_t a;

	scaler_store = SCALER_STORE_TURN;
	for (i = 0u; i < 2u * ARRAY_SIZE(fields); i++) {
		pic = i >= ARRAY_SIZE(fields) ? POLICY_PIC_16_9 : 0u;
		m = &fields[i % ARRAY_SIZE(fields)];
		for (a = 0u; a < POLICY_ASPECT_COUNT; a++) {
			for (start = 4u; start <= m->vt - m->h - 1u; start++)
				turned_field(m, a, start);
		}
	}
	pic = 0u;
	EXPECT(fields_early == 3u, "both sides of the V sync were there: %u", fields_early);
	(void)svc_disp_aspect_set(POLICY_ASPECT_AUTO);
	/* back to Off: put together out of the memory again, with its bars */
	scaler_store = 0u;
	run(EV_DISP_ASPECT);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	slow_frames(0u);
	EXPECT(svc_disp_shown() && in_memory == 1, "Off: shown");
	EXPECT(fields_plans == 3u, "Off: both ways are planned, %u", fields_plans);
}

/* fewer columns between the passes than the input and the window have */
static void test_narrow(void)
{
	static const struct {
		uint16_t in, most, out, mid;
	} rows[] = {
		{ 1920u, 1432u, 2048u, 1432u }, /* both passes */
		{ 2048u, 1168u, 2048u, 1168u }, /* the panel's own width */
		{ 1920u, 1432u, 1280u, 1280u }, /* the window is narrower still */
		{ 1280u, 1432u, 2048u, 1280u }, /* the input is */
		{ 1920u, 0u, 2048u, 1920u },    /* no limit */
	};
	struct scale_sizes sz;
	struct scale_pass down, up, down_h, up_h;
	unsigned int i;

	for (i = 0u; i < ARRAY_SIZE(rows); i++) {
		memset(&down, 0xA5, sizeof(down));
		memset(&up, 0xA5, sizeof(up));
		sz.in[SCALE_H] = rows[i].in;
		sz.in[SCALE_V] = 1080u;
		sz.out[SCALE_H] = rows[i].out;
		sz.out[SCALE_V] = 1152u;
		up.size[SCALE_H] = rows[i].most;
		EXPECT(disp_scale_plan(&sz, &down, &up) == E_OK, "narrow %u: plan", i);
		EXPECT(down.size[SCALE_H] == rows[i].mid && up.size[SCALE_H] == rows[i].mid,
		       "narrow %u: %u and %u columns", i, down.size[SCALE_H], up.size[SCALE_H]);
		EXPECT(down.on[SCALE_H] == (rows[i].mid < rows[i].in) &&
			       up.on[SCALE_H] == (rows[i].mid < rows[i].out),
		       "narrow %u: passes %u %u", i, down.on[SCALE_H], up.on[SCALE_H]);
		EXPECT(down.size[SCALE_V] == 1080u && !down.on[SCALE_V] && up.on[SCALE_V],
		       "narrow %u: the lines stay", i);
		/* each pass is the one of a plan that has nothing but it to do */
		sz.out[SCALE_H] = rows[i].mid;
		up_h.size[SCALE_H] = 0u;
		(void)disp_scale_plan(&sz, &down_h, &up_h);
		EXPECT(!down.on[SCALE_H] || (down.factor[SCALE_H] == down_h.factor[SCALE_H] &&
					     down.init[SCALE_H] == down_h.init[SCALE_H]),
		       "narrow %u: scale-down", i);
		sz.in[SCALE_H] = rows[i].mid;
		sz.out[SCALE_H] = rows[i].out;
		up_h.size[SCALE_H] = 0u;
		(void)disp_scale_plan(&sz, &down_h, &up_h);
		EXPECT(!up.on[SCALE_H] || (up.factor[SCALE_H] == up_h.factor[SCALE_H] &&
					   up.init[SCALE_H] == up_h.init[SCALE_H]),
		       "narrow %u: scale-up", i);
	}
}

/*
 * ---- longer lines than the input's: the 60 Hz timing of a source that keeps its clock and holds
 * its V blank longer (design:vrr). @own = 1: such a plan
 */
static const struct mode slow[] = {
	{ "1024x768@55", 65000u, 1344u, 879u, 1024u, 768u, 1u, 2048u, 1536u, 0u, 0u },
	{ "1024x768@50", 65000u, 1344u, 967u, 1024u, 768u, 1u, 2048u, 1536u, 0u, 0u },
	{ "1024x768@40", 65000u, 1344u, 1209u, 1024u, 768u, 1u, 2048u, 1536u, 0u, 0u },
	{ "1024x768@30", 65000u, 1344u, 1612u, 1024u, 768u, 1u, 2048u, 1536u, 0u, 0u },
	{ "1024x768@24", 65000u, 1344u, 2015u, 1024u, 768u, 1u, 2048u, 1536u, 0u, 0u },
	{ "640x480@50", 25175u, 800u, 629u, 640u, 480u, 1u, 2048u, 1536u, 0u, 0u },
	{ "800x600@50", 40000u, 1056u, 757u, 800u, 600u, 1u, 2048u, 1536u, 0u, 0u },
	{ "1280x1024@50", 108000u, 1688u, 1279u, 1280u, 1024u, 1u, 1920u, 1536u, 0u, 0u },
	{ "1600x1200@50", 162000u, 2160u, 1500u, 1600u, 1200u, 1u, 2048u, 1536u, 0u, 0u },
	/* the line buffer shows these as they are asked for */
	{ "1024x768@58", 65000u, 1344u, 834u, 1024u, 768u, 0u, 0u, 0u, 0u, 0u },
	{ "1920x1080@47", 148500u, 2200u, 1450u, 1920u, 1080u, 0u, 0u, 0u, 0u, 0u },
	/* it does not fit into the memory */
	{ "2048x1536@48", 197270u, 2128u, 1931u, 2048u, 1536u, 0u, 0u, 0u, 0u, 0u },
};

static void check_slow(const struct mode *m)
{
	double line = (double)m->ht / m->khz; /* ms */
	double frame = line * m->vt;
	double out = frame / dec.dv; /* a display line, ms */

	EXPECT(dec.own_rate == POLICY_OWN_LINES, "%s: %u", m->id, dec.own_rate);
	EXPECT(dec.win_w == m->win_w && dec.win_h == m->win_h, "%s: window %ux%u", m->id, dec.win_w,
	       dec.win_h);
	EXPECT(dec.cap_w == m->w && dec.cap_h == m->h, "%s: the whole picture", m->id);
	EXPECT(dec.dv >= 1545u && (dec.dv - 1536u) * out <= 1.84, "%s: blank %.2f ms", m->id,
	       (dec.dv - 1536u) * out);
	/* up and down from here by 0.8 ms at least */
	EXPECT(frame - 0.8 >= 1545u * out && 1536u * out + 2.3 >= frame + 0.8,
	       "%s: DV %u leaves no room", m->id, dec.dv);
	EXPECT(dec.lr_hz * out > 999.0 && dec.lr_hz * out < 1001.0, "%s: line rate %u, %.1f", m->id,
	       dec.lr_hz, 1000.0 / out);
	EXPECT(dec.lr_hz <= PANEL_POLICY_VERIFIED_LR_CAP_HZ &&
		       dec.lr_hz / 1000.0 * dec.dh <= PANEL_POLICY_VERIFIED_DCLK_MAX_KHZ,
	       "%s: %u Hz, %.0f kHz", m->id, dec.lr_hz, dec.lr_hz / 1000.0 * dec.dh);
	/* never read faster than written: the reading starts right behind the writing */
	EXPECT(out * dec.win_h >= line * m->h, "%s: read faster than written", m->id);
	EXPECT(m->w * (1000.0 / line + 1000.0 / out * m->h / dec.win_h) <= PIXELS_S, "%s: too fast",
	       m->id);
	EXPECT(m->w * (double)m->h * 3.0 <= 8388608.0, "%s: too large", m->id);
}

static void test_slow_policy(void)
{
	struct mode_decision with;
	unsigned int i;
	uint8_t err;

	for (i = 0u; i < ARRAY_SIZE(slow); i++) {
		EXPECT(decide(&slow[i], POLICY_ASPECT_AUTO, 1u) == E_OK, "%s", slow[i].id);
		if (slow[i].own)
			check_slow(&slow[i]);
		else
			EXPECT(dec.own_rate == 0u, "%s: %u", slow[i].id, dec.own_rate);
		with = dec;
		err = decide(&slow[i], POLICY_ASPECT_AUTO, 0u);
		EXPECT(err != E_OK || dec.own_rate == 0u, "%s: no memory", slow[i].id);
		if (slow[i].own)
			EXPECT(err != E_OK || dec.win_h < 1536u, "%s: smaller without it",
			       slow[i].id);
		else
			EXPECT(memcmp(&with, &dec, sizeof(dec)) == 0, "%s: as before", slow[i].id);
	}
}

/*
 * The waits of such an input: 0 the fine tune, or a try after the hold, then in turns: the frames
 * behind it, the cut ones and the clean ones, three times. The flag of a frame is asked for at the
 * end of a wait, and behind each clear, where it has to be gone
 */
static void slow_wait(unsigned int i)
{
	i %= 10u;
	fake_script("scaler_dvs_seen",
		    i == 0u || i % 3u == 2u ? (const uint16_t[]){ 0u, 0u } :
					      (const uint16_t[]){ 1u, 0u },
		    2u);
	run(EV_TIMER);
}

/* until it is shown, from wait @i on */
static void slow_frames(unsigned int i)
{
	for (; i < 6u && !svc_disp_shown(); i++) {
		/* the line buffer cannot hold such a picture: its faults are there all the time */
		fake_script("scaler_faults",
			    (const uint16_t[]){ in_memory ? 0u : SCALER_FAULT_FIFO }, 1u);
		slow_wait(i);
	}
	fake_script("scaler_faults", (const uint16_t[]){ 0u }, 1u);
}

static void slow_show(const struct mode *m)
{
	input(m);
	run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	slow_frames(0u);
}

static void test_slow_show(void)
{
	unsigned int i;
	uint16_t mark;

	for (i = 0u; i < ARRAY_SIZE(slow); i++) {
		if (!slow[i].own)
			continue;
		fake_reset();
		scaler_store = 0u;
		upright = 0;
		run(EV_START);
		slow_show(&slow[i]);
		(void)decide(&slow[i], POLICY_ASPECT_AUTO, 1u);
		EXPECT(svc_disp_shown() && in_memory == 1 && upright == 1, "%s: %d entries",
		       slow[i].id, upright);
		EXPECT(svc_stream.s.v_total == dec.dv, "%s: %u lines", slow[i].id,
		       svc_stream.s.v_total);
		EXPECT(last("scaler_frame_sync", 0)->arg[0] == 1u, "%s: it follows", slow[i].id);
		EXPECT(fake_find("measure_region_start", 0) >= 0, "%s: tuned", slow[i].id);
		EXPECT(svc_disp_sync_clocks() < 60ul * slow[i].ht, "%s: delay %u", slow[i].id,
		       (unsigned int)svc_disp_sync_clocks());
		/* the same input again: no new clock, and the line buffer's faults do not hold it
		 */
		mark = fake_calls();
		run(EV_IN_LOST);
		input(&slow[i]);
		run(EV_IN_TIMING);
		slow_frames(1u);
		EXPECT(svc_disp_shown() && upright == 2, "%s: back", slow[i].id);
		EXPECT(fake_find("dpll_set_khz_step", mark) < 0, "%s: the clock stays", slow[i].id);
	}
	/* there at the start already: planned small before the memory is ready, then again */
	fake_reset();
	upright = 0;
	svc_mem_state = 5u;
	run(EV_START);
	input(&slow[1]);
	run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	/* the small picture's plan fails and is held, to be tried again as it is */
	for (i = 0u; i < 3u; i++) {
		fake_script("scaler_faults", (const uint16_t[]){ SCALER_FAULT_FIFO }, 1u);
		slow_wait(i);
	}
	EXPECT(!svc_disp_shown() && upright == 0, "a plan without the memory");
	EXPECT(svc_disp_undecided(), "the memory would change that");
	svc_mem_state = MEM_READY;
	run(EV_DISP_ASPECT);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	slow_frames(0u);
	EXPECT(svc_disp_shown() && in_memory == 1 && upright == 1, "large after all");
	EXPECT(!svc_disp_undecided(), "and it stays");
	/* turned as well; what cannot be turned goes in upright, never back to the line buffer */
	scaler_store = SCALER_STORE_TURN;
	for (i = 0u; i < 2u; i++) {
		fake_reset();
		too_large = (int)i;
		upright = 0;
		turns = 0;
		run(EV_START);
		slow_show(&slow[1]);
		EXPECT(svc_disp_shown() && turns == (int)(1u - i) && upright == (int)i,
		       "turned %d, upright %d", turns, upright);
		if (i == 0u) {
			(void)decide(&slow[1], POLICY_ASPECT_AUTO, 1u);
			check_turned(&slow[1], POLICY_ASPECT_AUTO, slow[1].vt);
		}
	}
	too_large = 0;
	scaler_store = 0u;
	/* a fault in the memory that stays: black, and tried again */
	fake_reset();
	upright = 0;
	run(EV_START);
	input(&slow[1]);
	run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	fake_script("scaler_faults", (const uint16_t[]){ SCALER_FAULT_FIFO }, 1u);
	for (i = 0u; i < 20u; i++) {
		slow_wait(i);
		EXPECT(!svc_disp_shown(), "never shown with a fault");
	}
	EXPECT(upright == 6, "%d entries", upright);
	slow_frames(0u);
	EXPECT(svc_disp_shown() && in_memory == 1, "shown behind it");
}

/* the settings vrr or freesync On: the window round the rate the source stays at */
static void test_slow_vary(void)
{
	struct video_timing pop;
	uint32_t free_run;
	uint16_t v, lo = 0u, hi = 0u;
	double out;

	fake_reset();
	fake_script("svc_set_get", (const uint16_t[]){ 1u }, 1u);
	run(EV_START);
	input(&slow[1]);
	svc_vrr_publish();
	run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	slow_frames(0u);
	EXPECT(svc_disp_shown() && in_memory == 1, "shown");
	for (v = 800u; v < 1300u; v++) {
		pop = svc_in.t;
		pop.v_total = v;
		svc_vrr_fold(&pop);
		if (pop.v_total == svc_in.t.v_total && (v < 967u && lo == 0u))
			lo = v;
		if (pop.v_total == svc_in.t.v_total)
			hi = v;
	}
	(void)decide(&slow[1], POLICY_ASPECT_AUTO, 1u);
	out = 967.0 / dec.dv; /* input lines of a display line */
	EXPECT(lo >= 1545.0 * out - 1.0 && lo <= 967u * 0.97, "from %u lines", lo);
	EXPECT(hi >= 967u * 1.03 && hi <= 1536.0 * out + 2.42 * 65000.0 / 1344.0, "to %u lines",
	       hi);
	free_run = last("scaler_free_run_total", 0)->arg[0];
	EXPECT(free_run * out >= hi - 2.0 && (free_run - 1536.0) * out * 1344.0 / 65000.0 <= 2.42,
	       "free run %u", (unsigned int)free_run);
	EXPECT(last("scaler_display_wd", 0)->arg[0] > free_run, "watchdog behind it");
	fake_reset();
}

static bool returns; /* the memory is on its way back from a sleep */

bool svc_mem_returns(void)
{
	return returns;
}

/* the source comes back with the same timing while the memory is not proven yet (power.md P11) */
static void wake(const struct mode *m, uint8_t way)
{
	uint16_t mark;

	svc_mem_state = MEM_READY;
	returns = false;
	scaler_store = way;
	fake_reset();
	run(EV_START);
	show(m);
	frames();
	EXPECT(svc_disp_shown() && in_memory, "%s: shown out of the memory", m->id);
	run(EV_IN_LOST);
	(void)scaler_store_out(); /* svc_mem_sleep() */
	svc_mem_state = 5u;
	returns = true;
	mark = fake_calls();
	entries = 0;
	turns = 0;
	run(EV_IN_TIMING);
	run(EV_TIMER);
	run(EV_TIMER);
	EXPECT(last("scaler_frame_sync", mark)->arg[0] != 1u && entries + turns == 0 &&
		       !svc_disp_shown(),
	       "%s: waits for the proof", m->id);
}

/*
 * the line buffer runs empty once behind a sleep (power.md P11): no hold of DISP_RETRY_MS. A
 * picture that is turned goes on into the memory, one that stays is tuned again
 */
static void test_cold(const struct mode *m, uint8_t way)
{
	uint16_t fault = SCALER_FAULT_FIFO;
	uint16_t mark;
	unsigned int i;

	svc_mem_state = MEM_READY;
	returns = false;
	scaler_store = way;
	fake_reset();
	run(EV_START);
	show(m);
	frames();
	run(EV_IN_LOST);
	(void)scaler_store_out();
	entries = 0;
	turns = 0;
	mark = fake_calls();
	fake_script("scaler_dvs_seen", (const uint16_t[]){ 0u }, 1u);
	run(EV_IN_TIMING);
	fake_script("scaler_faults", &fault, 1u);
	for (i = 0u; i < 20u && !svc_disp_shown(); i++) {
		if (fault != 0u && fake_find("scaler_faults", mark) >= 0) { /* read once */
			fault = 0u;
			fake_script("scaler_faults", &fault, 1u);
			EXPECT((in_memory != 0) == (way != 0u), "%s: where it goes", m->id);
		}
		EXPECT(last("k_timer_start", mark)->arg[1] < 500u, "%s: no long hold", m->id);
		/* a frame, then 0 behind the clear; the step behind the entry only clears */
		fake_script("scaler_dvs_seen",
			    way != 0u && i == 1u ? (const uint16_t[]){ 0u, 0u } :
						   (const uint16_t[]){ 1u, 0u },
			    2u);
		run(EV_TIMER);
	}
	EXPECT(fault == 0u && svc_disp_shown(), "%s: shown at once", m->id);
	EXPECT((in_memory != 0) == (way != 0u), "%s: it stays there", m->id);
	scaler_store = 0u;
}

static void test_wake(const struct mode *m, uint8_t way)
{
	wake(m, way);
	svc_mem_state = MEM_READY;
	returns = false;
	EXPECT(!svc_disp_undecided(), "%s: no other plan", m->id);
	run(EV_TIMER);
	frames();
	frames();
	EXPECT(svc_disp_shown() && in_memory && entries + turns == 1, "%s: in it again", m->id);

	/* the proof failed: a search; what the line buffer can show goes on there */
	wake(m, way);
	returns = false;
	run(EV_TIMER);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	frames();
	frames();
	EXPECT(entries + turns == 0 && !in_memory, "%s: nothing goes into it unproven", m->id);
	EXPECT(svc_disp_shown() == (m->own == 0u), "%s: without it", m->id);
	EXPECT(svc_disp_undecided(), "%s: the memory would change that", m->id);
	svc_mem_state = MEM_READY;
	run(EV_DISP_ASPECT);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	frames();
	frames();
	EXPECT(svc_disp_shown() && in_memory, "%s: found again, in it", m->id);

	/* a loss ends the wait */
	wake(m, way);
	run(EV_IN_LOST);
	svc_mem_state = MEM_READY;
	returns = false;
	run(EV_TIMER);
	EXPECT(entries + turns == 0 && !svc_disp_shown(), "%s: no source, no picture", m->id);
	scaler_store = 0u;
}

/* the V totals the display follows now: the ends of what svc_vrr_fold() takes */
static void window(uint16_t *lo, uint16_t *hi)
{
	struct video_timing pop;
	uint16_t v;

	*lo = 0u;
	*hi = 0u;
	for (v = svc_in.t.v_active; v < 3u * svc_in.t.v_active; v++) {
		pop = svc_in.t;
		pop.v_total = v;
		svc_vrr_fold(&pop);
		if (pop.v_total != svc_in.t.v_total || pop.v_active != svc_in.t.v_active)
			continue;
		if (*lo == 0u)
			*lo = v;
		*hi = v;
	}
}

/*
 * turned, with variable refresh On: the input is caught in a frame @more lines longer than its
 * shortest one, then every length from @least lines to the end of the window has to be right with
 * the start that was reckoned at the catch
 */
static void turned_vary(const struct mode *m, uint16_t more, uint16_t least)
{
	struct mode at = *m;
	uint16_t lo, hi;
	unsigned int i;

	at.vt += more;
	fake_reset();
	fake_script("svc_set_get", (const uint16_t[]){ 1u }, 1u);
	turns = 0;
	upright = 0;
	run(EV_START);
	input(&at);
	svc_vrr_publish();
	at.vt = svc_in.t.v_total;
	run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	(void)decide(&at, POLICY_ASPECT_AUTO, TURNED_VARY);
	if (dec.own_rate == POLICY_OWN_LINES || dec.own_rate == POLICY_OWN_BARS)
		slow_frames(0u);
	else
		for (i = 0u; i < 3u; i++)
			frames();
	EXPECT(svc_disp_shown() && turns == 1 && upright == 0, "%s at %u: shown %d, %d turned",
	       m->id, at.vt, svc_disp_shown(), turns);
	window(&lo, &hi);
	EXPECT(lo != 0u && lo <= at.vt && hi >= at.vt, "%s at %u: window %u to %u", m->id, at.vt,
	       lo, hi);
	if (dec.own_rate == POLICY_OWN_BARS) {
		check_turned_bars(&at, POLICY_ASPECT_AUTO, at.vt);
		/* no source sends less than the blank of its fastest mode */
		check_turned_bars(&at, POLICY_ASPECT_AUTO, lo > m->vt ? lo : m->vt);
		check_turned_bars(&at, POLICY_ASPECT_AUTO, hi);
		EXPECT(lo + 1u <= at.vt && hi >= at.vt + 1u, "%s at %u: from %u to %u", m->id,
		       at.vt, lo, hi);
		return;
	}
	turn_room = VARY_ROOM;
	/* the lines of a plan made for a long frame are too slow for the shortest one: a tear */
	if (more <= m->vt / 50u)
		check_turned(&at, POLICY_ASPECT_AUTO, least);
	EXPECT(last("scaler_sync_delay", 0)->arg[0] +
			       65536.0 * last("scaler_sync_delay", 0)->arg[1] <
		       (double)least * m->ht,
	       "%s at %u: the start is lost in the shortest frame", m->id, at.vt);
	check_turned(&at, POLICY_ASPECT_AUTO, at.vt);
	check_turned(&at, POLICY_ASPECT_AUTO, hi);
	turn_room = TURN_ROOM;
}

static void test_turned_vary(void)
{
	unsigned int i;
	uint16_t more;

	scaler_store = SCALER_STORE_TURN;
	for (i = 0u; i < ARRAY_SIZE(follows); i++) {
		if (follows[i].h == 1536u)
			continue;
		for (more = 0u; more <= follows[i].vt / 10u; more += follows[i].vt / 50u)
			turned_vary(&follows[i], more, follows[i].vt);
	}
	/* as high as the panel: all its columns, which the memory has no room for (upright) */
	for (i = 0u; i < ARRAY_SIZE(follows); i++) {
		if (follows[i].h != 1536u)
			continue;
		fake_reset();
		fake_script("svc_set_get", (const uint16_t[]){ 1u }, 1u);
		run(EV_START);
		input(&follows[i]);
		svc_vrr_publish();
		run(EV_IN_TIMING);
		EXPECT(last("scaler_scaling", 0)->arg[0] == follows[i].w, "%s: %u columns",
		       follows[i].id, last("scaler_scaling", 0)->arg[0]);
	}
	/* read more slowly than written: less room, the window's own low end has none */
	for (i = 0u; i < ARRAY_SIZE(slow); i++) {
		if (slow[i].own)
			turned_vary(&slow[i], 0u, slow[i].vt - slow[i].vt / 50u);
	}
	scaler_store = 0u;
	fake_reset();
}

/*
 * ---- the panel's bars above and below a picture whose own V blank is too short for them: read out
 * of the memory in less time than it is written. win_w and win_h: with the setting Auto
 */
static const struct mode bars[] = {
	{ .id = "1280x720@60", 74250u, 1650u, 750u, 1280u, 720u, 1u, 2048u, 1152u },
	{ .id = "1280x720@50", 74250u, 1980u, 750u, 1280u, 720u, 1u, 2048u, 1152u },
	{ .id = "1920x1080@60", 148500u, 2200u, 1125u, 1920u, 1080u, 1u, 2048u, 1152u },
	{ .id = "1920x1080@60RB", 138500u, 2080u, 1111u, 1920u, 1080u, 1u, 2048u, 1152u },
	{ .id = "1920x1080@50", 148500u, 2640u, 1125u, 1920u, 1080u, 1u, 2048u, 1152u },
	{ .id = "1920x1080@30", 74250u, 2200u, 1125u, 1920u, 1080u, 1u, 2048u, 1152u },
	{ .id = "1920x1080@24", 74250u, 2750u, 1125u, 1920u, 1080u, 1u, 2048u, 1152u },
	{ .id = "1920x1080, 1350 lines", 148500u, 2200u, 1350u, 1920u, 1080u, 1u, 2048u, 1152u },
	{ .id = "1920x1200@60", 193250u, 2592u, 1245u, 1920u, 1200u, 1u, 2048u, 1280u },
	{ .id = "1920x1200@60RB", 154000u, 2080u, 1235u, 1920u, 1200u, 1u, 2048u, 1280u },
	{ .id = "1680x1050@60RB", 119000u, 1840u, 1080u, 1680u, 1050u, 1u, 2048u, 1280u },
	{ .id = "1366x768@60", 85500u, 1792u, 798u, 1366u, 768u, 1u, 2048u, 1152u },
	{ .id = "2048x1152@60RB", 156750u, 2208u, 1185u, 2048u, 1152u, 1u, 2048u, 1152u },
	/* a V blank that is long enough: the line buffer, as before */
	{ .id = "1920x1080, 1500 lines", 198000u, 2200u, 1500u, 1920u, 1080u, 0u, 2048u, 1152u },
	/* the panel's own shape */
	{ .id = "1024x768@60", 65000u, 1344u, 806u, 1024u, 768u, 0u, 2048u, 1536u },
	{ .id = "1280x1024@60", 108000u, 1688u, 1066u, 1280u, 1024u, 0u, 1920u, 1536u },
	/* more lines than the window has: some are taken away before the memory */
	{ .id = "2560x1080@60", 198000u, 3000u, 1100u, 2560u, 1080u, 1u, 2048u, 864u },
	{ .id = "2560x1440@60RB", 241500u, 2720u, 1481u, 2560u, 1440u, 1u, 2048u, 1152u },
	{ .id = "2560x1440@30", 118375u, 2720u, 1451u, 2560u, 1440u, 1u, 2048u, 1152u },
	{ .id = "3840x2160@30", 297000u, 4400u, 2250u, 3840u, 2160u, 1u, 2048u, 1152u },
	{ .id = "3840x2160@24", 297000u, 5500u, 2250u, 3840u, 2160u, 1u, 2048u, 1152u },
	/* a whole panel full of lines, more than it has */
	{ .id = "2048x1600@50", 193000u, 2208u, 1748u, 2048u, 1600u, 0u, 1966u, 1536u },
};

/* the lines and columns of it in the memory */
static unsigned int kept(unsigned int in, unsigned int out)
{
	return in < out ? in : out;
}

/* the least room between writing and reading, input lines */
#define BARS_ROOM 4.0
/* pixels the display side may hold ahead of what it shows */
#define FIFO_PIXELS 8320.0

/*
 * every line is read behind its writing and before the one of the next frame, frames of @v lines.
 * Of an interlaced input it is the lines of a field: a field is half a line longer than its V
 * total, and the second one comes in and is shown half a line from where the first one is. Both
 * fields put together are read no sooner than one of them
 */
static void check_bars_time(const struct mode *m, uint8_t aspect, uint16_t v)
{
	const struct fake_call *c = last("scaler_sync_delay", 0);
	double delay = (c->arg[0] + 65536.0 * c->arg[1]) / m->ht;
	double half = il != 0u ? 0.5 : 0.0;
	/* a display line, in input lines */
	double line = (m->vt + half) / svc_stream.s.v_total;
	unsigned int lines = kept(m->h, last("scaler_display_act", 0)->arg[1]);
	double each = (double)m->h / lines; /* input lines for one in the memory */
	double step = line * last("scaler_display_act", 0)->arg[1] / lines;
	double first = svc_in.w.v_start + 1.0; /* the measured start is a line early */
	double read = delay + line * last("scaler_display_act_at", 0)->arg[1];
	uint16_t columns = last("scaler_scaling", 0)->arg[0];
	double behind = 1e9, before = 1e9, room;
	unsigned int i;

	EXPECT(delay < v, "%s aspect %u: the start is lost in a frame of %u lines", m->id, aspect,
	       v);
	for (i = 0u; i < lines; i++) {
		/* the end of a line that comes in against the start of its reading */
		room = read + i * step - FIFO_PIXELS / columns * (step < each ? each : 0.0) -
		       (first + (i + 1.0) * each) - 2.0 * half;
		behind = room < behind ? room : behind;
		room = v + first + i * each - (read + (i + 1.0) * step) - half;
		before = room < before ? room : before;
	}
	EXPECT(behind >= BARS_ROOM, "%s aspect %u: read %.1f lines behind its writing", m->id,
	       aspect, behind);
	EXPECT(before >= BARS_ROOM, "%s aspect %u: read %.1f lines before the next", m->id, aspect,
	       before);
	/* what the display side reads at its V sync */
	EXPECT(delay >= first + AHEAD_PIXELS / columns * each + 3.0, "%s aspect %u: V sync at %.1f",
	       m->id, aspect, delay);
	/* and no later than it takes: the picture's end follows its last line */
	EXPECT(behind <= 20.0 || delay <= first + AHEAD_PIXELS / columns * each + 10.0,
	       "%s aspect %u: %.1f lines late for nothing", m->id, aspect, behind);
}

static void check_bars(const struct mode *m, uint8_t aspect)
{
	double in = m->khz * 1000.0 / m->ht;
	/* both fields at the most */
	double out = (double)dec.lr_hz * kept(m->h << il, dec.win_h) / dec.win_h;
	double hz = in / (il != 0u ? m->vt + 0.5 : m->vt);
	unsigned int all = kept(m->w, dec.win_w);
	uint16_t columns = last("scaler_scaling", 0)->arg[0];

	EXPECT(svc_disp_shown() && in_memory == 1 && upright == 1, "%s aspect %u: %d entries",
	       m->id, aspect, upright);
	EXPECT(dec.cap_w == m->w && dec.cap_h == m->h, "%s: the whole picture", m->id);
	EXPECT(dec.lr_hz <= PANEL_POLICY_VERIFIED_LR_CAP_HZ &&
		       dec.lr_hz / 1000.0 * dec.dh <= PANEL_POLICY_VERIFIED_DCLK_MAX_KHZ,
	       "%s: %u Hz, DH %u", m->id, dec.lr_hz, dec.dh);
	EXPECT(dec.dv >= 1545u && (dec.dv - 1536u) * 1e6 / dec.lr_hz <= 1840.0, "%s: DV %u", m->id,
	       dec.dv);
	/* one display frame for each input frame */
	EXPECT(dec.lr_hz > (hz - 0.05) * dec.dv && dec.lr_hz < (hz + 0.05) * dec.dv,
	       "%s: %u Hz of %u lines", m->id, dec.lr_hz, dec.dv);
	EXPECT(svc_stream.s.v_total == dec.dv, "%s: %u lines", m->id, svc_stream.s.v_total);
	EXPECT(last("scaler_frame_sync", 0)->arg[0] == 1u, "%s: it follows", m->id);
	EXPECT(columns * (in + out) <= PIXELS_S, "%s aspect %u: %u columns are too many", m->id,
	       aspect, columns);
	EXPECT(columns == all || (columns < all && (columns + 10.0) * (in + out) > PIXELS_S),
	       "%s aspect %u: %u columns are too few", m->id, aspect, columns);
}

static void bars_show(const struct mode *m, uint8_t aspect)
{
	fake_reset();
	upright = 0;
	svc_vrr_publish(); /* variable refresh Off: no window of the test before */
	(void)svc_disp_aspect_set(aspect);
	run(EV_START);
	slow_show(m);
}

/* does the setting ask for the shape of the source, in a window lower than the panel? */
static bool bars_asked(const struct mode *m, uint8_t aspect)
{
	unsigned int n = 1536u / m->h; /* of a whole factor */

	if (!m->own || aspect == POLICY_ASPECT_FULL || aspect == POLICY_ASPECT_ZOOM)
		return false;
	if (aspect == POLICY_ASPECT_AUTO)
		return true;
	/* 1:1 cuts what is larger than the panel */
	if (aspect == POLICY_ASPECT_NATIVE)
		return m->w <= 2048u && m->h <= 1536u;
	/* no whole factor for more lines than the panel has: as Auto */
	return n * m->w <= 2048u && n * m->h < 1536u;
}

static void test_bars(void)
{
	struct mode_decision with;
	unsigned int i;
	uint8_t a;

	for (i = 0u; i < ARRAY_SIZE(bars); i++) {
		for (a = 0u; a < POLICY_ASPECT_COUNT; a++) {
			EXPECT(decide(&bars[i], a, POLICY_STORE_ON) == E_OK, "%s", bars[i].id);
			with = dec;
			if (!bars_asked(&bars[i], a)) {
				/* a long V blank has a way of its own (POLICY_OWN_LINES) */
				if (dec.own_rate == POLICY_OWN_LINES && bars[i].vt == 1350u)
					continue;
				EXPECT(dec.own_rate == 0u && dec.meas == 0u, "%s aspect %u: %u",
				       bars[i].id, a, dec.own_rate);
				(void)decide(&bars[i], a, POLICY_STORE_NONE);
				EXPECT(memcmp(&with, &dec, sizeof(dec)) == 0,
				       "%s aspect %u: as before", bars[i].id, a);
				continue;
			}
			EXPECT(dec.own_rate == POLICY_OWN_BARS, "%s aspect %u: %u", bars[i].id, a,
			       dec.own_rate);
			/* the shape, to a pixel or two; the bars are the panel's */
			EXPECT((uint32_t)dec.win_w * bars[i].h + 2u * bars[i].h >=
					       (uint32_t)dec.win_h * bars[i].w &&
				       (uint32_t)dec.win_w * bars[i].h <=
					       (uint32_t)dec.win_h * bars[i].w + 2u * bars[i].h,
			       "%s aspect %u: %ux%u", bars[i].id, a, dec.win_w, dec.win_h);
			EXPECT(dec.win_x == ((2048u - dec.win_w) / 2u & ~1u) &&
				       dec.win_y == ((1536u - dec.win_h) / 2u & ~1u),
			       "%s aspect %u: at %u, %u", bars[i].id, a, dec.win_x, dec.win_y);
			if (a == POLICY_ASPECT_AUTO)
				EXPECT(dec.win_w == bars[i].win_w && dec.win_h == bars[i].win_h,
				       "%s: %ux%u", bars[i].id, dec.win_w, dec.win_h);
			if (a == POLICY_ASPECT_NATIVE)
				EXPECT(dec.win_w == bars[i].w && dec.win_h == bars[i].h,
				       "%s: %ux%u", bars[i].id, dec.win_w, dec.win_h);
			bars_show(&bars[i], a);
			check_bars(&bars[i], a);
			check_bars_time(&bars[i], a, bars[i].vt);
			/* turned: the same plan, the start is another */
			(void)decide(&bars[i], a, TURNED);
			EXPECT(memcmp(&with, &dec, sizeof(dec)) == 0, "%s aspect %u: turned",
			       bars[i].id, a);
			scaler_store = SCALER_STORE_TURN;
			turns = 0;
			bars_show(&bars[i], a);
			check_turned_bars(&bars[i], a, bars[i].vt);
			scaler_store = 0u;
			/* without the memory: the panel's width and too high for it */
			(void)decide(&bars[i], a, POLICY_STORE_NONE);
			EXPECT(dec.own_rate == 0u && dec.win_h > 1280u && dec.win_w == 2048u &&
				       dec.meas == 1u,
			       "%s aspect %u: %ux%u without", bars[i].id, a, dec.win_w, dec.win_h);
			with = dec;
			with.meas = 0u;
			(void)decide(&bars[i], a, POLICY_STORE_FLAT);
			EXPECT(memcmp(&with, &dec, sizeof(dec)) == 0, "%s aspect %u: no bars",
			       bars[i].id, a);
		}
	}
	/* the shape is the one the source names: the same 720x480 as 4:3 needs no bars */
	for (i = 0u; i < 2u; i++) {
		pic = i == 0u ? POLICY_PIC_4_3 : POLICY_PIC_16_9;
		bars_show(&follows[1], POLICY_ASPECT_AUTO);
		(void)decide(&follows[1], POLICY_ASPECT_AUTO, POLICY_STORE_ON);
		EXPECT(dec.own_rate == (i == 0u ? 0u : POLICY_OWN_BARS) &&
			       dec.win_h == (i == 0u ? 1536u : 1152u),
		       "%s, picture aspect %02X: %u, %u lines", follows[1].id, pic, dec.own_rate,
		       dec.win_h);
		if (i == 0u)
			continue;
		check_bars(&follows[1], POLICY_ASPECT_AUTO);
		check_bars_time(&follows[1], POLICY_ASPECT_AUTO, follows[1].vt);
	}
	pic = 0u;
	(void)svc_disp_aspect_set(POLICY_ASPECT_AUTO);
}

static const struct mode wide_field = { .id = "2048x1080i65", 80438u, 2200u, 562u, 2048u, 540u };

/*
 * an interlaced input (the table fields[]) with the panel's bars: one plan for the field that is
 * shown alone and for both put together, wherever in the blank the picture starts
 */
static void test_bars_fields(void)
{
	struct mode_decision with;
	const struct mode *m;
	unsigned int i;
	uint16_t start;
	uint8_t a;
	bool asked;

	il = 1u;
	for (i = 0u; i < 2u * ARRAY_SIZE(fields) * POLICY_ASPECT_COUNT; i++) {
		m = &fields[i / 2u / POLICY_ASPECT_COUNT];
		a = (uint8_t)(i / 2u % POLICY_ASPECT_COUNT);
		pic = (i & 1u) != 0u ? POLICY_PIC_16_9 : 0u;
		/*
		 * 1080i is 16:9 without being told, the others are 4:3 then. A whole factor of
		 * 480i and 576i is wider than the panel: cut, as before
		 */
		asked = a != POLICY_ASPECT_FULL && a != POLICY_ASPECT_ZOOM &&
			(m->h == 540u || (pic != 0u && a <= POLICY_ASPECT_NATIVE));
		EXPECT(decide(m, a, POLICY_STORE_ON) == E_OK, "%s", m->id);
		with = dec;
		if (!asked) {
			EXPECT(dec.own_rate == 0u && dec.meas == 0u, "%s aspect %u, %02X: %u",
			       m->id, a, pic, dec.own_rate);
			(void)decide(m, a, POLICY_STORE_NONE);
			EXPECT(memcmp(&with, &dec, sizeof(dec)) == 0, "%s aspect %u: as before",
			       m->id, a);
			continue;
		}
		EXPECT(dec.own_rate == POLICY_OWN_BARS && dec.in_half == 1u, "%s aspect %u: %u",
		       m->id, a, dec.own_rate);
		/* never lower than both fields: 1:1 and Integer are the window of Auto */
		EXPECT(dec.win_w == 2048u && dec.win_h == 1152u && dec.win_x == 0u &&
			       dec.win_y == 192u,
		       "%s aspect %u: %u,%u %ux%u", m->id, a, dec.win_x, dec.win_y, dec.win_w,
		       dec.win_h);
		for (start = 4u; start <= m->vt - m->h - 1u; start++) {
			fake_reset();
			upright = 0;
			fields_plans = 0u;
			svc_vrr_publish(); /* variable refresh Off */
			(void)svc_disp_aspect_set(a);
			run(EV_START);
			input(m);
			svc_in.w.v_start = start;
			svc_in.w.v_end = (uint16_t)(start + m->h - 1u);
			run(EV_IN_TIMING);
			svc_stream.err = E_OK;
			run(EV_PNL_STREAM_OK);
			slow_frames(0u);
			EXPECT(fields_plans == 3u, "%s: both ways are planned, %u", m->id,
			       fields_plans);
			check_bars(m, a);
			check_bars_time(m, a, m->vt);
		}
		(void)decide(m, a, TURNED);
		EXPECT(memcmp(&with, &dec, sizeof(dec)) == 0, "%s aspect %u: turned", m->id, a);
		/* without the memory: the panel's width and too high for it */
		(void)decide(m, a, POLICY_STORE_NONE);
		EXPECT(dec.own_rate == 0u && dec.win_h > 1280u && dec.meas == 1u,
		       "%s aspect %u: %ux%u without", m->id, a, dec.win_w, dec.win_h);
		with = dec;
		with.meas = 0u;
		(void)decide(m, a, POLICY_STORE_FLAT);
		EXPECT(memcmp(&with, &dec, sizeof(dec)) == 0, "%s aspect %u: no bars", m->id, a);
	}
	/* no standard has one that the memory is too slow for: this one is made up */
	pic = POLICY_PIC_16_9;
	bars_show(&wide_field, POLICY_ASPECT_AUTO);
	(void)decide(&wide_field, POLICY_ASPECT_AUTO, POLICY_STORE_ON);
	EXPECT(last("scaler_scaling", 0)->arg[0] < wide_field.w, "%s: stored narrower",
	       wide_field.id);
	check_bars(&wide_field, POLICY_ASPECT_AUTO);
	check_bars_time(&wide_field, POLICY_ASPECT_AUTO, wide_field.vt);
	/* its own shape is as low as both fields: as before */
	pic = 0u;
	(void)decide(&wide_field, POLICY_ASPECT_AUTO, POLICY_STORE_ON);
	EXPECT(dec.own_rate == 0u && dec.win_h > 1280u, "%s: %u lines", wide_field.id, dec.win_h);
	il = 0u;
	pic = 0u;
	(void)svc_disp_aspect_set(POLICY_ASPECT_AUTO);
}

/* the ways into and out of it: the start of the memory, a fault that stays, the turn */
static void test_bars_ways(void)
{
	unsigned int i;

	/* there at the start already: it fills the panel, and again when the memory is ready */
	fake_reset();
	upright = 0;
	svc_mem_state = 5u;
	run(EV_START);
	show(&bars[0]);
	frames();
	EXPECT(svc_disp_shown() && !in_memory && svc_disp_undecided(), "without the memory so far");
	EXPECT(last("scaler_display_act", 0)->arg[1] == 1536u, "the whole panel");
	svc_mem_state = MEM_READY;
	run(EV_DISP_ASPECT);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	slow_frames(0u);
	EXPECT(svc_disp_shown() && in_memory == 1 && !svc_disp_undecided(), "with bars after all");
	EXPECT(last("scaler_display_act", 0)->arg[1] == 1152u, "with bars");

	/* never clean there: three entries, then the whole panel out of the line buffer */
	fake_reset();
	upright = 0;
	run(EV_START);
	input(&bars[2]);
	run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	fake_script("scaler_faults", (const uint16_t[]){ SCALER_FAULT_FIFO }, 1u);
	for (i = 0u; i < 20u && upright < 3; i++)
		slow_wait(i);
	for (; i < 20u && in_memory; i++)
		slow_wait(i);
	EXPECT(upright == 3 && !in_memory && !svc_disp_shown(), "%d entries", upright);
	run(EV_DISP_ASPECT);
	fake_script("scaler_faults", (const uint16_t[]){ 0u }, 1u);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	frames();
	frames();
	EXPECT(svc_disp_shown() && !in_memory && upright == 3, "out of the line buffer");
	EXPECT(last("scaler_display_act", 0)->arg[1] == 1536u, "the whole panel");
	/* the next input is tried again */
	run(EV_IN_LOST);
	slow_show(&bars[0]);
	EXPECT(svc_disp_shown() && in_memory == 1 && upright == 4, "the next one has bars");

	/* turned, and never clean there: three entries, then turned over the whole panel */
	fake_reset();
	upright = 0;
	turns = 0;
	scaler_store = SCALER_STORE_TURN;
	run(EV_START);
	slow_show(&bars[0]);
	EXPECT(svc_disp_shown() && turns == 1 && upright == 0, "turned");
	EXPECT(last("scaler_display_act", 0)->arg[1] == 1152u, "turned, with bars");
	run(EV_IN_LOST);
	input(&bars[2]);
	run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	fake_script("scaler_faults", (const uint16_t[]){ SCALER_FAULT_FIFO }, 1u);
	for (i = 0u; i < 20u && turns < 4; i++)
		slow_wait(i);
	for (; i < 20u && in_memory; i++)
		slow_wait(i);
	EXPECT(turns == 4 && !in_memory && !svc_disp_shown(), "%d entries", turns);
	run(EV_DISP_ASPECT);
	fake_script("scaler_faults", (const uint16_t[]){ 0u }, 1u);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	frames();
	frames();
	EXPECT(svc_disp_shown() && in_memory == SCALER_STORE_TURN && turns == 5 && upright == 0,
	       "turned after all: shown %d, in memory %d, %d turned", svc_disp_shown(), in_memory,
	       turns);
	EXPECT(read_from == 0u, "without bars it is read from the V sync on");
	EXPECT(last("scaler_display_act", 0)->arg[1] == 1536u, "the whole panel");
	scaler_store = 0u;
}

/* with variable refresh On: every length of a frame inside the window has the same start */
static void test_bars_vary(void)
{
	static const uint8_t of[] = { 0u, 2u, 8u, 9u, 16u, 17u };
	struct mode at;
	unsigned int i;
	uint16_t more, lo, hi;

	for (i = 0u; i < ARRAY_SIZE(of); i++) {
		for (more = 0u; more <= bars[of[i]].vt / 3u; more += bars[of[i]].vt / 40u) {
			at = bars[of[i]];
			at.vt += more;
			fake_reset();
			fake_script("svc_set_get", (const uint16_t[]){ 1u }, 1u);
			upright = 0;
			run(EV_START);
			input(&at);
			svc_vrr_publish();
			at.vt = svc_in.t.v_total;
			(void)decide(&at, POLICY_ASPECT_AUTO, VARY);
			run(EV_IN_TIMING);
			svc_stream.err = E_OK;
			run(EV_PNL_STREAM_OK);
			slow_frames(0u);
			if (dec.own_rate == 0u)
				continue; /* the line buffer has the time for them */
			EXPECT(svc_disp_shown() && upright == 1, "%s, %u lines: shown", at.id,
			       at.vt);
			window(&lo, &hi);
			EXPECT(lo != 0u && lo + 1u <= at.vt && hi >= at.vt + 1u,
			       "%s, %u lines: from %u to %u", at.id, at.vt, lo, hi);
			check_bars_time(&at, POLICY_ASPECT_AUTO, at.vt);
			check_bars_time(&at, POLICY_ASPECT_AUTO, lo);
			check_bars_time(&at, POLICY_ASPECT_AUTO, hi);
			/* 2.3 ms of blank reach from 60 Hz down to 53.3 Hz and no further */
			if (at.khz * 1000.0 / at.ht / at.vt < 53.3)
				continue;
			EXPECT(lo <= bars[of[i]].vt, "%s, %u lines: 60 Hz is below %u", at.id,
			       at.vt, lo);
			EXPECT(at.khz * 1000.0 / at.ht / hi <= 53.4, "%s, %u lines: only to %u",
			       at.id, at.vt, hi);
		}
	}
	fake_reset();
}

/*
 * with variable refresh On the V total a plan with bars was made for is inside its window, by the
 * line the measure may be off. A source outside it is refused. Few lines are the hard case: the
 * display's shortest blank is 9 of its own lines, 3 of 480p's and of a field's
 */
static void bars_window(const struct mode *m)
{
	uint16_t lo, hi;

	fake_reset();
	fake_script("svc_set_get", (const uint16_t[]){ 1u }, 1u);
	upright = 0;
	run(EV_START);
	input(m);
	svc_vrr_publish();
	(void)decide(m, POLICY_ASPECT_AUTO, VARY);
	run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	slow_frames(0u);
	EXPECT(dec.own_rate == POLICY_OWN_BARS && svc_disp_shown() && upright == 1,
	       "%s, VRR On: shown with bars, %u", m->id, dec.own_rate);
	window(&lo, &hi);
	EXPECT(lo != 0u && lo + 1u <= m->vt && hi >= m->vt + 1u, "%s, VRR On: %u of %u to %u",
	       m->id, m->vt, lo, hi);
}

static void test_bars_windows(void)
{
	static const struct mode wide[] = {
		{ .id = "720x480@60", 27000u, 858u, 525u, 720u, 480u },
		{ .id = "720x576@50", 27000u, 864u, 625u, 720u, 576u },
	};
	unsigned int i;

	pic = POLICY_PIC_16_9;
	for (i = 0u; i < ARRAY_SIZE(wide); i++)
		bars_window(&wide[i]);
	il = 1u;
	for (i = 0u; i < ARRAY_SIZE(fields); i++)
		bars_window(&fields[i]);
	il = 0u;
	pic = 0u;
	fake_reset();
}

int main(void)
{
	unsigned int i;

	test_policy();
	test_slow_policy();
	test_narrow();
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
	test_turned_fields();
	test_cold(&follows[0], SCALER_STORE_TURN);
	test_cold(&follows[0], 0u);
	test_wake(&modes[1], 0u);
	test_wake(&follows[0], SCALER_STORE_TURN);
	test_slow_show();
	test_slow_vary();
	test_turned_vary();
	test_bars();
	test_bars_fields();
	test_bars_ways();
	test_bars_vary();
	test_bars_windows();
	return expect_summary("own_rate");
}
