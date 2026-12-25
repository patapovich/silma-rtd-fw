// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Hardware PWM of the red LED (spec/led.md "PWM0 register recipe", rule M1A.PWM): PWM0, by the
 * steps every driver of the block shares (hal/pwm.h). Pin 80, the other PWM0 pin, is never written.
 */
#include "chip_fields.h"
#include "hal/pwm.h"
#include "hal/reg.h"
#include "hal/led_pwm.h"

/* the channel of pin 45, and the two channels that share its registers (hal/pwm.h) */
#define LED_CH   PWM0
#define LED_PAIR PWM01

STATIC_ASSERT(HI8(LED_PWM_DIV2) <= MCU_PWM01_DIV2_HI_PWM0_DIV2_HI_MASK,
	      "the second divider fits its 12 bits");
STATIC_ASSERT(LED_PWM_PERIOD == PWM_PERIOD, "the duty has 12 bits");
STATIC_ASSERT(LED_PWM_DUTY(LED_PWM_DIM50) < LED_PWM_PERIOD, "a dim level is a duty");

void led_pwm_on(uint16_t duty)
{
	pwm_clock(LED_CH, LED_PAIR, LED_PWM_DIV2);
	pwm_level_low(LED_CH); /* the LED lights at a low pin */
	pwm_duty(LED_CH, LED_PAIR, duty);
	pwm_on(LED_CH);
	/* the pin last */
	reg_wr_byte(SYS_PINFN_LED1, SYS_PINFN_LED1_FN_PWM0);
}

void led_pwm_off(uint8_t lit)
{
	/* the latch first: the pin shows it as soon as it is an output again (0 = lit) */
	if (lit != 0u)
		reg_wr_byte(SYS_PIN_LED1, SYS_PIN_LED1_PORT56_PIN_REG_LOW);
	else
		reg_wr_byte(SYS_PIN_LED1, SYS_PIN_LED1_PORT56_PIN_REG_HIGH);
	reg_wr_byte(SYS_PINFN_LED1, SYS_PINFN_LED1_FN_PUSH_PULL);
	pwm_off(LED_CH);
}
