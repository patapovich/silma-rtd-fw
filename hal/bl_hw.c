// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The backlight by a PWM of the chip (BLD.METHOD hw-pwm, spec/backlight.md "Hardware PWM"): the
 * interface of hal/bl_pwm.h for a board whose light has a brightness input of its own beside the
 * enable. No interrupt and no timer: the block makes every period (hal/pwm.h), and a flash write
 * that stalls the MCU leaves the light alone.
 *
 * The channel, its pin, the frequency, the level that is dark and the shortest light of a period
 * are the board's (board_pins.h, BOARD_BL_PWM_*). The duty counts are the dark part of a period,
 * so full light is a duty of 0: a pin that never moves.
 *
 * A board with BOARD_BL_PWM_DIVS has a high frequency and a lower one at the dark end (BLD.DARK):
 * the divider of the clock grows until the light of a period is as long as the shortest pulse. The
 * share of the light is the duty's alone, so a new divider does not change the brightness.
 */
#include "hal/bl_pwm.h"
#include "hal/gpio.h"
#include "hal/pwm.h"
#include "kernel/kshared.h"

#define PERCENT 100u
/* the light above the shortest one, in counts for BL_LEVEL_FULL */
#define ON_SPAN (PWM_PERIOD - BOARD_BL_PWM_ON_MIN)
/* rounded to the nearest count */
#define LEVEL_ROUND ((uint32_t)BL_LEVEL_FULL / 2u)

STATIC_ASSERT(BOARD_BL_PWM_DIV2 <= PWM_DIV2_MAX, "the second divider has 12 bits");
STATIC_ASSERT(BOARD_BL_PWM_ON_MIN > 0u && BOARD_BL_PWM_ON_MIN < PWM_PERIOD, "0 % is not off");

/* counts of light in a period; 0 = no brightness set in this boot, which is full light */
static uint16_t XDATA on;
static uint8_t XDATA runs; /* the pin has the PWM */

#ifdef BOARD_BL_PWM_DIVS
static const uint8_t CODE divs[] = BOARD_BL_PWM_DIVS;
#define DIV_LAST (ARRAY_LEN(divs) - 1u)

#if SILMA_DEBUG
/* C5 14 and C5 15 (bl_pwm_tune()): the first divider and the shortest pulse, 0 = the board's */
static uint8_t XDATA div_set;
static uint16_t XDATA pulse_set;
#define PULSE_MIN   (pulse_set != 0u ? pulse_set : BOARD_BL_PWM_PULSE)
#define DIV_FITS(n) ((n) >= div_set && (uint16_t)((n) * on) >= PULSE_MIN)
#else
#define DIV_FITS(n) ((uint16_t)((n) * on) >= BOARD_BL_PWM_PULSE)
#endif

/* BLD.DARK: the smallest divider that makes @on counts of light long enough a pulse */
static uint8_t bl_hw_div(void)
{
	uint8_t i;

	for (i = 0u; i < DIV_LAST; i++)
		if (DIV_FITS(divs[i]))
			break;
	return divs[i];
}

/* the frequency of @on; its register alone, and only when it changes (OF-BL-DIV) */
static void bl_hw_clock(void)
{
	uint8_t n = bl_hw_div() - 1u;

	pwm_div2_lo(BOARD_BL_PWM_CH, n);
}

static uint16_t bl_hw_hz(void)
{
	uint8_t n = bl_hw_div() - 1u;

	return PWM_FREQ_HZ(n);
}
#else
#define bl_hw_clock() ((void)0)
#define bl_hw_hz()    PWM_FREQ_HZ(BOARD_BL_PWM_DIV2)
#endif

/* the duty that leaves @on counts of light; a running PWM takes it at the end of its period */
static void bl_hw_duty(void)
{
	uint16_t dark = (uint16_t)(PWM_PERIOD - on);

	pwm_duty(BOARD_BL_PWM_CH, BOARD_BL_PWM_PAIR, dark);
	bl_hw_clock();
}

static void bl_hw_state(bool lit)
{
	uint8_t state = BL_STATE_OFF;

	if (lit)
		state = (on == PWM_PERIOD) ? BL_STATE_STEADY : BL_STATE_PWM;
	st_put8(ST_BL_STATE, state);
	st_put8(ST_BL_DUTY, (uint8_t)(((uint32_t)on * PERCENT + PWM_PERIOD / 2u) / PWM_PERIOD));
	st_put16(ST_BL_FREQ, bl_hw_hz());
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
	uint16_t counts = (uint16_t)(((uint32_t)percent * PWM_PERIOD + PERCENT / 2u) / PERCENT);

	if (counts < BOARD_BL_PWM_ON_MIN)
		counts = BOARD_BL_PWM_ON_MIN;
	bl_hw_take(counts, lit);
}

void bl_pwm_level(uint16_t level, bool lit)
{
	uint16_t above = (uint16_t)(((uint32_t)level * ON_SPAN + LEVEL_ROUND) / BL_LEVEL_FULL);

	bl_hw_take(BOARD_BL_PWM_ON_MIN + above, lit);
}

#if defined(BOARD_BL_PWM_DIVS) && SILMA_DEBUG
/* counts of the crystal in @us */
#define PULSE_COUNTS(us) ((uint16_t)(((uint32_t)(us) * CHIP_XTAL_KHZ) / 1000u))

void bl_pwm_tune(uint16_t freq_hz, uint8_t on_min_us, uint8_t off_min_us, bool lit)
{
	(void)off_min_us;
	if (freq_hz != 0u)
		div_set = (uint8_t)((PWM_FREQ_HZ(0u) + freq_hz / 2u) / freq_hz);
	if (on_min_us != 0u)
		pulse_set = PULSE_COUNTS(on_min_us);
	bl_hw_take(on != 0u ? on : PWM_PERIOD, lit);
}
#endif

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
