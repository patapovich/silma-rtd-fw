// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The first image for a new board (spec/first.md): start-up, 1 ms tick, watchdog with the crash
 * record, the EDID and the debug slave 0x35, on the crystal clock. It has the start-up code, the
 * handlers and the records of every other image and this small loop in place of the event kernel
 * and its services. It writes no pin outside the board's reset entry (board/<board>/crt0_pins.s),
 * no scaler page and no flash register: the programming slave 0x4A stays the way back.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/clk.h"
#include "hal/delay.h"
#include "ip/ddc/ddc.h"
#include "ip/dbgslave/dbgslave.h"
#include "kernel/bootrec.h"
#include "kernel/k.h"
#include "kernel/kirq.h"
#include "kernel/kshared.h"
#include "kernel/wdt.h"
#include "loader/first_ddc.h"

/*
 * the first image's block: the place of the panel's status block, which no first image has
 * (D840, cleared by crt0; spec/first.md)
 */
#define FI_MAGIC0  0x00u /* 'F' */
#define FI_MAGIC1  0x01u /* '1' */
#define FI_VERSION 0x02u
#define FI_CH      0x03u /* DDC channel of the debug slave: a code of DDC_DBG_CH_SEL */
#define FI_HELD    0x04u /* 1: a host talked on this channel, the slave stays there */
#define FI_BAD     0x05u /* channels without an EDID: bit = channel code */
#define FI_TURNS   0x06u /* 2: channel changes, wraps */
/* 'F', '1', version 1 */
#define FI_MAGIC0_V  0x46u
#define FI_MAGIC1_V  0x31u
#define FI_VERSION_V 0x01u

/* time on one channel; a host that asks again within five of these meets the slave */
#define CH_STAY_MS 5u
/* the slave stays on a channel this long after the last interrupt of a host there */
#define CH_HELD_MS 30000u
/* the boot record's uptime and the status counters once a second */
#define SECOND_MS 1000u

/* the mapped code bank: this image has bank 0 only (read by the crash record) */
volatile uint8_t XDATA k_pbank;

static uint16_t XDATA stay_from;
static uint16_t XDATA second_from;
static uint16_t XDATA int1_seen;
static uint8_t XDATA seconds;

void st_put16(uint8_t off, uint16_t v)
{
	st_blk[off] = HI8(v);
	st_blk[(uint8_t)(off + 1u)] = LO8(v);
}

void st_set_error(uint8_t bit)
{
	st_blk[ST_ERRORS] |= bit;
}

/* INT0 is never enabled in a first image; its vector needs a handler */
void isr_exint0(void) __interrupt(VEC_INT0)
{
	EX0 = 0;
}

static void status_init(uint8_t safe)
{
	uint8_t i;

	st_blk[ST_MAGIC] = 0x53u;      /* 'S' */
	st_blk[ST_MAGIC + 1u] = 0x54u; /* 'T' */
	st_blk[ST_VERSION] = ST_VERSION_V;
	for (i = 0u; i < 4u; i++)
		st_blk[(uint8_t)(ST_BUILD_ID + i)] = silma_build_id[i];
	st_blk[ST_CLOCK] = CLK_PROFILE_XTAL;
	st_blk[ST_BOOT_COUNT] = bootrec_count();
	st_blk[ST_RESET_CAUSE] = bootrec_cause();
	st_blk[ST_STACK_HW] = 0x7Fu;
	st_put16(ST_RELOAD, T2_RELOAD_XTAL);
	st_blk[ST_MODE] = safe != 0u ? MODE_SAFE : MODE_RUN;
	st_m1a[FI_MAGIC0] = FI_MAGIC0_V;
	st_m1a[FI_MAGIC1] = FI_MAGIC1_V;
	st_m1a[FI_VERSION] = FI_VERSION_V;
}

/* one pass a tick: the slave goes on to the next channel, or stays where a host talks to it */
static void ch_turn(uint16_t now)
{
	uint16_t n;

	k_int1_off();
	n = U16(st_blk[ST_INT1], st_blk[ST_INT1 + 1u]);
	k_int1_on();
	if (n != int1_seen) {
		int1_seen = n;
		stay_from = now;
		st_m1a[FI_HELD] = 1u;
	}
	if ((uint16_t)(now - stay_from) < (st_m1a[FI_HELD] != 0u ? CH_HELD_MS : CH_STAY_MS))
		return;
	if (first_ddc_next()) {
		stay_from = now;
		st_m1a[FI_HELD] = 0u;
		st_m1a[FI_CH] = first_ddc_ch();
		if (++st_m1a[FI_TURNS + 1u] == 0u)
			++st_m1a[FI_TURNS];
	}
}

static void passes_count(void)
{
	uint8_t i = ST_PASSES + 4u;

	do {
		i--;
	} while (++st_blk[i] == 0u && i != ST_PASSES);
}

/**
 * silma_main() - C entry after crt0: init, then the loop of the first image
 *
 * Context: main, once; never returns.
 */
void silma_main(void)
{
	uint16_t last;
	uint16_t now;

	status_init(bootrec_boot()); /* after crt0, which ran phase 01 */
	timer2_start();              /* tick, EA on */
	hal_delay_cal(T2_PERIOD(T2_RELOAD_XTAL));
	ddc_isp_edid_init();
	st_m1a[FI_BAD] = first_ddc_init();
	dbgslave_init();
	st_m1a[FI_CH] = first_ddc_ch();
	wdt_init();

	last = k_now16();
	stay_from = last;
	second_from = last;
	for (;;) {
		k_checkin = 1;
		now = k_now16();
		if (now == last)
			continue;
		last = now;
		passes_count();
		ch_turn(now);
		if ((uint16_t)(now - second_from) < SECOND_MS)
			continue;
		second_from += SECOND_MS;
		bootrec_uptime();
		if (seconds < BOOT_STABLE_MS / SECOND_MS && ++seconds == BOOT_STABLE_MS / SECOND_MS)
			bootrec_stable();
	}
}
