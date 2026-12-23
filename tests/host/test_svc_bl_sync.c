// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the DEBUG frame lock svc/svc_bl_sync_dbg.c (spec/backlight.md "Frame lock"): a PWM
 * and a display whose frame time is not the one the input's rate says run against each other. The
 * lock must bring the phase to its target from every start and hold it, with the time of the edges
 * known badly; the measuring mode must leave the PWM free; a new rate starts again.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port/compiler.h"
#include "tests/host/expect.h"

#define __at(a)         /* placed by the linker on the target */
#define __bit   uint8_t /* kernel/kshared.h */
#define __interrupt(n)
#define __naked
#include "svc/svc_bl_sync_dbg.c"

struct bl_sync_log svc_bl_sync_log; /* kernel/xram_abs.c */

struct svc_in_timing svc_in;
uint16_t scaler_edge_at;
static uint16_t counted;    /* the newest return of bl_pwm_count() */
static unsigned int clears; /* calls of bl_pwm_starts_clear() */

static double now;      /* counts since the start */
static double rise;     /* a rising edge of the light */
static double period;   /* counts of the PWM period in force */
static double frame;    /* counts of one display frame, edges at its multiples */
static double jitter;   /* the edge is read this many counts off, by turns */
static bool lit, edges; /* the backlight is on; the display makes frames */
static int timer;       /* ms to the event, -1 = stopped */
static uint16_t rate;
static unsigned int sets; /* calls of bl_pwm_period() */
static uint16_t gap;      /* counts between the two polls around an edge */

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define MS            ((double)BL_PWM_CYCLE_HZ / 1000.0)

uint16_t k_now16(void)
{
	return (uint16_t)(uint32_t)(now / MS);
}

void k_timer_start(uint8_t id, uint16_t ms)
{
	EXPECT(id == TMR_BL_SYNC && ms < 1000u, "timer %u for %u ms", id, ms);
	timer = ms + 1;
}

void k_timer_stop(uint8_t id)
{
	(void)id;
	timer = -1;
}

bool svc_panel_bl_lit(void)
{
	return lit;
}

uint16_t info_refresh_x100(uint32_t khz, uint16_t h, uint16_t v)
{
	now += 1.2 * MS; /* its divisions on the target */
	(void)khz;
	(void)h;
	(void)v;
	return rate;
}

void bl_pwm_period(uint16_t counts, bool on)
{
	EXPECT(on == lit, "%s", "the lit state is handed on");
	sets++;
	/* the rising edge before now stays */
	rise += floor((now - rise) / period) * period;
	period = counts != 0u ? counts : 4026.0;
}

void bl_pwm_starts_clear(void)
{
	clears++;
}

uint16_t bl_pwm_count(void)
{
	return ++counted;
}

uint16_t bl_pwm_phase(uint16_t at)
{
	(void)at;
	return (uint16_t)fmod(fmod(now + jitter - rise, period) + period, period);
}

uint16_t scaler_den_stop_time(uint8_t ms)
{
	double next = ceil(now / frame) * frame;

	if (!edges || next - now > ms * MS) {
		now += ms * MS;
		return SCALER_EDGE_NONE;
	}
	now = next;
	jitter = -jitter;
	return gap;
}

/* one timer event; false when none is set */
static bool event(void)
{
	if (timer < 0)
		return false;
	/* a soft timer fires at a tick */
	now = (floor(now / MS) + timer) * MS;
	timer = -1;
	svc_bl_sync_tick();
	return true;
}

/* the display at @hz, the input says @x100; the PWM free with its phase @ph of a period */
static void setup(double hz, unsigned int x100, double ph)
{
	memset(&svc_bl_sync_log, 0, sizeof(svc_bl_sync_log));
	frame = (double)BL_PWM_CYCLE_HZ / hz;
	rate = (uint16_t)x100;
	period = 4026.0;
	now = 0.0;
	rise = -ph * period;
	lit = true;
	edges = true;
	svc_in.known = true;
	timer = -1;
	jitter = 0.0;
	sets = 0u;
	gap = 60u;
}

/* distance of the last phase from the target the nearer way round, counts */
static double off_target(void)
{
	double base = svc_bl_sync_log.base;
	double d = fabs((double)svc_bl_sync_log.ph[(svc_bl_sync_log.n - 1u) & 63u] - base * 3 / 4);

	return fmin(d, base - d);
}

