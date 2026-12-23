// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the audio service (svc/svc_audio.c, compiled in, fake verbs): the DAC start stages
 * at 100 / 500 / 100 ms (also across the wrap of the ms clock); the play gate; the order of
 * spec/audio/README.md O3 / O4 (unmute: watch on, volume up, amp last after a FRESH ramp done;
 * mute: amp first, then volume 0, watch off after the ramp or 400 ms, also when the gate opens
 * again); a stale done flag never counts; volume changes; power loss from every state (the DAC goes
 * down only after the mute ramp); the ramp-up bound; and a long random walk over power, gate,
 * volume, ramp progress and clock wrap that checks the invariants at every verb call. Built twice:
 * with the board default (BOARD_AUDIO_AMP_RELEASE 0: any amp release fails at once, S2) and with 1.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

#define __at(a)         /* placed by the linker on the target */
#define __bit   uint8_t /* kernel/kshared.h */
#define __interrupt(n)
#define __naked
#include "lib/audio_play.c"
#include "svc/svc_audio.c"

/* call log: one letter per verb call, with its argument */
static char log_buf[512];
static unsigned int log_n;
static unsigned int amp_releases;
static bool amp_open;
static uint16_t dvc_set;  /* last target written */
static uint16_t dvc_live; /* live gain read-back: the ramp reaches the target only by reach() */
static bool dac_on;
static uint16_t now;
static bool walk; /* the random walk: no log, invariants only */

static void log_put(char c, unsigned int arg)
{
	if (!walk && log_n + 8u < sizeof(log_buf))
		log_n += (unsigned int)snprintf(log_buf + log_n, sizeof(log_buf) - log_n, "%c%u ",
						c, arg);
}

void audio_dac_stage(uint8_t stage)
{
	log_put('D', stage);
	if (stage == AUD_DAC_OFF) {
		/* the DAC goes down only muted and with the volume target 0 */
		EXPECT(!amp_open && dvc_set == 0u, "DAC off with amp %u, target %u", amp_open,
		       dvc_set);
		dac_on = false;
	} else {
		dac_on = true;
	}
}

void audio_dvc_target(uint16_t target)
{
	log_put('V', target);
	/* mute order: the amp is muted before the volume goes down to 0 */
	EXPECT(target != 0u || !amp_open, "volume 0 with the amp released at %u", now);
	dvc_set = target;
}

bool audio_dvc_done(uint16_t target)
{
	return dvc_live == target;
}

void audio_fifo_watch(uint8_t on)
{
	log_put('W', on);
}

void board_amp_mute(bool mute)
{
	log_put('A', mute);
	if (!mute) {
		amp_releases++;
		EXPECT(BOARD_AUDIO_AMP_RELEASE,
		       "amp released on a board that forbids it (state %u, %u ms)",
		       svc_audio_state(), now);
		/* the amp last: only after the ramp reached the target that was set last */
		EXPECT(dvc_live == dvc_set && dvc_set != 0u,
		       "amp released before the ramp (live %u, set %u)", dvc_live, dvc_set);
	}
	amp_open = !mute;
}

static void reach(void)
{
	dvc_live = dvc_set;
}

static void log_clear(void)
{
	log_n = 0u;
	log_buf[0] = '\0';
}

#define EXPECT_LOG(want) EXPECT(strcmp(log_buf, want) == 0, "log '%s', want '%s'", log_buf, want)
#define EXPECT_ST(want)                                                             \
	EXPECT(svc_audio_state() == (want), "state %u, want %u", svc_audio_state(), \
	       (unsigned int)(want))

struct audio_view aud_view;    /* kernel/xram_abs.c */
static struct audio_view view; /* the next step's; now_ms is step_at()'s */

static void step_at(uint16_t t)
{
	now = t;
	aud_view = view;
	aud_view.now_ms = now;
	svc_audio_step();
}

/* power on at t and run the DAC start to the waiting state */
static void start_dac(uint16_t t)
{
	memset(&view, 0, sizeof(view));
	view.vol = 50u;
	dvc_live = 0u;
	svc_audio_init();
	EXPECT_LOG("A1 V0 ");
	log_clear();
	step_at(t);
	EXPECT_ST(AUD_ST_OFF);
	view.power = 1u;
	step_at(t);
	EXPECT_ST(AUD_ST_DAC_INIT);
	step_at((uint16_t)(t + 99u));
	EXPECT_ST(AUD_ST_DAC_INIT);
	step_at((uint16_t)(t + 100u));
	EXPECT_ST(AUD_ST_DAC_CHG);
	step_at((uint16_t)(t + 599u));
	EXPECT_ST(AUD_ST_DAC_CHG);
	step_at((uint16_t)(t + 600u));
	EXPECT_ST(AUD_ST_DAC_DEPOP);
	step_at((uint16_t)(t + 699u));
	EXPECT_ST(AUD_ST_DAC_DEPOP);
	step_at((uint16_t)(t + 700u));
	EXPECT_ST(AUD_ST_WAIT);
	EXPECT_LOG("D1 D2 D3 D4 ");
	log_clear();
}

