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

static uint8_t pin2 = 0xFFu; /* last gpio_leds() pin values (0 = on) */
static uint8_t pin1 = 0xFFu;
static uint16_t tmr_ms; /* last k_timer_start(TMR_LED) time, 0 = none since cleared */
static unsigned int tmr_starts;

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

static void test_save_pulse(void)
{
	uint8_t i;
	uint8_t was;

	svc_led_run(EV_START);
	EXPECT(pin2 == 1u && pin1 == 1u, "%s", "boot: both off");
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
	tmr_starts = 0u;
	svc_led_run(EV_LED_SAVE);
	EXPECT(pin1 == 0u && tmr_starts == 0u, "%s", "Steady: LED1 on, no pulse");
	svc_led_run(EV_TIMER);
	EXPECT(pin1 == 0u && tmr_starts == 0u, "%s", "Steady: no change on a timer event");
	led_svc.ps = LED_PS_OFF;
	svc_led_run(EV_LED_SAVE);
	EXPECT(pin1 == 1u && tmr_starts == 0u, "%s", "Off: LED1 off");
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
	test_values();
	return expect_summary("test_svc_led");
}
