// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DEBUG: the backlight PWM against the display frames (C5 4D, spec/backlight.md "Frame lock",
 * rule BLD.SYNC). About every 100 ms one display enable stop is timed on the time base of the PWM
 * and its place in the PWM period, the phase, is logged: BL_SYNC_MEASURE leaves the PWM free,
 * BL_SYNC_LOCK sets the period so that a whole number of periods fits one frame and the phase
 * stays at SYNC_TARGET. The bench compares the two logs. DEBUG images with the PWM, not DP.
 * Code bank 6.
 */
#include "hal/bl_pwm.h"
#include "ip/scaler/scaler.h"
#include "kernel/dbg_cmd.h"
#include "kernel/k.h"
#include "lib/info_calc.h"
#include "svc/svc.h"

#if SILMA_BL_SYNC

/* one sample in about this time, as frames a sample: rate in 1/100 Hz / this, rounded */
#define RATE_PER_FRAME 1000u
/* (unit conversion): the rates are in 1/100 Hz */
#define RATE_X100 100u
#define RATE_MIN  1000u  /* 10 Hz: below it there is no picture to lock to */
#define RATE_MAX  30000u /* 300 Hz: 6 periods a frame, beyond any input of the board */
/* (unit conversion): the frame time in 1/32 ms, as svc_osd's frame edges */
#define T_SHIFT       5u
#define T_X100_PER_S  ((1000UL << T_SHIFT) * RATE_X100)
#define EDGE_GUARD_MS 2u   /* as svc_osd: the wait begins this long before the edge */
#define EDGE_WAIT_MS  4u   /* as svc_osd: the longest wait, under the 5 ms of a handler */
#define IDLE_MS       200u /* no picture or no PWM: look again */
/*
 * after 16 waits in a row without an edge (about 100 ms) the others get IDLE_MS; a power of
 * two
 */
#define SEARCH_WAITS 16u
/* an edge known worse than this is no sample: it may be half of it, 25 us, off */
#define GAP_MAX BL_PWM_US(50u)
/* the estimate of the frame time takes 1 / 8 of a new sample, the phase error halves */
#define EST_SHIFT 3u
#define FRAC      8u /* the estimate is in 1/256 counts of the period */
#define HALF      (1 << (FRAC - 1u))
/* the phase held: the edge at 3/4 of the PWM period, off the edges at most duties */
#define SYNC_TARGET(period) ((uint16_t)((period) - (period) / 4u))
#define ROUND               2u /* (rounding): half of a divisor is added before it divides */
#define HALF_WAY            2u /* the nearer way round a period is at most half of it */
/* the phase error halves from one sample to the next */
#define ERR_PART 2
/* (16-bit math): the 256 of FRAC as a factor of the dividend and a shift of the divisor */
#define FRAC_MUL 16
#define FRAC_SHR 4u
STATIC_ASSERT(FRAC_MUL * (1 << FRAC_SHR) == 1 << FRAC, "the two parts make 1/256 counts");

#define LOG_SIZE 64u /* 64 samples, 6.4 s; a power of two */

/* the log for the bench (RAM peek): not static, so the link map has its address */
struct bl_sync_log {
	uint8_t mode;          /* DBG_BL_SYNC_* */
	uint8_t frames;        /* frames from one sample to the next */
	uint8_t per;           /* PWM periods in a frame while locked */
	uint8_t n;             /* samples taken, wraps: the next one goes to ph[n & 63] */
	uint8_t missed;        /* waits without an edge */
	uint8_t coarse;        /* edges known worse than GAP_MAX */
	uint8_t gap;           /* newest sample: the two polls around the edge, counts */
	uint16_t rate;         /* refresh rate of the input in 1/100 Hz, 0 = no picture */
	uint16_t fper;         /* display frame in 1/32 ms */
	uint16_t base;         /* whole counts of the locked period at the nominal rate */
	uint16_t period;       /* counts of the period set, 0 = free-running */
	int16_t est;           /* the period that fits the frames, less base, 1/256 counts */
	uint16_t ms;           /* k_now16() at the end of the newest wait */
	uint16_t count;        /* periods of the PWM then: the mean frequency from two reads */
	uint16_t ph[LOG_SIZE]; /* phases: counts from the rising edge of the light to the frame edge
				*/
};

struct bl_sync_log XDATA svc_bl_sync_log;

#define L svc_bl_sync_log

/* module scratch: the compiler would keep it in IRAM, which is full */
static uint16_t XDATA ph_new;
static int16_t XDATA err;
static int16_t XDATA want;
static uint32_t XDATA big;
static uint32_t XDATA div;
/* waits without an edge since the last one seen: one late wait while locked is no search */
static uint8_t XDATA search;

/* the free-running PWM again */
static void free_run(void)
{
	if (L.period == 0u)
		return;
	L.period = 0u;
	bl_pwm_period(0u, svc_panel_bl_lit());
}

/* small steps on XDATA: one 32-bit expression would leave its temporaries in IRAM */
static void base_set(void)
{
	/* period = counts a second / (rate x periods a frame), whole and 1/256 counts */
	div = L.rate;
	div *= L.per;
	big = BL_PWM_CYCLE_HZ * RATE_X100;
	big /= div;
	L.base = (uint16_t)big;
	big *= div;
	big = BL_PWM_CYCLE_HZ * RATE_X100 - big;
	big <<= FRAC;
	big /= div;
	L.est = (int16_t)big;
}

