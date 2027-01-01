// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the event kernel (kernel/sched.c): whole passes of k_run() against a plain model
 * that looks at every timer and every event in every pass. The kernel walks its lists only when
 * something may be due (docs/event_path.md section 17), so the two must dispatch the same events
 * in the same passes. Starts and stops of timers and posts come at random, from outside the
 * dispatch and from inside it, with passes from 0 to 400 ms and the 16-bit tick wrapping.
 */
#define __bit uint8_t /* kernel/kshared.h */
#define __critical
#define __interrupt(n)
#define __naked
#define __at(a)
#include "port/compiler.h"
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include "tests/host/expect.h"

static uint8_t EX0;

/*
 * The kernel waits out the debug hold in a loop that calls nothing. Each look at the flag comes
 * here, so the hold ends on the test's own clock and never before the kernel waits in it.
 */
uint8_t slave[2]; /* the two bytes of the DDC/CI slave the kernel looks at */
#define REG8(a) (*((a) == DDC_DBG_STATUS_REG ? &slave[0] : &slave[1]))
#include "kernel/kshared.h"
static uint8_t hold_look(void);
#define k_dbg_hold hold_look()
#include "kernel/sched.c"
#undef k_dbg_hold

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define PASSES        60000ul
#define NEVER         (~0ull)
#define HOLD_LOOKS    5u /* the look of the kernel at which the hold ends */

static volatile unsigned long long tick_ms;        /* the tick, not wrapped */
static volatile unsigned long long due[TMR_COUNT]; /* model: NEVER = stopped */
static uint16_t model[SVC_COUNT];                  /* model: pending bits */
static uint8_t cursor;                             /* model: the next service of the pass */
static unsigned long dispatched, expired, idles, holds, releases, messages;
static jmp_buf pass_end;

/* what sched.c takes from the rest of the firmware */
volatile uint8_t k_tick[4], k_raw, k_tmds_irq, k_checkin, k_dbg_hold, k_ga_up;
volatile uint8_t st_blk[ST_SIZE];
volatile uint8_t rec_bc[4u * BC_ENTRIES], rec_bc_idx, k_cur_svc, k_cur_ev;

#if CORE_TEST_IMAGE
uint8_t core_test_soak;

void core_test_idle_pass(void)
{
}
#endif

uint16_t k_now16(void)
{
	return (uint16_t)tick_ms;
}

uint8_t gpio_pin_levels(void)
{
	return 0u;
}

static unsigned int rnd(unsigned int n)
{
	return (unsigned int)rand() % n;
}

static void start(uint8_t id, uint16_t ms)
{
	k_timer_start(id, ms);
	due[id] = tick_ms + ms + 1u;
}

static void stop(uint8_t id)
{
	k_timer_stop(id);
	due[id] = NEVER;
}

static void post(uint8_t svc, uint8_t ev)
{
	k_post(svc, ev);
	model[svc] |= (uint16_t)(1u << ev);
}

/* what a service or a handler does between two looks of the kernel */
static void some_calls(void)
{
	static const uint16_t times[] = {
		0u, 1u, 2u, 5u, 10u, 20u, 249u, 250u, 251u, 1000u, 60000u
	};

	if (rnd(3u) == 0u)
		start((uint8_t)rnd(TMR_COUNT), times[rnd(ARRAY_SIZE(times))]);
	if (rnd(12u) == 0u)
		stop((uint8_t)rnd(TMR_COUNT));
	if (rnd(6u) == 0u)
		post((uint8_t)rnd(SVC_COUNT), (uint8_t)rnd(EV_BITS));
}

static void model_timers(void)
{
	uint8_t i;

	for (i = 0u; i < TMR_COUNT; i++) {
		if (due[i] <= tick_ms) {
			due[i] = NEVER;
			model[tmr_owner[i]] |= (uint16_t)(1u << tmr_event[i]);
			expired++;
		}
	}
	cursor = 0u;
}

/* every dispatch comes here: it must be the lowest event of the next service that has one */
static void serve(uint8_t svc, uint8_t ev)
{
	uint8_t want = 0u;

	while (cursor < SVC_COUNT && model[cursor] == 0u)
		cursor++;
	EXPECT(cursor == svc, "service %u ran, the model wants %u at %llu ms", svc, cursor,
	       tick_ms);
	if (cursor != svc)
		exit(expect_summary("test_sched")); /* the two have parted: no use to go on */
	while ((model[svc] & (1u << want)) == 0u)
		want++;
	EXPECT(ev == want, "event %u of service %u ran, the model wants %u", ev, svc, want);
	model[svc] &= (uint16_t)~(1u << ev);
	cursor = (uint8_t)(svc + 1u);
	dispatched++;
	if (rnd(8u) == 0u)
		tick_ms += rnd(70u); /* a long handler */
	some_calls();
}

#define SERVICE(name, id)      \
	void name(uint8_t ev)  \
	{                      \
		serve(id, ev); \
	}