static void test_lock(void)
{
	/* the true rate beside the one the input's timing gives: up to 100 ppm and the rounding */
	static const struct {
		double hz;
		unsigned int x100, per;
	} m[] = { { 60.0, 6000u, 30u },   { 59.94, 5994u, 30u },   { 60.006, 6000u, 30u },
		  { 29.998, 3000u, 61u }, { 30.0035, 3000u, 61u }, { 50.004, 5000u, 36u },
		  { 23.976, 2398u, 76u }, { 74.973, 7497u, 24u },  { 119.99, 12000u, 15u },
		  { 195.0, 19500u, 9u },  { 245.0, 24500u, 7u } };
	unsigned int i, k, s;
	double worst, mean;

	for (i = 0u; i < ARRAY_SIZE(m); i++)
		for (k = 0u; k < 8u; k++) {
			setup(m[i].hz, m[i].x100, k / 8.0);
			jitter = 150.0; /* 20 us */
			svc_bl_sync(DBG_BL_SYNC_LOCK);
			for (s = 0u; s < 100u; s++)
				(void)event();
			EXPECT(svc_bl_sync_log.per == m[i].per, "%.2f Hz: %u periods a frame",
			       m[i].hz, svc_bl_sync_log.per);
			EXPECT(fabs(period * m[i].per / frame - 1.0) < 0.002,
			       "%.2f Hz: period %.0f", m[i].hz, period);
			worst = 0.0;
			mean = 0.0;
			for (s = 0u; s < 400u; s++) {
				(void)event();
				worst = fmax(worst, off_target());
				mean += period / 400.0;
			}
			/* 1/8 of a period: the 20 us of the edges, twice, and one step's way */
			EXPECT(worst < 4026.0 / 8.0, "%.3f Hz start %u/8: %.0f counts off", m[i].hz,
			       k, worst);
			EXPECT(fabs(mean * m[i].per / frame - 1.0) < 0.00002,
			       "%.3f Hz: mean period %.3f of %.3f", m[i].hz, mean,
			       frame / m[i].per);
			EXPECT(svc_bl_sync_log.missed <= 20u, "%.3f Hz: %u missed", m[i].hz,
			       svc_bl_sync_log.missed);
		}
}

/* the first step of the lock: half of the way to the target, the nearer way round */
static void test_way(void)
{
	/* 60 Hz: base 4060, target 3045, 180 periods to the next sample */
	static const struct {
		uint16_t ph;
		int way;
	} m[] = { { 3045u, 0 }, { 4000u, 3 }, { 0u, 3 }, { 900u, 5 }, { 1100u, -5 } };
	unsigned int i;

	for (i = 0u; i < ARRAY_SIZE(m); i++) {
		setup(60.0, 6000u, 0.0);
		svc_bl_sync(DBG_BL_SYNC_LOCK);
		(void)rate_set();
		ph_new = m[i].ph;
		lock();
		EXPECT((int)(svc_bl_sync_log.period - svc_bl_sync_log.base) == m[i].way,
		       "phase %u: period %u", m[i].ph, svc_bl_sync_log.period);
	}
}

/* the estimate alone must find a frame time 400 ppm off the input's rate, and a restart forget it
 */
static void test_estimate(void)
{
	unsigned int s;

	setup(60.024, 6000u, 0.0);
	svc_bl_sync(DBG_BL_SYNC_LOCK);
	for (s = 0u; s < 80u; s++)
		(void)event();
	EXPECT(fabs(svc_bl_sync_log.base + svc_bl_sync_log.est / 256.0 - frame / 30.0) < 0.3,
	       "estimate %u + %d / 256", svc_bl_sync_log.base, svc_bl_sync_log.est);
	svc_bl_sync_log.est = 2000;
	svc_bl_sync(DBG_BL_SYNC_LOCK);
	(void)event();
	EXPECT(svc_bl_sync_log.est < 256 && svc_bl_sync_log.est >= 0, "%s",
	       "a new start takes the input's rate");
}

static void test_measure(void)
{
	unsigned int s;
	double lo = 1e9, hi = 0.0;

	setup(60.0, 6000u, 0.3);
	svc_bl_sync(DBG_BL_SYNC_MEASURE);
	for (s = 0u; s < 60u; s++) {
		(void)event();
		if (svc_bl_sync_log.n != 0u) {
			lo = fmin(lo, svc_bl_sync_log.ph[(svc_bl_sync_log.n - 1u) & 63u]);
			hi = fmax(hi, svc_bl_sync_log.ph[(svc_bl_sync_log.n - 1u) & 63u]);
		}
	}
	EXPECT(sets == 0u && period == 4026.0, "%s", "measuring leaves the PWM free");
	EXPECT(hi - lo > 1000.0, "the free phase moves: %.0f", hi - lo);
	EXPECT(svc_bl_sync_log.n > 40u, "%u samples", svc_bl_sync_log.n);
	EXPECT(counted > 40u && svc_bl_sync_log.count == counted, "%s",
	       "the periods at the newest wait");
	clears = 0u;
	svc_bl_sync(DBG_BL_SYNC_MEASURE);
	EXPECT(clears == 1u, "%s", "a command clears the record of late starts");
}