/* frames a sample, the frame time and the periods a frame of the rate L.rate */
static void frames_set(void)
{
	L.frames = (uint8_t)((L.rate + RATE_PER_FRAME / ROUND) / RATE_PER_FRAME);
	big = T_X100_PER_S;
	big += L.rate / ROUND;
	big /= L.rate;
	L.fper = (uint16_t)big;
	big = (uint32_t)BL_PWM_FREQ_HZ * RATE_X100;
	big += L.rate / ROUND;
	big /= L.rate;
	L.per = (uint8_t)big;
}

/* follow the input's refresh rate, nonzero when there is one */
static uint8_t rate_set(void)
{
	uint16_t r = 0u;

	if (svc_in.known)
		r = info_refresh_x100(svc_in.t.pixel_khz, svc_in.t.h_total, svc_in.t.v_total);
	if (r < RATE_MIN || r > RATE_MAX)
		r = 0u;
	if (r == L.rate)
		return r != 0u ? 1u : 0u;
	free_run();
	L.rate = r;
	if (r == 0u)
		return 0u;
	frames_set();
	base_set();
	return 1u;
}

/* @d counts over one sample time, as 1/256 counts of one period */
static int16_t per_period(int16_t d)
{
	/* d is at most a quarter of a period (1100 counts): x 16 fits 16 bits */
	return (int16_t)((int16_t)(d * FRAC_MUL) /
			 (int16_t)(((uint16_t)L.frames * L.per) >> FRAC_SHR));
}

/*
 * the period until the next sample: the mean of the periods set so far, which is the one that fits
 * the frames, and half of the phase error
 */
static void lock(void)
{
	if (L.period != 0u) {
		want = (int16_t)((int16_t)(L.period - L.base) * (1 << FRAC));
		L.est += (int16_t)(want - L.est) / (1 << EST_SHIFT);
	}
	err = (int16_t)(ph_new - SYNC_TARGET(L.base));
	/* the target is past the middle of the period: only an early edge can be nearer round it */
	if (err < -(int16_t)(L.base / HALF_WAY))
		err += (int16_t)L.base;
	want = (int16_t)(L.est + per_period(err / ERR_PART) + HALF);
	want = (int16_t)(L.base + (want >> FRAC));
	if ((uint16_t)want == L.period)
		return;
	L.period = (uint16_t)want;
	bl_pwm_period(L.period, svc_panel_bl_lit());
}

/* one edge: its phase into the log */
static void sample(uint16_t gap)
{
	if (gap > GAP_MAX) {
		L.coarse++;
		return;
	}
	L.gap = gap > UINT8_MAX ? UINT8_MAX : (uint8_t)gap;
	ph_new = bl_pwm_phase(scaler_edge_at);
	if (ph_new == BL_PWM_QUIET_ALL)
		return;
	if (L.mode == DBG_BL_SYNC_LOCK)
		lock();
	L.ph[L.n & (LOG_SIZE - 1u)] = ph_new;
	L.n++;
}

/* no picture or no PWM: look again */
static void idle(void)
{
	k_timer_start(TMR_BL_SYNC, IDLE_MS);
}

void svc_bl_sync_tick(void) BANKED
{
	uint16_t gap;
	uint16_t ms;

	if (L.mode == DBG_BL_SYNC_OFF)
		return;
	if (!svc_panel_bl_lit()) {
		free_run();
		L.rate = 0u; /* a new start when the light is back */
		idle();
		return;
	}
	if (L.rate == 0u && rate_set() == 0u) {
		idle();
		return;
	}
	/*
	 * the wait first: the rate below takes over a millisecond, and a wait after it begins too
	 * late for the edge
	 */
	gap = scaler_den_stop_time(EDGE_WAIT_MS);
	L.ms = k_now16();
	L.count = bl_pwm_count();
	if (gap != SCALER_EDGE_NONE) {
		search = 0u;
		sample(gap);
	}
	if (rate_set() == 0u) {
		idle();
		return;
	}
	if (gap == SCALER_EDGE_NONE) {
		L.missed++;
		search++;
		/* search: the next window, with a pause for the others now and then */
		k_timer_start(TMR_BL_SYNC, (search & (SEARCH_WAITS - 1u)) != 0u ? 0u : IDLE_MS);
		return;
	}
	ms = (uint16_t)(L.fper * L.frames) >> T_SHIFT;
	ms -= (uint16_t)(k_now16() - L.ms);
	k_timer_start(TMR_BL_SYNC, (uint16_t)(ms - EDGE_GUARD_MS));
}

void svc_bl_sync(uint8_t mode) BANKED
{
	free_run();
	L.mode = mode;
	L.rate = 0u; /* the estimate from the start */
	L.n = 0u;
	L.missed = 0u;
	L.coarse = 0u;
	search = 0u;
	bl_pwm_starts_clear();
	if (mode == DBG_BL_SYNC_OFF)
		k_timer_stop(TMR_BL_SYNC);
	else
		k_timer_start(TMR_BL_SYNC, 0u);
}
#endif
