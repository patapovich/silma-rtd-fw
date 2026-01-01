// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Software PWM of the green LED (spec/led.md "Green LED", design:led-soft-pwm), and of the red one
 * where the backlight has its PWM0 (LED_SOFT_RED): the bytes the
 * Timer2 handler counts and the only main context writer of them. Each change runs with all
 * interrupts masked for a few instructions (design:interrupts: a register the handler and main
 * both write), never with Timer2 alone masked: the main loop never clears ET2 (spec/watchdog.md
 * "main loop and Timer2", gate maskwin NEVER-CLEAR), so a watchdog INT2 that finds ET2 = 0 stays
 * the mark of a hang.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "lib/records.h"
#include "hal/reg.h"
#include "hal/led_soft.h"
#include "kernel/kshared.h"

STATIC_ASSERT(LED_SOFT_P20 == LED_SOFT_P_MAX, "the lowest level keeps the 200 Hz floor");
STATIC_ASSERT(LED_SOFT_P10 > LED_SOFT_P_MAX, "the 10 % level is below the floor");

volatile uint8_t XDATA k_led_p;
volatile uint8_t XDATA k_led_n;
volatile uint8_t XDATA k_led_s;
#if LED_SOFT_RED
volatile uint8_t XDATA k_led_pins;
#endif

/* the period held by led_soft_erase_begin(), set back by led_soft_erase_end() */
static uint8_t XDATA led_soft_held;
/* EA before a masked section (an XDATA byte: a bit local would take the full bit space) */
static uint8_t XDATA led_soft_ea;

uint8_t led_soft_set(uint8_t n, uint8_t p)
{
	if (p > LED_SOFT_P_MAX)
		return E_ARG;
	if (p != 0u && (p < LED_SOFT_P_MIN || n == 0u || n >= p))
		return E_ARG;
	led_soft_ea = EA;
	EA = 0;
	/* the slots stop (or start from slot 1: the pin write below is slot 0's) */
	k_led_p = p;
	k_led_n = n;
	k_led_s = LED_SOFT_S1;
	if (p == 0u && n == 0u)
		led_soft_dark();
	else
		led_soft_lit();
	EA = led_soft_ea;
	return E_OK;
}

void led_soft_erase_begin(void)
{
	led_soft_ea = EA;
	EA = 0;
	led_soft_held = k_led_p;
	if (k_led_p != 0u) {
		k_led_p = 0u; /* the slots hold: a pin the handler leaves alone */
		led_soft_dark();
	}
	EA = led_soft_ea;
}

void led_soft_erase_end(void)
{
	led_soft_ea = EA;
	EA = 0;
	k_led_p = led_soft_held; /* the slots go on from their count */
	EA = led_soft_ea;
}
