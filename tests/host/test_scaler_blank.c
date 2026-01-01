// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the search for the vertical blank of a picture change (ip/scaler/scaler.c
 * scaler_blank_enter() / scaler_blank_show(), design:colour "Frame-synced writes") on a model of
 * time: every register access and timer read takes a while, the input stop and the display stop
 * set their flags once a frame, and one run of the backlight PWM handler falls anywhere around
 * them. Whatever the phase, the writes must start after the display stop and soon after it.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint8_t th2(void);
static uint8_t tl2(void);
#define TH2 (th2())
#define TL2 (tl2())
/* the SFR bits (chip_sfr.h declares them for SDCC only) */
static unsigned char EX1 = 1;
static unsigned char ET1 = 1;
static unsigned char TR1 = 1;
/* kernel/kirq.h wants the SFR bit as a type the host has not */
#define SILMA_KERNEL_KIRQ_H
static void k_int1_off(void)
{
	EX1 = 0;
}

static void k_int1_on(void)
{
	EX1 = 1;
}

static volatile uint8_t *model(uint16_t a);
#define REG8(a) (*model((uint16_t)(a)))

#include "ip/scaler/scaler.c"
#include "tests/host/expect.h"

/* times in nanoseconds; figures of the emulator and of spec/video/disp_plan.tsv */
#define NS_US       1000L
#define ACCESS_NS   600L          /* one register access with the code around it */
#define TIMER_NS    300L          /* one timer byte */
#define HANDLER_NS  (33L * NS_US) /* a run of the PWM handler */
#define FRAME_60_NS 16667000L
#define LAG_60_NS   (27L * NS_US) /* input stop to display stop: 2.5 lines */
#define LAG_30_NS   (53L * NS_US)
/* the first input stop, away from a reload of Timer2: a gap over one never counts as fresh */
#define FIRST_NS (3400L * NS_US)
#define MARK     0x01u /* a bit no flag uses: gone from the cell = the code wrote it */

/* what else scaler.c links with; the functions under test use none of it */
union work_arena work_arena;
const struct panel_profile panel;
const uint8_t scaler_coef_table[SCALER_COEF_TABLE_BYTES];
uint16_t k_pass_tick;

uint8_t disp_sync_bob(uint16_t lines, uint16_t rest, uint16_t ih_total, struct sync_bob XDATA *out)
{
	(void)lines;
	(void)rest;
	(void)ih_total;
	(void)out;
	return E_ARG;
}

void long_div_far(void)
{
}

static long now;
static long handler_at;
static long lag;
static long input_clear, shown_clear; /* when each flag was cleared last */
static uint16_t last;                 /* the register of the last access */
static uint8_t cell;

static void pass(long ns)
{
	/* masked: the edge waits, its run comes after the writes */
	if (ET1 != 0u && now < handler_at && now + ns >= handler_at)
		now += HANDLER_NS;
	now += ns;
}

/* a stop with offset @ofs came after @since */
static bool came(long since, long ofs)
{
	long t = FIRST_NS + ofs;

	while (t <= since)
		t += FRAME_60_NS;
	return t <= now;
}

/* the newest stop with offset @ofs */
static long newest(long ofs)
{
	long t = FIRST_NS + ofs;

	while (t + FRAME_60_NS <= now)
		t += FRAME_60_NS;
	return t;
}

static volatile uint8_t *model(uint16_t a)
{
	static uint8_t other;

	/* the last access was a write: a one clears its flag */
	if ((cell & MARK) == 0u) {
		if (last == SYS_STATUS1_REG && (cell & SYS_STATUS1_IENA_STOP_MASK) != 0u)
			input_clear = now;
		if (last == SYS_IRQ_CTRL1_REG && (cell & SYS_IRQ_CTRL1_TOTAL_STOP_IRQ_MASK) != 0u)
			shown_clear = now;
	}
	pass(ACCESS_NS);
	last = a;
	cell = MARK;
	if (a == SYS_STATUS1_REG)
		cell |= came(input_clear, 0L) ? SYS_STATUS1_IENA_STOP_MASK : 0u;
	else if (a == SYS_IRQ_CTRL1_REG)
		cell |= came(shown_clear, lag) ? SYS_IRQ_CTRL1_TOTAL_STOP_IRQ_MASK : 0u;
	else
		return &other;
	return &cell;
}

/* Timer2: machine cycles of 12 clocks from the reload value up, once a tick */
static uint16_t timer2(void)
{
	long counts = (long)((long long)now * CHIP_MCU_RUN_KHZ / T2_CLKS_PER_CYCLE / 1000000);

	pass(TIMER_NS);
	return (uint16_t)(T2_RELOAD_RUN + counts % T2_PERIOD(T2_RELOAD_RUN));
}

static uint8_t th2(void)
{
	return HI8(timer2());
}

static uint8_t tl2(void)
{
	return LO8(timer2());
}

uint16_t k_now16(void)
{
	return (uint16_t)(now / 1000000L);
}

/* a search as svc/svc_disp_pic.c runs it, a pass at a time: the time from the display stop to the
 * return of scaler_blank_show(), negative before it; -FRAME_60_NS when no pass found a stop
 */
static long search(long from, long handler, long the_lag)
{
	unsigned int n;

	now = from;
	handler_at = handler;
	lag = the_lag;
	input_clear = from - 5L * NS_US; /* flags of an older frame may be set */
	shown_clear = 0L;
	last = 0u;
	cell = MARK;
	for (n = 0u; n < 16u; n++) {
		k_pass_tick = k_now16();
		if (scaler_blank_enter(4u)) {
			long stop = newest(0L);

			EXPECT(EX1 == 0u && ET1 == 0u,
			       "INT1 and the PWM edges masked in the blank");
			scaler_blank_show();
			EXPECT(EX1 == 0u && ET1 == 0u, "both masked for the writes");
			scaler_blank_leave();
			EXPECT(EX1 == 1u && ET1 == 1u, "both interrupts on again");
			return now - (stop + the_lag);
		}
		EXPECT(EX1 == 1u && ET1 == 1u, "no stop: both interrupts on");
	}
	return -FRAME_60_NS;
}

static void sweep(long the_lag)
{
	long h, from, t;
	long lo = FRAME_60_NS;
	long hi = -FRAME_60_NS;

	/* the handler around the stops, the search started from before them to between them */
	for (h = -50L * NS_US; h <= 90L * NS_US; h += 700L) {
		for (from = -300L * NS_US; from <= 60L * NS_US; from += 29300L) {
			t = search(FIRST_NS + from, FIRST_NS + h, the_lag);
			lo = t < lo ? t : lo;
			hi = t > hi ? t : hi;
		}
	}
	EXPECT(lo >= 0L, "lag %ld ns: the writes start %ld ns after the display stop", the_lag, lo);
	/* a stop under a handler is not taken; else the poll that sees it and the return */
	EXPECT(hi <= 12L * NS_US,
	       "lag %ld ns: the writes start up to %ld ns after the display stop", the_lag, hi);
}

int main(void)
{
	sweep(LAG_60_NS);
	sweep(LAG_30_NS);
	return expect_summary("test_scaler_blank");
}