/* from WAIT: open the gate and ramp to PLAY at t */
static void to_play(uint16_t t)
{
	view.stream_ok = 1u;
	view.picture = 1u;
	view.user_mute = 0u;
	step_at(t);
	reach();
	step_at((uint16_t)(t + 1u));
	EXPECT_ST(AUD_ST_PLAY);
	log_clear();
}

static void test_wrap(void)
{
	/* the DAC start crosses 65535 -> 0 */
	start_dac(65300u);
	EXPECT_ST(AUD_ST_WAIT);
}

static void test_gate(void)
{
	start_dac(1000u);
	/* stream and picture, but the user mute on: stays waiting */
	view.stream_ok = 1u;
	view.picture = 1u;
	view.user_mute = 1u;
	step_at(2000u);
	EXPECT_ST(AUD_ST_WAIT);
	/* picture off: stays waiting */
	view.user_mute = 0u;
	view.picture = 0u;
	step_at(2001u);
	EXPECT_ST(AUD_ST_WAIT);
	EXPECT_LOG("");
	/* gate opens: watch on, volume up; the amp waits */
	view.picture = 1u;
	step_at(2002u);
	EXPECT_ST(AUD_ST_RAMP_UP);
	EXPECT_LOG("W1 V8191 ");
	/* the gate closes part way up the ramp: amp first, then volume 0 */
	dvc_live = 4000u;
	log_clear();
	view.stream_ok = 0u;
	step_at(2003u);
	EXPECT_ST(AUD_ST_RAMP_DOWN);
	EXPECT_LOG("A1 V0 ");
	/* the gate opens again: the ramp down still runs to its end */
	view.stream_ok = 1u;
	step_at(2004u);
	EXPECT_ST(AUD_ST_RAMP_DOWN);
	/* no ramp done (live gain never got there): the 400 ms bound ends the wait */
	dvc_live = 4321u;
	log_clear();
	step_at(2402u);
	EXPECT_ST(AUD_ST_RAMP_DOWN);
	step_at(2403u);
	EXPECT_ST(AUD_ST_WAIT);
	EXPECT_LOG("W0 ");
	log_clear();
	/* the gate is open, but the old gain is still in use: up from 0 only */
	step_at(2413u);
	EXPECT_ST(AUD_ST_WAIT);
	EXPECT_LOG("");
	dvc_live = 0u;
	step_at(2423u);
	EXPECT_ST(AUD_ST_RAMP_UP);
	log_clear();
}

static void test_play_order(void)
{
	start_dac(1000u);
	amp_releases = 0u;
	view.stream_ok = 1u;
	view.picture = 1u;
	/* a stale done: the live gain still equals an earlier target (here 0 from the mute) */
	step_at(3000u);
	EXPECT_LOG("W1 V8191 ");
	log_clear();
	step_at(3010u);
	EXPECT_ST(AUD_ST_RAMP_UP);
	EXPECT_LOG("");
	/* a new volume during the ramp: new target; the old target reached does not count */
	view.vol = 100u;
	step_at(3015u);
	EXPECT_LOG("V16383 ");
	dvc_live = 8191u;
	step_at(3016u);
	EXPECT_ST(AUD_ST_RAMP_UP);
	log_clear();
	/* ramp done for the target set last: the amp is released last, only where allowed */
	reach();
	step_at(3020u);
	EXPECT_ST(AUD_ST_PLAY);
	EXPECT_LOG(BOARD_AUDIO_AMP_RELEASE ? "A0 " : "");
	log_clear();
	/* volume change while playing */
	view.vol = 50u;
	step_at(3030u);
	EXPECT_LOG("V8191 ");
	log_clear();
	step_at(3031u);
	EXPECT_LOG("");
	/* AVMUTE / loss: amp first, then volume 0; ramp done ends the wait */
	view.stream_ok = 0u;
	step_at(3040u);
	EXPECT_LOG("A1 V0 ");
	step_at(3041u);
	EXPECT_ST(AUD_ST_RAMP_DOWN);
	reach();
	step_at(3042u);
	EXPECT_ST(AUD_ST_WAIT);
	EXPECT(amp_releases == (BOARD_AUDIO_AMP_RELEASE ? 1u : 0u), "amp released %u times",
	       amp_releases);
	log_clear();
}

static void test_ramp_up_bound(void)
{
	start_dac(1000u);
	view.stream_ok = 1u;
	view.picture = 1u;
	step_at(4000u);
	step_at(4999u);
	EXPECT_ST(AUD_ST_RAMP_UP);
	EXPECT(svc_audio_ramp_faults() == 0u, "faults %u", svc_audio_ramp_faults());
	log_clear();
	step_at(5000u);
	EXPECT_ST(AUD_ST_RAMP_DOWN);
	EXPECT_LOG("A1 V0 ");
	EXPECT(svc_audio_ramp_faults() == 1u, "faults %u", svc_audio_ramp_faults());
	log_clear();
}

