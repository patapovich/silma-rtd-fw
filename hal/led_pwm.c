// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Hardware PWM of the red LED (spec/led.md "PWM0 register recipe", rule M1A.PWM): the only writer
 * of the PWM block. Pin 80, the other PWM0 pin, is never written.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/led_pwm.h"

STATIC_ASSERT(HI8(LED_PWM_DIV2) <= MCU_PWM01_DIV2_HI_PWM0_DIV2_HI_MASK,
	      "the second divider fits its 12 bits");
STATIC_ASSERT(LED_PWM_DUTY(LED_PWM_DIM50) < LED_PWM_PERIOD, "a dim level is a duty");

void led_pwm_on(uint16_t duty)
{
	/* clock: the second divider (bits 11:8, then 7:0), both dividers, the duty lights at LOW */
	reg_upd(MCU_PWM01_DIV2_HI_REG, MCU_PWM01_DIV2_HI_PWM0_DIV2_HI_MASK, HI8(LED_PWM_DIV2));
	reg_fwr(MCU_PWM0_DIV2_LO_PWM0_DIV2_LO, LO8(LED_PWM_DIV2));
	reg_upd(MCU_PWM_CLK_STAGE_REG, MCU_PWM_CLK_STAGE_PWM0_STAGE2_MASK,
		MCU_PWM_CLK_STAGE_PWM0_STAGE2_DIV2);
	reg_upd(MCU_PWM_OUT_LEVEL_REG, MCU_PWM_OUT_LEVEL_PWM0_ACTIVE_LOW_MASK,
		MCU_PWM_OUT_LEVEL_PWM0_ACTIVE_LOW_LOW);
	/* duty bits 3:0, then 11:4: that write loads it (width_dbuf at reset: OFF) */
	reg_upd(MCU_PWM01_DUTY_LO_REG, MCU_PWM01_DUTY_LO_PWM0_DUTY_LO_MASK, LO8(duty));
	reg_wr(MCU_PWM0_DUTY_HI_REG, REG_VFROM(duty, MCU_PWM01_DUTY_LO_PWM0_DUTY_LO_WIDTH));
	reg_upd(MCU_PWM_ENABLE_REG, MCU_PWM_ENABLE_PWM0_EN_MASK, MCU_PWM_ENABLE_PWM0_EN_ON);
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
	reg_upd(MCU_PWM_ENABLE_REG, MCU_PWM_ENABLE_PWM0_EN_MASK, MCU_PWM_ENABLE_PWM0_EN_OFF);
}
