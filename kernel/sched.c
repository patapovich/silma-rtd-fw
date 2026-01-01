// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Event kernel: soft timers, per-service event bits, dispatch, breadcrumbs, handler timing and the
 * main-loop check-in that lets the Timer2 handler kick the watchdog (spec/watchdog.md).
 */
#include "chip_sfr.h"
#include "hal/reg.h"
#include "hal/gpio.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "svc/svc.h"

/* timer owner and event, fixed at build time */
/* The #if inside these initializers would make clang-format put one value per line. */
/* clang-format off */
static const uint8_t CODE tmr_owner[TMR_COUNT] = {
	SVC_BOOT, SVC_BOOT, SVC_LED, SVC_CLK, SVC_DBG, SVC_STATUS, SVC_PANEL, SVC_PANEL, SVC_PANEL,
	SVC_HDMI, SVC_DISP, SVC_OSD, SVC_KEYS, SVC_OSD, SVC_SET, SVC_DDCCI
#if SILMA_LAB
	, SVC_PANEL
#endif
#if SILMA_BL_SYNC && !SILMA_LAB
	, SVC_DBG
#endif
#if SILMA_AUDIO_OUT
	, SVC_AUDIO
#endif
};

static const uint8_t CODE tmr_event[TMR_COUNT] = {
	EV_TIMER, EV_STABLE, EV_TIMER, EV_TIMER, EV_TIMER, EV_TIMER, EV_TIMER, EV_JOB, EV_MON,
	EV_TIMER, EV_TIMER, EV_TIMER, EV_TIMER, EV_OSD_FADE, EV_TIMER, EV_TIMER
#if SILMA_LAB
	, EV_CMD
#endif
#if SILMA_BL_SYNC && !SILMA_LAB
	, EV_BL_SYNC
#endif
#if SILMA_AUDIO_OUT
	, EV_TIMER
#endif
};

/* clang-format on */
/*
 * Bit of event @ev in the pending mask. (speed): a CODE table read (one MOVC pair)
 * instead of the variable 16-bit shift loop SDCC emits, in k_post(). The 16-bit mask needs no
 * critical section because only main-loop code posts and takes: an interrupt handler that
 * reached k_post() would make it a routine of main and of a handler, which the threads gate
 * fails as ISR-SHARED (tools/gates/threads.py; its call graph of every build is
 * build/<variant>/gates/threads.txt). Read in the asm listing of the SDCC 4.6.5 build
 * (docs/proofs/b-budget-size.md, section pending mask).
 */
#define EV_BIT(ev) ((uint16_t)(1u << (ev)))
static const uint16_t CODE bitmask[] = {
	EV_BIT(0u),  EV_BIT(1u),  EV_BIT(2u),  EV_BIT(3u),  EV_BIT(4u),  EV_BIT(5u),
	EV_BIT(6u),  EV_BIT(7u),  EV_BIT(8u),  EV_BIT(9u),  EV_BIT(10u), EV_BIT(11u),
	EV_BIT(12u), EV_BIT(13u), EV_BIT(14u), EV_BIT(15u),
};

STATIC_ASSERT(sizeof(bitmask) == EV_BITS * sizeof(uint16_t), "one table entry per event bit");

static uint16_t XDATA tmr_left[TMR_COUNT]; /* 0 = stopped */
uint16_t XDATA k_pending[SVC_COUNT];
STATIC_ASSERT(sizeof(k_pending) == K_PENDING_BYTES, "kernel/idle.s looks at every pending byte");
uint16_t XDATA k_pass_tick;
static uint16_t XDATA max_handler;
static uint16_t XDATA max_pass;
static uint8_t XDATA passes[4];
static uint8_t PDATA mode;
static uint8_t XDATA clock;

/* k_now16 and k_now32: kernel/tick.s (tick reads without masking Timer2, spec/watchdog.md) */

void st_put8(uint8_t off, uint8_t v)
{
	st_blk[off] = v;
}

void st_put16(uint8_t off, uint16_t v)
{
	st_blk[off] = HI8(v);
	st_blk[(uint8_t)(off + 1u)] = LO8(v);
}

void st_set_error(uint8_t bit)
{
	st_blk[ST_ERRORS] |= bit;
}

void k_set_mode(uint8_t m)
{
	mode = m;
	st_blk[ST_MODE] = m;
}

