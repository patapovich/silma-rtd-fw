// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Clock service: DEBUG cold-boot hold-off, internal oscillator trim (spec/seq/iosc_trim.tsv)
 * and the switch to the RUN clock profile (spec/seq/clock_run.tsv). A step machine on the
 * service's soft timer: every wait and poll is a timer event of at least 1 ms, never a busy wait
 * (coding rule 10). Poll timeouts: 10 ms (10 polls of >= 1 ms), then the documented fallback. M1a
 * (spec/edp/README.md, order): between phase 07 and phase 08 the panel service powers display group
 * A up on the crystal clock (the group-A power-up, with its one retry); phase 08 starts when the
 * panel service posts its final result (EV_GA_DONE), and the panel service gets the result of phase
 * 08 (EV_RUNCLK) for the system clock sequence (spec/seq/sysclk_txoff.tsv).
 */
#include "hal/clk.h"
#include "hal/delay.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "svc/svc.h"

#define HOLDOFF_MS     2000u /* recovery rule R5 */
#define POLL_MS        1u
#define TRIM_POLLS_MAX 10u /* 10 ms timeout */
/* >= 2 ms oscillator start (spec/seq/iosc_trim.tsv step 4) */
#define OSC_START_MS 2u

/* step numbers of the clock service step machine */
#define C_IDLE        0u
#define C_HOLDOFF     1u
#define C_OSC_START   2u
#define C_AUTO_POLL   3u
#define C_REFINE_POLL 4u
#define C_PLL_UP      5u
#define C_PLL_SETTLE  6u
#define C_DONE        7u
#define C_GA_WAIT     8u /* the group-A power-up runs in the panel service */

static uint8_t XDATA step;
static uint8_t XDATA holdoff;
static uint8_t XDATA polls;

void svc_clk_set_holdoff(uint8_t on)
{
	holdoff = on;
}

static void wait_ms(uint8_t next, uint16_t ms)
{
	step = next;
	k_timer_start(TMR_CLK, ms);
}

/* one timer event (>= 1 ms): the shortest wait and the poll period */
static void wait_tick(uint8_t next)
{
	wait_ms(next, POLL_MS);
}

/* a new poll series of at most TRIM_POLLS_MAX ticks */
static void poll_series(uint8_t next)
{
	polls = 0u;
	wait_tick(next);
}

static void finish(void)
{
	step = C_DONE;
	k_set_mode(MODE_RUN);
	k_post(SVC_LED, EV_RUN);
	k_post(SVC_BOOT, EV_RUN);
	k_post(SVC_PANEL, EV_RUNCLK); /* the panel service needs the RUN clock (k_get_clock) */
	k_post(SVC_KEYS, EV_START);   /* key reading from RUN on (spec/keys/README.md) */
}

/*
 * end of phase 07: display group A first (M1a group-A power-up on the crystal clock), phase 08
 * after its final result
 */
static void ga_begin(void)
{
	step = C_GA_WAIT;
	k_post(SVC_PANEL, EV_START);
}

/* ---- phase 08 */
static void pll_settled(void)
{
	/* abnormal: stay on the crystal */
	/* cppcheck-suppress knownConditionTrueFalse ; false without SILMA_CLK_RUN */
	if (!clk_pll_run()) { /* normal: the MCU runs from the M2PLL now */
		st_set_error(ERR_M2PLL);
		finish();
		return;
	}
	k_set_clock(CLK_PROFILE_RUN);
	st_put16(ST_RELOAD, T2_RELOAD_RUN);
	hal_delay_cal(T2_PERIOD(T2_RELOAD_RUN));
	finish();
}

/* ---- phase 07 */
static void iosc_begin(void)
{
	clk_iosc_on();
	wait_ms(C_OSC_START, OSC_START_MS); /* >= 2 ms */
}

static void iosc_finish(void)
{
	uint16_t count;

	st_blk[ST_IOSC_CODE] = clk_iosc_finish();
	count = clk_iosc_count;
	if (count == 0u) {
		/* no plausible refinement measurement: the auto-trim code stays */
		st_set_error(ERR_IOSC);
	}
	st_put16(ST_IOSC_COUNT, count);
	ga_begin();
}

/* one poll of the hardware trim: refine when done, give up after TRIM_POLLS_MAX polls */
static void auto_poll(void)
{
	if (clk_iosc_trim_done()) {
		clk_iosc_refine_begin(); /* C-1..C+1 */
		poll_series(C_REFINE_POLL);
	} else if (++polls >= TRIM_POLLS_MAX) {
		/* timeout: keep the hardware result, no refinement */
		st_set_error(ERR_IOSC);
		ga_begin();
	} else {
		wait_tick(C_AUTO_POLL);
	}
}

void svc_clk_run(uint8_t ev)
{
	bool done;

	if (ev == EV_START) {
		if (holdoff) {
			k_set_mode(MODE_HOLDOFF);
			k_post(SVC_LED, EV_HOLDOFF);
			wait_ms(C_HOLDOFF, HOLDOFF_MS);
		} else {
			iosc_begin();
		}
		return;
	}
	if (ev == EV_GA_DONE) {
		if (step != C_GA_WAIT)
			return;
		/* phase 08 */
		if (clk_pll_start())         /* 2-7; false: crystal-only build */
			wait_tick(C_PLL_UP); /* >= 150 us */
		else
			finish();
		return;
	}
	if (ev != EV_TIMER)
		return;
	switch (step) {
	case C_HOLDOFF:
		k_set_mode(MODE_BOOT);
		k_post(SVC_LED, EV_START); /* LED state BOOT until RUN */
		iosc_begin();
		break;
	case C_OSC_START:
		clk_iosc_auto_start();
		poll_series(C_AUTO_POLL); /* poll */
		break;
	case C_AUTO_POLL:
		auto_poll();
		break;
	case C_REFINE_POLL:
		/* a finished or timed-out measurement is judged, the next one started */
		done = clk_iosc_trim_done();
		if (!done && ++polls < TRIM_POLLS_MAX)
			wait_tick(C_REFINE_POLL);
		else if (clk_iosc_refine_next(done))
			poll_series(C_REFINE_POLL);
		else
			iosc_finish();
		break;
	case C_PLL_UP:
		clk_pll_wd_pulse();
		wait_tick(C_PLL_SETTLE); /* >= 1 ms settle */
		break;
	case C_PLL_SETTLE:
		pll_settled();
		break;
	default:
		break;
	}
}