SERVICE(svc_boot_run, SVC_BOOT)
SERVICE(svc_led_run, SVC_LED)
SERVICE(svc_clk_run, SVC_CLK)
#if SILMA_DEBUG
SERVICE(svc_dbg_run, SVC_DBG)
#endif
SERVICE(svc_status_run, SVC_STATUS)
SERVICE(svc_panel_run, SVC_PANEL)
SERVICE(svc_hdmi_run, SVC_HDMI)
SERVICE(svc_disp_run, SVC_DISP)
SERVICE(svc_osd_run, SVC_OSD)
SERVICE(svc_keys_run, SVC_KEYS)
SERVICE(svc_set_run, SVC_SET)
SERVICE(svc_ddcci_run, SVC_DDCCI)
#if SILMA_AUDIO_OUT
SERVICE(svc_audio_ev, SVC_AUDIO)
#endif

/* the end of a pass: an event that waits must keep the core awake */
void k_idle(void)
{
	uint8_t i;
	bool waits = false;

	for (i = 0u; i < SVC_COUNT; i++)
		waits = waits || model[i] != 0u;
	EXPECT(!waits || k_posted != 0u, "an event waits and the core would sleep at %llu ms",
	       tick_ms);
	if (k_posted == 0u)
		idles++;
	longjmp(pass_end, 1);
}

/* the debug hold: the tick runs on; for the timers it and the time since the last walk do not count
 */
static void release(void)
{
	uint16_t gone = (uint16_t)(k_now16() - tmr_base);
	uint8_t i;

	EXPECT(k_get_mode() == MODE_HELD, "mode %u in the hold", k_get_mode());
	tick_ms += 5000u;
	for (i = 0u; i < TMR_COUNT; i++)
		if (due[i] != NEVER)
			due[i] += 5000u + gone;
	k_dbg_hold = 0u;
	releases++;
}

static uint8_t hold_look(void)
{
	static uint8_t looks;

	if (k_dbg_hold == 0u) {
		looks = 0u;
	} else if (++looks == HOLD_LOOKS) {
		looks = 0u;
		release();
	}
	return k_dbg_hold;
}

/* a transfer at the slave's address ended: news for SVC_DDCCI at 0x37, INT1's at 0x35 */
static void host_talks(void)
{
	bool ended = rnd(8u) == 0u;
	bool at_37 = rnd(2u) == 0u;

	slave[0] = (uint8_t)(rnd(256u) & (uint8_t)~DDC_DBG_STATUS_STOP_I_MASK);
	if (ended)
		slave[0] |= DDC_DBG_STATUS_STOP_I_MASK;
	slave[1] = at_37 ? DDC_DBG_ADDR_IIC_ADDR_DDCCI : DDC_DBG_ADDR_IIC_ADDR_DEBUG;
	if (ended && at_37) {
		model[SVC_DDCCI] |= (uint16_t)(1u << EV_HOST);
		messages++;
	}
}

static void pass(void)
{
	uint8_t i;

	model_timers();
	host_talks();
	if (setjmp(pass_end) == 0)
		k_run();
	/* each service that had an event has run once: what waits came in behind the cursor */
	for (i = cursor; i < SVC_COUNT; i++)
		EXPECT(model[i] == 0u, "service %u did not run at %llu ms", i, tick_ms);
}

/* k_pass_from(): now, or the start of the pass + the ms that are free when more went by */
static void pass_from(void)
{
	uint16_t n;

	k_pass_tick = k_now16();
	for (n = 0u; n < 300u; n++) { /* over the wrap of the low byte */
		EXPECT(k_pass_from(1u) == (uint8_t)k_now16(), "at the start, tick %u", k_now16());
		tick_ms++;
		EXPECT(k_pass_from(1u) == (uint8_t)k_now16(), "1 ms late, tick %u", k_now16());
		tick_ms++;
		EXPECT(k_pass_from(1u) == (uint8_t)(k_pass_tick + 1u), "2 ms late, tick %u",
		       k_now16());
		EXPECT(k_pass_from(2u) == (uint8_t)k_now16(), "2 ms free, tick %u", k_now16());
		tick_ms += 100u;
		EXPECT(k_pass_from(2u) == (uint8_t)(k_pass_tick + 2u), "102 ms late, tick %u",
		       k_now16());
		k_pass_tick = k_now16();
	}
}

int main(void)
{
	unsigned long n;
	uint8_t i;

	srand(180u);
	tick_ms = 65000u;
	for (i = 0u; i < TMR_COUNT; i++)
		due[i] = NEVER;
	k_init();
	k_set_mode(MODE_RUN);
	pass_from();
	for (n = 0u; n < PASSES; n++) {
		tick_ms += rnd(4u) != 0u ? rnd(3u) : rnd(400u);
		if (rnd(4u) == 0u)
			some_calls();
		if (rnd(50u) == 0u) {
			k_raw = K_RAW_TMDS;
			model[SVC_HDMI] |= (uint16_t)(1u << EV_IRQ);
		}
		if (n % 4000u == 7u) {
			k_dbg_hold = 1u;
			holds++;
		}
		pass();
		EXPECT(k_dbg_hold == 0u && k_get_mode() == MODE_RUN, "the hold outlived its pass");
	}
	EXPECT(releases == holds, "%lu holds, %lu ended in the kernel's wait", holds, releases);
	EXPECT(expired > 5000u && idles > 1000u && holds > 10u && messages > 1000u,
	       "the run tests too little");
	printf("%lu passes, %lu events, %lu timers, %lu idle ends, %lu holds\n", PASSES, dispatched,
	       expired, idles, holds);
	return expect_summary("test_sched");
}