uint8_t k_get_mode(void)
{
	return mode;
}

void k_set_clock(uint8_t profile)
{
	clock = profile;
	st_blk[ST_CLOCK] = profile;
}

uint8_t k_get_clock(void)
{
	return clock;
}

void k_init(void)
{
	uint8_t i;

	for (i = 0u; i < TMR_COUNT; i++)
		tmr_left[i] = 0u;
	for (i = 0u; i < SVC_COUNT; i++)
		k_pending[i] = 0u;
	k_pass_tick = k_now16();
	max_handler = 0u;
	max_pass = 0u;
	for (i = 0u; i < 4u; i++)
		passes[i] = 0u;
	k_cur_svc = SVC_KERNEL;
	k_cur_ev = 0u;
	rec_bc_idx &= (uint8_t)(BC_ENTRIES - 1u);
}

void k_timer_start(uint8_t id, uint16_t ms)
{
	/*
	 * The time runs from this call, not from the pass start (k_pass_tick): the next
	 * timers_update() subtracts everything since k_pass_tick, so the time the pass has already
	 * used is added. (m1b/gamma 68c705c DEBUG cold boot,
	 * emu1 trace): the
	 * EV_IN_TIMING handler (plan, set-up, DPLL) ran ~65 ms and started the DISP_STREAM_MS
	 * (20 ms) answer wait at its end; the wait expired in the next pass before the panel had
	 * seen EV_DISP_STREAM, and the display held with E_STREAM for good although the panel was
	 * in PS_VIDEO (spec/seq/disp_stream_update.tsv step 16: the answer within DISP_STREAM_MS;
	 * contract of k_timer_start: at least @ms).
	 * +1: the first tick after the start may come at once.
	 */
	uint16_t used = (uint16_t)(k_now16() - k_pass_tick);

	if (ms > (uint16_t)(0xFFFEu - used))
		ms = (uint16_t)(0xFFFEu - used);
	tmr_left[id] = (uint16_t)(ms + used + 1u);
}

void k_timer_stop(uint8_t id)
{
	tmr_left[id] = 0u;
}

void k_post(uint8_t svc, uint8_t ev)
{
	k_pending[svc] |= bitmask[ev & (EV_BITS - 1u)];
}

static void timers_update(void)
{
	uint16_t now = k_now16();
	uint16_t dt = (uint16_t)(now - k_pass_tick);
	uint8_t i;
	uint16_t left;

	if (dt == 0u)
		return;
	k_pass_tick = now;
	for (i = 0u; i < TMR_COUNT; i++) {
		left = tmr_left[i];
		if (left != 0u) {
			if (left <= dt) {
				tmr_left[i] = 0u;
				k_post(tmr_owner[i], tmr_event[i]);
			} else {
				tmr_left[i] = (uint16_t)(left - dt);
			}
		}
	}
}

static void raw_events(void)
{
	uint8_t raw;

	__critical {
		raw = k_raw;
		k_raw = 0u;
	}
	/* the posts of debug commands exist in DEBUG builds, the sweep post in LAB builds */
	if (SILMA_DEBUG && (raw & K_RAW_DBG) != 0u)
		k_post(SVC_DBG, EV_DBG_CMD);
	if (SILMA_DEBUG && (raw & K_RAW_PNL) != 0u)
		k_post(SVC_PANEL, EV_CMD);
	if ((raw & K_RAW_A0) != 0u)
		k_post(SVC_PANEL, EV_A0);
	if ((raw & K_RAW_TMDS) != 0u)
		k_post(SVC_HDMI, EV_IRQ);
	if (SILMA_LAB && (raw & K_RAW_LAB1D) != 0u)
		k_post(SVC_HDMI, EV_LAB);
	if ((raw & K_RAW_MEAS) != 0u)
		k_post(SVC_HDMI, EV_MEAS);
}

uint8_t k_tmds_take(void)
{
	uint8_t p;

	__critical {
		p = k_tmds_irq;
		k_tmds_irq = 0u;
	}
	return p;
}

void k_int0_arm(void)
{
	EX0 = 1;
}

bool k_display_up(void)
{
	return k_ga_up != 0;
}

