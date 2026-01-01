// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The backlight by a PWM of the chip (BLD.METHOD hw-pwm, spec/backlight.md "Hardware PWM"): the
 * interface of hal/bl_pwm.h for a board whose light has a brightness input of its own beside the
 * enable. No interrupt and no timer: the block makes every period (hal/pwm.h), and a flash write
 * that stalls the MCU leaves the light alone.
 *
 * The channel, its pin, the frequency, the level that is dark and the shortest light of a period
 * are the board's (bl_pwm_cfg.h, BOARD_BL_PWM_*). The duty counts are the dark part of a period,
 * so full light is a duty of 0: a pin that never moves.
 */
#include "hal/bl_pwm.h"
#include "hal/gpio.h"
#include "hal/pwm.h"
#include "kernel/kshared.h"

#define PERCENT 100u /* the duty of ST_BL_DUTY is in percent */
/* the light above the shortest one, in counts for BL_LEVEL_FULL */
#define ON_SPAN (PWM_PERIOD - BOARD_BL_PWM_ON_MIN)
/* rounded to the nearest count */
#define LEVEL_ROUND ((uint32_t)BL_LEVEL_FULL >> 1)

STATIC_ASSERT(BOARD_BL_PWM_DIV2 <= PWM_DIV2_MAX, "the second divider has 12 bits");
STATIC_ASSERT(BOARD_BL_PWM_ON_MIN > 0u && BOARD_BL_PWM_ON_MIN < PWM_PERIOD, "0 % is not off");

/* counts of light in a period; 0 = no brightness set in this boot, which is full light */
static uint16_t XDATA on;
static uint8_t XDATA runs; /* the pin has the PWM */

/* the duty that leaves @on counts of light; a running PWM takes it at the end of its period */
static void bl_hw_duty(void)
{
	uint16_t dark = (uint16_t)(PWM_PERIOD - on);

	pwm_duty(BOARD_BL_PWM_CH, BOARD_BL_PWM_PAIR, dark);
}

static void bl_hw_state(bool lit)
{
	uint8_t state = BL_STATE_OFF;

	if (lit)
		state = (on == PWM_PERIOD) ? BL_STATE_STEADY : BL_STATE_PWM;
	st_put8(ST_BL_STATE, state);
	st_put8(ST_BL_DUTY, (uint8_t)(((uint32_t)on * PERCENT + (PWM_PERIOD >> 1)) / PWM_PERIOD));
	st_put16(ST_BL_FREQ, PWM_FREQ_HZ(BOARD_BL_PWM_DIV2));
	st_put16(ST_BL_ON, on);
}

static void bl_hw_take(uint16_t counts, bool lit)
{
	on = counts;
	if (runs != 0u)
		bl_hw_duty();
	bl_hw_state(lit);
}

void bl_pwm_set(uint8_t percent, bool lit)
{
	uint16_t counts = (uint16_t)(((uint32_t)percent * PWM_PERIOD + (PERCENT >> 1)) / PERCENT);

	if (counts < BOARD_BL_PWM_ON_MIN)
		counts = BOARD_BL_PWM_ON_MIN;
	bl_hw_take(counts, lit);
}

void bl_pwm_level(uint16_t level, bool lit)
{
	uint16_t above = (uint16_t)(((uint32_t)level * ON_SPAN + LEVEL_ROUND) / BL_LEVEL_FULL);

	bl_hw_take(BOARD_BL_PWM_ON_MIN + above, lit);
}

void bl_pwm_ready(void)
{
	if (runs != 0u)
		return;
	if (on == 0u)
		on = PWM_PERIOD;
	BOARD_BL_PWM_PLAIN();
	pwm_clock(BOARD_BL_PWM_CH, BOARD_BL_PWM_PAIR, BOARD_BL_PWM_DIV2);
	BOARD_BL_PWM_DARK();
	bl_hw_duty();
	pwm_on(BOARD_BL_PWM_CH);
	/* the pin last: it never shows a PWM that is not set up */
	gpio_bl_pwm_pin();
	runs = 1u;
}

void bl_pwm_start(void)
{
	bl_hw_state(true);
}

void bl_pwm_stop(void)
{
	st_put8(ST_BL_STATE, BL_STATE_OFF);
}

void bl_pwm_end(void)
{
	gpio_bl_pwm_release();
	pwm_off(BOARD_BL_PWM_CH);
	runs = 0u;
}
