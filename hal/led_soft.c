// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Software PWM of the green LED (spec/led.md "Green LED", design:led-soft-pwm): the bytes the
 * Timer2 handler counts and the only main context writer of them. Each change runs with Timer2
 * masked (design:interrupts: a register the handler and main both write).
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

/* ET2 before led_soft_erase_begin(), set back by led_soft_erase_end() */
static uint8_t XDATA led_soft_et2;

uint8_t led_soft_set(uint8_t n, uint8_t p)
{
	uint8_t et2;

	if (p > LED_SOFT_P_MAX)
		return E_ARG;
	if (p != 0u && (p < LED_SOFT_P_MIN || n == 0u || n >= p))
		return E_ARG;
	et2 = ET2;
	ET2 = 0;
	/* the slots stop (or start from slot 1: the pin write below is slot 0's) */
	k_led_p = p;
	k_led_n = n;
	k_led_s = LED_SOFT_S1;
	if (p == 0u && n == 0u)
		reg_wr(SYS_PIN_LED2_REG, SYS_PIN_LED2_PORT57_PIN_REG_HIGH);
	else
		reg_wr(SYS_PIN_LED2_REG, SYS_PIN_LED2_PORT57_PIN_REG_LOW);
	ET2 = et2;
	return E_OK;
}

void led_soft_erase_begin(void)
{
	led_soft_et2 = ET2;
	ET2 = 0;
	if (k_led_p != 0u)
		reg_wr(SYS_PIN_LED2_REG, SYS_PIN_LED2_PORT57_PIN_REG_HIGH);
}

void led_soft_erase_end(void)
{
	ET2 = led_soft_et2;
}
