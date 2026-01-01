// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of an interlaced input in an image with the frame memory (SILMA_FRAMEMEM, POLICY_BOB,
 * spec/board/rtd2556t_97.md "Two fields in the memory"): the display service plans the scale-up of
 * the field and of the whole picture, takes the picture through the memory, and leaves it in the
 * line buffer when it is not clean there.
 */
#ifndef SILMA_FRAMEMEM
#define SILMA_FRAMEMEM 1 /* the style gate reads this file without the Makefile's switch */
#endif
#include <string.h>

#include "ip/scaler/scaler.h"
#include "lib/mode_policy.h"
#include "svc/svc.h"
#include "tests/host/expect.h"
#include "tests/host/fake_ip/fake_ip.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

uint8_t XDATA scaler_store;
uint8_t XDATA svc_mem_state;
struct scaler_fields XDATA scaler_fields;

static int entries, in_memory;
uint8_t XDATA scaler_store_lead;
static int plans[SCALER_SHOWS];
static struct scale_pass up[SCALER_SHOWS];

void scaler_fields_plan(uint8_t show, const struct scale_pass *pass)
{
	EXPECT(show < SCALER_SHOWS, "way %u", show);
	EXPECT(show == SCALER_SHOW_FIELD || plans[SCALER_SHOW_FIELD] > plans[SCALER_SHOW_BOTH],
	       "the field first");
	plans[show]++;
	up[show] = *pass;
	if (show == SCALER_SHOW_FIELD)
		scaler_fields.ready = 1u;
	if (!pass->on[SCALE_V])
		scaler_fields.ready = 0u;
}

uint8_t scaler_store_in(uint8_t early)
{
	(void)early;
	if (scaler_fields.ready == 0u || in_memory != 0)
		return 0u;
	entries++;
	in_memory = 1;
	return 1u;
}

uint8_t scaler_store_out(void)
{
	uint8_t was = (uint8_t)in_memory;

	in_memory = 0;
	return was;
}

void scaler_turn_stop(void)
{
}

void scaler_store_own(uint32_t len, uint8_t rate, uint16_t top)
{
	EXPECT(0, "no input of its own rate here: %u, %u, %u", (unsigned int)len, rate, top);
}

void scaler_store_read_from(uint16_t top)
{
	EXPECT(0, "no turned picture with bars here: %u", top);
}

bool svc_mem_returns(void)
{
	return false;
}

bool svc_panel_bl_lit(void)
{
	return true;
}

struct mode {
	const char *id;
	uint32_t khz;
	uint16_t ht, vt, w, h; /* of one field */
	uint8_t rep;
	uint8_t field;
};

static const struct mode modes[] = {
	{ "1080i60", 74250u, 2200u, 562u, 1920u, 540u, 1u, SVC_FIELD_MAC },
	{ "1080i50", 74250u, 2640u, 562u, 1920u, 540u, 1u, SVC_FIELD_MAC },
	{ "480i60", 27000u, 1716u, 262u, 1440u, 240u, 2u, SVC_FIELD_MAC },
	{ "576i50", 27000u, 1728u, 312u, 1440u, 288u, 2u, SVC_FIELD_MAC },
};

static const struct mode plain = { "1080p60", 148500u, 2200u, 1125u, 1920u, 1080u, 1u, 0u };

/* the picture aspect the source sends: 4:3 fills the panel, 16:9 has the panel's bars */
static uint8_t pic = POLICY_PIC_4_3;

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
	svc_in.pic_aspect = pic;
	svc_in.pixel_rep = m->rep;
	svc_in.field = m->field;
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

/* every wait for clean frames clears the event and reads 0, at its end there was a frame */
static void frame_events(void)
{
	static const uint16_t seen[] = { 0u, 1u, 0u, 1u, 0u, 1u, 0u, 1u, 0u, 1u, 0u, 1u, 0u, 1u };

	fake_script("scaler_dvs_seen", seen, ARRAY_SIZE(seen));
}

/* the clean frames of the tune, those the entry has cut, the clean ones behind it, ... */
static void frames(void)
{
	int i;

	for (i = 0; i < 12 && !svc_disp_shown(); i++)
		run(EV_TIMER);
}

static void show(const struct mode *m)
{
	entries = 0;
	memset(plans, 0, sizeof(plans));
	input(m);
	frame_events();
	run(EV_IN_TIMING);
	svc_stream.err = E_OK;
	run(EV_PNL_STREAM_OK);
	frames();
}

static void fresh(void)
{
	fake_reset();
	in_memory = 0;
	scaler_fields.ready = 0u;
	svc_mem_state = MEM_READY;
	run(EV_START);
}

static void through(const struct mode *m)
{
	uint32_t one, both;

	fresh();
	show(m);
	EXPECT(svc_disp_shown() && in_memory && entries == 1, "%s: %d entries, shown %d", m->id,
	       entries, svc_disp_shown());
	EXPECT(plans[SCALER_SHOW_FIELD] == 1 && plans[SCALER_SHOW_BOTH] == 1, "%s: %d and %d",
	       m->id, plans[SCALER_SHOW_FIELD], plans[SCALER_SHOW_BOTH]);
	one = up[SCALER_SHOW_FIELD].factor[SCALE_V];
	both = up[SCALER_SHOW_BOTH].factor[SCALE_V];
	EXPECT(both + 2u >= 2u * one && both <= 2u * one + 2u, "%s: factors %u and %u", m->id,
	       (unsigned int)one, (unsigned int)both);
	EXPECT(up[SCALER_SHOW_BOTH].on[SCALE_V], "%s: the whole picture scales up", m->id);
}

/* a fault behind each entry: DISP_STORE_MISSES of them, then the line buffer; not for good */
static void not_clean(void)
{
	static const uint16_t faults[] = { 0u, SCALER_FAULT_FIFO, 0u, SCALER_FAULT_FIFO,
					   0u, SCALER_FAULT_FIFO, 0u };

	fresh();
	fake_script("scaler_faults", faults, ARRAY_SIZE(faults));
	show(&modes[0]);
	EXPECT(svc_disp_shown() && !in_memory && entries == 3, "in the line buffer, %d entries",
	       entries);
	run(EV_IN_LOST);
	show(&modes[3]);
	EXPECT(svc_disp_shown() && in_memory && entries == 1, "the next input: %d entries",
	       entries);
}

static void without(void)
{
	fresh();
	svc_mem_state = MEM_FAILED;
	show(&modes[0]);
	EXPECT(svc_disp_shown() && !in_memory && plans[SCALER_SHOW_FIELD] == 0, "no memory: %d",
	       plans[SCALER_SHOW_FIELD]);
	fresh();
	scaler_fields.ready = 1u; /* of an interlaced picture before */
	show(&plain);
	EXPECT(svc_disp_shown() && !in_memory && scaler_fields.ready == 0u, "%s", plain.id);
}

int main(void)
{
	unsigned int i;

	for (i = 0u; i < 2u * ARRAY_SIZE(modes); i++) {
		pic = i % 2u == 0u ? POLICY_PIC_16_9 : POLICY_PIC_4_3;
		through(&modes[i / 2u]);
	}
	not_clean();
	without();
	return expect_summary("test_fields_plan");
}
