/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Hardware PWM of the red LED (spec/led.md, BL-155): PWM0 of the chip on package pin 45 (LED1),
 * from the oscillator clock, so it runs in every power state. Only the PWM0 fields of the recipe
 * are written (rule M1A.PWM); the source, the first divider, the frame restart, the duty width and
 * the output clock stay at their reset values, which are the recipe's. Core test 10 is its bench
 * proof (spec/core_test.md); every image links it: the LED service dims the red LED by it
 * (spec/led_menu.md).
 */
#ifndef SILMA_HAL_LED_PWM_H
#define SILMA_HAL_LED_PWM_H

#include "port/compiler.h"
#include "hal/led_soft.h" /* LED_SOFT_RED */

/* spec/led.md: a 12-bit duty (FF53 at reset: BITS12), a period of 4096 counts */
#define LED_PWM_PERIOD (1u << 12)
/*
 * spec/led.md: the second divider value N = 2 (divide by 3): the oscillator clock / 3 /
 * 4096 = 1165 Hz from the crystal or 2197 Hz from the internal oscillator (OF-LED-PWMCLK), both
 * well above the 200 Hz floor of BL-155
 */
#define LED_PWM_DIV2 2u
/* a level is in percent of the period */
#define LED_PWM_PCT 100u
/* spec/led.md: the duty of a level in percent, rounded to the nearest count */
#define LED_PWM_DUTY(pct) \
	((uint16_t)(((uint32_t)(pct) * LED_PWM_PERIOD + (LED_PWM_PCT >> 1)) / LED_PWM_PCT))
/* spec/led.md: the dim levels in percent (100 % and 0 % are the steady pin, no PWM) */
#define LED_PWM_DIM10 10u
#define LED_PWM_DIM25 25u
#define LED_PWM_DIM50 50u

#if defined(SILMA_NO_LEDS) || LED_SOFT_RED
/*
 * a board whose module list lacks the drivers (spec/build/modules.tsv), or an image with the
 * backlight on PWM0, whose red LED takes the slots of hal/led_soft.h: nothing to write
 */
#define led_pwm_on(duty) ((void)(duty))
#define led_pwm_off(lit) ((void)(lit))
#else
/**
 * led_pwm_on() - drive the red LED by PWM0 with a duty
 * @duty: lit counts of the 4096-count period, below LED_PWM_PERIOD
 *
 * Dividers, counter clock and output level first, then the duty (low nibble, then the high byte,
 * whose write loads it), the enable, and the pin function last, so the pin never shows a PWM0
 * that is not set up. Read-modify-writes keep the other channels' bits. Called again it sets the
 * new duty the same way.
 * Context: main context.
 */
void led_pwm_on(uint16_t duty);

/**
 * led_pwm_off() - end the PWM: the red LED steady again
 * @lit: 1 = steady on (pin low), 0 = steady off (pin high)
 *
 * The pin latch takes the steady level first, then the pin turns back to a push-pull output, and
 * PWM0 is disabled last.
 * Context: main context.
 */
void led_pwm_off(uint8_t lit);
#endif

#endif /* SILMA_HAL_LED_PWM_H */
