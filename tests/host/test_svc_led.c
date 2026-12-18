// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the LED service (svc/svc_led.c, compiled in): the menu default Steady (USER
 * 2026-12-16, as the factory firmware) keeps LED1 on in power save without a timer; the setting
 * Breathing pulses LED1 by TMR_LED, each timer event turns it and starts the next half period;
 * leaving power save stops the pulse, SAFE blinks by its own half period.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

/*
 * kernel/kshared.h declares SDCC bit variables the host compiler has no type for: the test stands
 * in for the one thing the service uses of it, the status block (lib/records.h ST_* offsets)
 */
#define SILMA_KERNEL_KSHARED_H
extern volatile uint8_t XDATA st_blk[ST_SIZE];
volatile uint8_t XDATA st_blk[ST_SIZE];

#include "svc/svc_led.c"
#include "lib/settings_values.c" /* the store's ranges and defaults (generated) */

static uint8_t pin2 = 0xFFu; /* last gpio_leds() pin values (0 = on) */
static uint8_t pin1 = 0xFFu;
static uint16_t tmr_ms; /* last k_timer_start(TMR_LED) time, 0 = none since cleared */
static unsigned int tmr_starts;
/* k_post() calls since cleared: a value change acts at once, never by a posted event */
static unsigned int posts;

void k_post(uint8_t svc, uint8_t ev)
{
	(void)svc;
	(void)ev;
	posts++;
}

void gpio_leds(uint8_t led2, uint8_t led1)
{
	pin2 = led2;
	pin1 = led1;
}

void k_timer_start(uint8_t id, uint16_t ms)
{
	if (id != TMR_LED)
		return;
	tmr_ms = ms;
	tmr_starts++;
}

void k_timer_stop(uint8_t id)
{
	(void)id;
}

/* the boot as kernel/init.c posts it: the LED EV_START, then the store's EV_START hands over the
 * defaults of spec/settings/values.tsv (svc_set on_start)
 */
static void boot(void)
{
	svc_led_run(EV_START);
	svc_led_values(sv_default[SV_LED_ACTIVE], sv_default[SV_LED_SAVE]);
}

static void test_save_pulse(void)
{
	uint8_t i;
	uint8_t was;

	posts = 0u;
	boot();
	EXPECT(pin2 == 1u && pin1 == 1u && posts == 0u, "%s", "boot: both off, no post");
	led_svc.ps = LED_PS_BREATH; /* the menu choice Breathing */
	svc_led_run(EV_RUN);
	tmr_starts = 0u;
	tmr_ms = 0u;
	svc_led_run(EV_LED_SAVE);
	EXPECT(st_blk[ST_LED] == LED_ST_SAVE, "%s", "status block: SAVE");
	EXPECT(pin2 == 1u && pin1 == 0u, "%s", "SAVE: LED1 on first, LED2 off");
	EXPECT(tmr_starts == 1u && tmr_ms == LED_BREATH_HALF_MS, "%s", "the pulse timer runs");
	/* each timer event turns LED1 and starts the next half period */
	for (i = 0u; i < 4u; i++) {
		was = pin1;
		svc_led_run(EV_TIMER);
		EXPECT(pin1 == (uint8_t)(was ^ 1u) && pin2 == 1u, "pulse %u: LED1 turned", i);
		EXPECT(tmr_starts == i + 2u && tmr_ms == LED_BREATH_HALF_MS, "pulse %u: next half",
		       i);
	}
	/* active again: LED2 on (setting On), LED1 off; a late timer event changes nothing */
	svc_led_run(EV_LED_ACTIVE);
	EXPECT(pin2 == 0u && pin1 == 1u, "%s", "ACTIVE: LED2 on");
	tmr_starts = 0u;
	svc_led_run(EV_TIMER);
	EXPECT(pin2 == 0u && pin1 == 1u && tmr_starts == 0u, "%s", "no pulse after ACTIVE");
	/* SAFE blinks LED1 by its own half period */
	svc_led_run(EV_SAFE);
	EXPECT(tmr_ms == LED_SAFE_HALF_PERIOD_MS && pin1 == 0u, "%s", "SAFE: blink timer");
	svc_led_run(EV_TIMER);
	EXPECT(pin1 == 1u && tmr_ms == LED_SAFE_HALF_PERIOD_MS, "%s", "SAFE: LED1 turned");
}

/* the power-save default Steady (factory behaviour): LED1 on, no timer */
static void test_save_steady(void)
{
	svc_led_run(EV_START);
	EXPECT(led_svc.ps == LED_PS_STEADY, "%s", "default: Steady");
	boot();
	EXPECT(led_svc.ps == LED_PS_STEADY, "%s", "store default: Steady");
	tmr_starts = 0u;
	svc_led_run(EV_LED_SAVE);
	EXPECT(pin1 == 0u && tmr_starts == 0u, "%s", "Steady: LED1 on, no pulse");
	svc_led_run(EV_TIMER);
	EXPECT(pin1 == 0u && tmr_starts == 0u, "%s", "Steady: no change on a timer event");
	led_svc.ps = LED_PS_OFF;
	svc_led_run(EV_LED_SAVE);
	EXPECT(pin1 == 1u && tmr_starts == 0u, "%s", "Off: LED1 off");
}