/* power loss in each state: OFF at the end, the DAC down only muted, after the mute ramp */
static void test_power_loss(void)
{
	uint8_t st;
	uint16_t t_off;

	for (st = AUD_ST_DAC_INIT; st <= AUD_ST_RAMP_DOWN; st++) {
		start_dac(1000u);
		switch (st) {
		case AUD_ST_DAC_INIT:
		case AUD_ST_DAC_CHG:
		case AUD_ST_DAC_DEPOP:
			svc_audio_init();
			view.power = 1u;
			step_at(6000u);
			if (st >= AUD_ST_DAC_CHG)
				step_at(6100u);
			if (st == AUD_ST_DAC_DEPOP)
				step_at(6600u);
			break;
		case AUD_ST_RAMP_UP:
			view.stream_ok = 1u;
			view.picture = 1u;
			step_at(6000u);
			break;
		case AUD_ST_PLAY:
			to_play(6000u);
			break;
		case AUD_ST_RAMP_DOWN:
			to_play(6000u);
			view.stream_ok = 0u;
			step_at(6010u);
			break;
		default:
			break;
		}
		EXPECT_ST(st);
		log_clear();
		view.power = 0u;
		t_off = (uint16_t)(now + 50u);
		step_at(t_off);
		if (st >= AUD_ST_RAMP_UP) {
			/* muted first; the DAC waits for the ramp */
			EXPECT_ST(AUD_ST_RAMP_DOWN);
			EXPECT(!strchr(log_buf, 'D'), "DAC down before the ramp: '%s'", log_buf);
			reach();
			step_at((uint16_t)(t_off + 1u));
		}
		EXPECT_ST(AUD_ST_OFF);
		EXPECT(strstr(log_buf, "D0 "), "power loss in %u: '%s'", st, log_buf);
		log_clear();
	}
	/* power loss in the ramp down with no done: the 400 ms bound */
	start_dac(1000u);
	to_play(8000u);
	view.power = 0u;
	step_at(8100u);
	step_at(8499u);
	EXPECT_ST(AUD_ST_RAMP_DOWN);
	step_at(8500u);
	EXPECT_ST(AUD_ST_OFF);
	log_clear();
}

/* random walk: power, gate terms, volume, ramp progress, time steps across the wrap */
static void test_walk(void)
{
	unsigned int i, plays = 0u;
	uint16_t t = 64000u;

	srand(12345u);
	start_dac(t);
	walk = true;
	for (i = 0u; i < 200000u; i++) {
		unsigned int r = (unsigned int)rand();

		switch (r % 16u) {
		case 0u:
			view.power = (uint8_t)!view.power;
			break;
		case 1u:
			view.stream_ok = (uint8_t)!view.stream_ok;
			break;
		case 2u:
			view.picture = (uint8_t)!view.picture;
			break;
		case 3u:
			view.user_mute = (uint8_t)((r >> 8) % 8u == 0u);
			break;
		case 4u:
			/*
			 * 1-120: a user volume 0 would also write target 0 with the amp open (not a
			 * mute)
			 */
			view.vol = (uint8_t)(1u + (r >> 8) % 120u);
			break;
		case 5u:
		case 6u:
		case 7u:
			reach();
			break;
		default:
			break;
		}
		/* bias toward a usable state so PLAY is reached often */
		if ((r >> 4) % 8u) {
			view.power = 1u;
			if ((r >> 7) % 4u) {
				view.stream_ok = 1u;
				view.picture = 1u;
			}
		}
		t = (uint16_t)(t + 1u + (r >> 12) % 64u);
		step_at(t);
		EXPECT(svc_audio_state() <= AUD_ST_RAMP_DOWN, "state %u", svc_audio_state());
		/* invariants of every state */
		if (svc_audio_state() != AUD_ST_PLAY)
			EXPECT(!amp_open, "amp released in state %u at %u", svc_audio_state(), t);
		if (svc_audio_state() == AUD_ST_OFF)
			EXPECT(!dac_on, "DAC on in OFF");
		if (svc_audio_state() == AUD_ST_PLAY)
			plays++;
		if (expect_failures > 20)
			break;
	}
	walk = false;
	EXPECT(plays > 1000u, "PLAY reached in %u steps only", plays);
	EXPECT(BOARD_AUDIO_AMP_RELEASE ? amp_releases > 0u : amp_releases == 0u, "amp releases %u",
	       amp_releases);
}

int main(void)
{
	test_wrap();
	test_gate();
	test_play_order();
	test_ramp_up_bound();
	test_power_loss();
	test_walk();
	return expect_summary(BOARD_AUDIO_AMP_RELEASE ?
				      "test_svc_audio (amp release allowed)" :
				      "test_svc_audio (board default: amp muted)");
}
