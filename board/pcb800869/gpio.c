// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Safe pin states of M0 (spec/seq/gpio_safe.tsv, spec/board/pcb800869.md). Pin registers
 * reset to 1 and P3 to 0xFF; a pin function that makes a pin an output drives its latch at once, so
 * every latch gets its safe value before its function register is written. Pin registers are never
 * read-modify-written.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/gpio.h"
#include "hal/led_soft.h"
#include "kernel/kshared.h"

void gpio_safe_init(void)
{
	/* latches first */
	/* VBUS source switch off */
	P3_7 = 0;
	/* ports read back pin levels */
	reg_wr_byte(SYS_PORT_READ_SRC, SYS_PORT_READ_SRC_PORT_READ_CONTROL_PIN_LEVEL_ALL);
	reg_wr_byte(SYS_PORT_READ_SRC2, SYS_PORT_READ_SRC2_PORT_READ_CONTROL_2_PIN_LEVEL_ALL |
						SYS_PORT_READ_SRC2_DUMMY_ALL_ONES);
	/* HPD deasserted (inverted pin) */
	reg_wr_byte(SYS_PIN_HDMI_HPD, SYS_PIN_HDMI_HPD_PORT44_PIN_REG_HIGH);
	/* flash /WP low */
	reg_wr_byte(SYS_PIN_FLASH_WP, SYS_PIN_FLASH_WP_PORT42_PIN_REG_LOW);
	/* pin 38 released */
	reg_wr_byte(SYS_PIN_VCCK_OFF, SYS_PIN_VCCK_OFF_PORT47_PIN_REG_HIGH);
	/*
	 * backlight enable released (off), before VCC (rule M1A.BL.FIRST: an ISP-halt restart
	 * keeps a lit panel's FE21 = 1, FE23 = 0)
	 */
	reg_wr_byte(SYS_PIN_BL_EN, SYS_PIN_BL_EN_PORT83_PIN_REG_HIGH);
	/* panel VCC off */
	reg_wr_byte(SYS_PIN_PANEL_VCC, SYS_PIN_PANEL_VCC_PORT81_PIN_REG_LOW);
	/* amplifier muted */
	reg_wr_byte(SYS_PIN_AMP_MUTE, SYS_PIN_AMP_MUTE_PORT84_PIN_REG_HIGH);
	/* LED2 off (FE0F before FE0E) */
	reg_wr_byte(SYS_PIN_LED2, SYS_PIN_LED2_PORT57_PIN_REG_HIGH);
	/* LED1 off */
	reg_wr_byte(SYS_PIN_LED1, SYS_PIN_LED1_PORT56_PIN_REG_HIGH);
	/* then the pin functions */
	/* push-pull */
	reg_wr_byte(SYS_PINFN_VBUS_SW, SYS_PINFN_VBUS_SW_FN_PUSH_PULL);
	/* push-pull (/WP) */
	reg_wr_byte(SYS_PINFN_FLASH_WP, SYS_PINFN_FLASH_WP_FN_PUSH_PULL);
	/* push-pull (HPD) */
	reg_wr_byte(SYS_PINFN_HDMI_HPD, SYS_PINFN_HDMI_HPD_FN_PUSH_PULL);
	/* input (+5 V detect) */
	reg_wr_byte(SYS_PINFN_HDMI_5V, SYS_PINFN_HDMI_5V_FN_INPUT);
	/* open drain */
	reg_wr_byte(SYS_PINFN_VCCK_OFF, SYS_PINFN_VCCK_OFF_FN_OPEN_DRAIN);
	/* push-pull (LED1) */
	reg_wr_byte(SYS_PINFN_LED1, SYS_PINFN_LED1_FN_PUSH_PULL);
	/* push-pull (LED2) */
	reg_wr_byte(SYS_PINFN_LED2, SYS_PINFN_LED2_FN_PUSH_PULL);
	/* push-pull (panel VCC) */
	reg_wr_byte(SYS_PINFN_PANEL_VCC, SYS_PINFN_PANEL_VCC_FN_PUSH_PULL);
	/* open drain (BL_EN) */
	reg_wr_byte(SYS_PINFN_BL_EN, SYS_PINFN_BL_EN_FN_OPEN_DRAIN);
	/* open drain (amplifier mute) */
	reg_wr_byte(SYS_PINFN_AMP_MUTE, SYS_PINFN_AMP_MUTE_FN_OPEN_DRAIN);
	/*
	 * the key line to SAR ADC 1: at its reset function the converter never sees the pin and
	 * line 1 keeps its reset result F8 whatever is pressed (factory value
	 *)
	 */
	reg_wr_byte(SYS_PINFN_KEY_ADC, SYS_PINFN_KEY_ADC_FN_SAR_ADC);
	/* DDC1 pins 99/100 and all other pins stay at reset */
}

void gpio_leds(uint8_t led2, uint8_t led1)
{
	/*
	 * while the software PWM runs, LED2 is its driver's (spec/led.md "Green LED"), and LED1 too
	 * where the backlight has the PWM of the red LED
	 */
	if (!LED_SOFT_IMAGE || k_led_p == 0u)
		reg_wr(SYS_PIN_LED2_REG, reg_fval_rt(SYS_PIN_LED2_PORT57_PIN_REG, led2));
	if (!LED_SOFT_RED || k_led_p == 0u)
		reg_wr(SYS_PIN_LED1_REG, reg_fval_rt(SYS_PIN_LED1_PORT56_PIN_REG, led1));
}

uint8_t gpio_pin_levels(void)
{
	uint8_t v = 0u;

	if (reg_ftest(SYS_PIN_HDMI_5V_PORT45_PIN_REG) != 0u)
		v |= GPIO_LV_5V;
	if (reg_ftest(SYS_PIN_HDMI_HPD_PORT44_PIN_REG) != 0u)
		v |= GPIO_LV_HPD;
	if (reg_ftest(SYS_PIN_FLASH_WP_PORT42_PIN_REG) != 0u)
		v |= GPIO_LV_WP;
	if (reg_ftest(SYS_PIN_PANEL_VCC_PORT81_PIN_REG) != 0u)
		v |= GPIO_LV_VCC;
	if (reg_ftest(SYS_PIN_BL_EN_PORT83_PIN_REG) != 0u)
		v |= GPIO_LV_BL;
	if (reg_ftest(SYS_PIN_AMP_MUTE_PORT84_PIN_REG) != 0u)
		v |= GPIO_LV_MUTE;
	if (reg_ftest(SYS_PIN_PORT3_VBUS_SW) != 0u)
		v |= GPIO_LV_VBUS;
	return v;
}