/*
 * the store values (spec/settings/values.tsv led_active / led_save) are the enums of the service:
 * same ranges, the defaults are the menu defaults On / Steady
 */
static void test_store_values(void)
{
	EXPECT(sv_default[SV_LED_ACTIVE] == LED_ACT_ON && sv_default[SV_LED_SAVE] == LED_PS_STEADY,
	       "%s", "store defaults = menu defaults On / Steady");
	EXPECT(sv_min[SV_LED_ACTIVE] == LED_ACT_ON && sv_max[SV_LED_ACTIVE] == LED_ACT_DIM, "%s",
	       "led_active range = enum led_act");
	EXPECT(sv_min[SV_LED_SAVE] == LED_PS_OFF && sv_max[SV_LED_SAVE] == LED_PS_STEADY, "%s",
	       "led_save range = enum led_ps");
}

/* svc_led_values(): the shown state follows at once */
static void test_values_follow(void)
{
	uint8_t was_pin2;

	boot();
	svc_led_run(EV_RUN);
	svc_led_run(EV_LED_ACTIVE);
	EXPECT(pin2 == 0u, "%s", "ACTIVE On: LED2 on");
	svc_led_values(LED_ACT_OFF, LED_PS_BREATH);
	EXPECT(pin2 == 1u && posts == 0u, "%s", "ACTIVE, value Off: LED2 off at once, no post");
	svc_led_values(LED_ACT_ON, LED_PS_BREATH);
	EXPECT(pin2 == 0u, "%s", "ACTIVE, value On: LED2 on again");
	/* power save: the value change applies at once (no posted event), the pulse restarts or not
	 */
	svc_led_run(EV_LED_SAVE);
	svc_led_run(EV_TIMER); /* LED1 in its off phase */
	posts = 0u;
	tmr_starts = 0u;
	svc_led_values(LED_ACT_ON, LED_PS_STEADY);
	EXPECT(posts == 0u && pin1 == 0u && tmr_starts == 0u, "%s",
	       "SAVE, value Steady: LED1 on at once, no pulse, no post");
	svc_led_run(EV_TIMER); /* the pulse timer started before the change ends */
	EXPECT(pin1 == 0u && tmr_starts == 0u, "%s", "Steady: a late timer event changes nothing");
	svc_led_values(LED_ACT_ON, LED_PS_BREATH);
	EXPECT(posts == 0u && pin1 == 0u && tmr_starts == 1u && tmr_ms == LED_BREATH_HALF_MS, "%s",
	       "Breathing again: the pulse timer runs");
	/* an EV_LED_ACTIVE queued before a value change in SAVE is not undone afterwards */
	svc_led_values(LED_ACT_ON, LED_PS_STEADY);
	svc_led_run(EV_LED_ACTIVE);
	EXPECT(st_blk[ST_LED] == LED_ST_ACTIVE && pin2 == 0u && pin1 == 1u && posts == 0u, "%s",
	       "value change in SAVE, then ACTIVE: ACTIVE stays");
	svc_led_run(EV_LED_SAVE);
	/* other states keep their pins; the value waits for the next ACTIVE / SAVE */
	svc_led_run(EV_SAFE);
	posts = 0u;
	was_pin2 = pin2;
	svc_led_values(LED_ACT_OFF, LED_PS_OFF);
	EXPECT(posts == 0u && pin2 == was_pin2, "%s", "SAFE: no change, no post");
	svc_led_run(EV_LED_ACTIVE);
	EXPECT(pin2 == 1u, "%s", "next ACTIVE shows the value Off");
}

/* a menu change (svc_led_values) shows at once in the state shown, and starts / stops the pulse */
static void test_values(void)
{
	svc_led_run(EV_START);
	svc_led_run(EV_RUN);
	svc_led_run(EV_LED_ACTIVE);
	EXPECT(pin2 == 0u, "%s", "active: LED2 on");
	svc_led_values(LED_ACT_OFF, LED_PS_STEADY);
	EXPECT(pin2 == 1u && pin1 == 1u, "%s", "Active Off: LED2 off at once");
	svc_led_values(LED_ACT_ON, LED_PS_STEADY);
	EXPECT(pin2 == 0u, "%s", "Active On again");
	svc_led_run(EV_LED_SAVE);
	EXPECT(pin1 == 0u, "%s", "save Steady: LED1 on");
	tmr_starts = 0u;
	svc_led_values(LED_ACT_ON, LED_PS_BREATH);
	EXPECT(tmr_starts == 1u && tmr_ms == LED_BREATH_HALF_MS, "%s",
	       "Breathing starts its pulse");
	svc_led_values(LED_ACT_ON, LED_PS_OFF);
	EXPECT(pin1 == 1u, "%s", "save Off: LED1 off at once");
}

int main(void)
{
	test_save_pulse();
	test_save_steady();
	test_store_values();
	test_values_follow();
	test_values();
	return expect_summary("test_svc_led");
}