static void breadcrumb(uint16_t t, uint8_t svc, uint8_t ev)
{
	uint8_t i = (uint8_t)((rec_bc_idx & (uint8_t)(BC_ENTRIES - 1u)) << 2);

	rec_bc[i] = HI8(t);
	rec_bc[(uint8_t)(i + 1u)] = LO8(t);
	rec_bc[(uint8_t)(i + 2u)] = svc;
	rec_bc[(uint8_t)(i + 3u)] = ev;
	rec_bc_idx = (uint8_t)((rec_bc_idx + 1u) & (uint8_t)(BC_ENTRIES - 1u));
}

static void dispatch(uint8_t svc, uint8_t ev)
{
	switch (svc) {
	case SVC_BOOT:
		svc_boot_run(ev);
		break;
	case SVC_LED:
		svc_led_run(ev);
		break;
	case SVC_CLK:
		svc_clk_run(ev);
		break;
	case SVC_DBG:
		svc_dbg_run(ev);
		break;
	case SVC_STATUS:
		svc_status_run(ev);
		break;
	case SVC_PANEL:
		svc_panel_run(ev);
		break;
	case SVC_HDMI:
		svc_hdmi_run(ev);
		break;
	case SVC_DISP:
		svc_disp_run(ev);
		break;
	case SVC_OSD:
		svc_osd_run(ev);
		break;
	case SVC_KEYS:
		svc_keys_run(ev);
		break;
	case SVC_SET:
		svc_set_run(ev);
		break;
	case SVC_DDCCI:
		svc_ddcci_run(ev);
		break;
	case SVC_AUDIO:
		svc_audio_ev(ev);
		break;
	default:
		break;
	}
}

static void run_services(void)
{
	uint8_t svc;
	uint8_t ev;
	uint16_t pend;
	uint16_t start;
	uint16_t took;

	for (svc = 0u; svc < SVC_COUNT; svc++) {
		pend = k_pending[svc];
		if (pend == 0u)
			continue;
		/* one event per service per pass, lowest bit first */
		for (ev = 0u; ev < EV_BITS; ev++)
			if ((pend & bitmask[ev]) != 0u)
				break;
		/* cppcheck-suppress arrayIndexOutOfBounds ; pend != 0: loop broke before EV_BITS */
		k_pending[svc] &= (uint16_t)~bitmask[ev];
		start = k_now16();
		breadcrumb(start, svc, ev);
		k_cur_ev = ev;
		k_cur_svc = svc;
		dispatch(svc, ev);
		k_cur_svc = SVC_KERNEL;
		took = (uint16_t)(k_now16() - start);
		if (took > max_handler) {
			max_handler = took;
			st_put16(ST_MAX_HANDLER, took);
		}
	}
}

static void count_pass(void)
{
	if (++passes[3] == 0u) {
		if (++passes[2] == 0u) {
			if (++passes[1] == 0u)
				++passes[0];
		}
	}
	st_blk[ST_PASSES] = passes[0];
	st_blk[ST_PASSES + 1u] = passes[1];
	st_blk[ST_PASSES + 2u] = passes[2];
	st_blk[ST_PASSES + 3u] = passes[3];
	st_blk[ST_PINS] = gpio_pin_levels();
}

void k_run(void)
{
	uint16_t t0;
	uint16_t dt;
	uint8_t held_mode;

	for (;;) {
		t0 = k_now16();
		timers_update();
		raw_events();
		run_services();
		svc_dp_pass(); /* the DP receiver's poll (DP build only, svc/svc.h) */
		count_pass();
		k_checkin = 1;    /* the main loop is alive */
		if (k_dbg_hold) { /* 80 01: hold at the end of the pass, still checking in */
			held_mode = mode;
			k_set_mode(MODE_HELD);
			while (k_dbg_hold)
				k_checkin = 1;
			k_set_mode(held_mode);
			k_pass_tick = k_now16(); /* timers resume without a burst of expiries */
			t0 = k_pass_tick;
		}
		dt = (uint16_t)(k_now16() - t0);
		if (dt > max_pass) {
			max_pass = dt;
			st_put16(ST_MAX_PASS, dt);
		}
		svc_core_pass(); /* T8 idle soak of the core test images (svc/svc.h) */
		/*
		 * (design:idle): only in run mode, so a board in safe mode or in the debug
		 * hold-off runs the loop it always had; and only while no DP source is attached,
		 * because the pass itself answers the DP link training (svc/svc_dp.c)
		 */
		if (K_IDLE_IMAGE && mode == MODE_RUN && svc_dp_away != 0u)
			k_idle();
	}
}