/* an edge known badly is counted and not used */
static void test_coarse(void)
{
	unsigned int s;

	setup(60.0, 6000u, 0.3);
	gap = GAP_MAX + 1u;
	svc_bl_sync(DBG_BL_SYNC_LOCK);
	for (s = 0u; s < 20u; s++)
		(void)event();
	EXPECT(svc_bl_sync_log.n == 0u && sets == 0u && svc_bl_sync_log.coarse > 15u,
	       "%u samples, %u coarse", svc_bl_sync_log.n, svc_bl_sync_log.coarse);
	gap = GAP_MAX;
	(void)event();
	EXPECT(svc_bl_sync_log.n == 1u && sets == 1u, "%s", "the limit itself is a sample");
}

/* half a period off at the longest period: the step keeps its sign */
static void test_step_range(void)
{
	setup(245.0, 24500u, 0.0);
	svc_bl_sync(DBG_BL_SYNC_LOCK);
	(void)rate_set();
	EXPECT(svc_bl_sync_log.base > 4200u, "base %u", svc_bl_sync_log.base);
	ph_new = (uint16_t)(svc_bl_sync_log.base / 4u + 2u);
	lock();
	EXPECT(svc_bl_sync_log.period < svc_bl_sync_log.base, "period %u of %u",
	       svc_bl_sync_log.period, svc_bl_sync_log.base);
	rate = 65100u;
	EXPECT(rate_set() == 0u && svc_bl_sync_log.period == 0u, "%s", "no such rate");
}

/*
 * single waits that end before the edge, however many: the next window has the edge, no pause (the
 * phase would run off in it)
 */
static void test_single_misses(void)
{
	unsigned int s;
	int way = 0;

	setup(30.0, 3000u, 0.5);
	svc_bl_sync(DBG_BL_SYNC_LOCK);
	for (s = 0u; s < 60u; s++)
		(void)event();
	s = svc_bl_sync_log.missed;
	while ((uint8_t)(svc_bl_sync_log.missed - s) < 2u * SEARCH_WAITS) {
		/* this wait sees nothing, then the search finds the next edge */
		edges = false;
		EXPECT(event(), "%s", "searches on");
		way += timer > 100 ? 1 : 0;
		edges = true;
		do {
			EXPECT(event(), "%s", "searches on");
		} while (timer <= 1);
		EXPECT(off_target() < 4026.0 / 8.0, "%u missed: %.0f counts off",
		       svc_bl_sync_log.missed, off_target());
	}
	EXPECT(way == 0, "%d pauses", way);
}

static void test_changes(void)
{
	unsigned int s;
	int way;

	setup(60.0, 6000u, 0.5);
	svc_bl_sync(DBG_BL_SYNC_LOCK);
	for (s = 0u; s < 60u; s++)
		(void)event();
	EXPECT(svc_bl_sync_log.period != 0u, "%s", "locked");
	/* another rate: free, then locked to it */
	frame = (double)BL_PWM_CYCLE_HZ / 50.0;
	rate = 5000u;
	for (s = 0u; s < 100u; s++)
		(void)event();
	EXPECT(svc_bl_sync_log.per == 36u && off_target() < 300.0, "%s", "the new rate");
	/* the picture goes: the free PWM, and it looks on */
	svc_in.known = false;
	EXPECT(event() && svc_bl_sync_log.period == 0u && period == 4026.0, "%s", "no picture");
	EXPECT(timer > 0, "%s", "looks again");
	svc_in.known = true;
	for (s = 0u; s < 100u; s++)
		(void)event();
	EXPECT(svc_bl_sync_log.period != 0u && off_target() < 300.0, "%s", "locked again");
	/* no frames: the search goes on, the period stays */
	edges = false;
	way = 0;
	for (s = 0u; s < 32u; s++) {
		EXPECT(event(), "%s", "searches on");
		way += timer > 100 ? 1 : 0;
	}
	EXPECT(svc_bl_sync_log.missed >= 32u && way == 2, "%d pauses", way);
	/* backlight off: no wait for an edge */
	lit = false;
	s = svc_bl_sync_log.missed;
	(void)event();
	EXPECT(svc_bl_sync_log.missed == s && timer > 0, "%s", "off: idle");
	EXPECT(svc_bl_sync_log.period == 0u && period == 4026.0, "%s", "off: free again");
	lit = true;
	edges = true;
	svc_bl_sync(DBG_BL_SYNC_OFF);
	EXPECT(timer < 0 && period == 4026.0, "%s", "off: free, no timer");
	svc_bl_sync_tick();
	EXPECT(timer < 0, "%s", "a late event after off does nothing");
}

int main(void)
{
	test_lock();
	test_way();
	test_estimate();
	test_measure();
	test_coarse();
	test_step_range();
	test_single_misses();
	test_changes();
	return expect_summary("test_svc_bl_sync");
}
