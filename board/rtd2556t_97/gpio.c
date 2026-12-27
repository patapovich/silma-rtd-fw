// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Pins of the RTD2556T 9.7 inch board (hal/gpio.h): those a first image has driven and the two LED
 * pins (spec/board/rtd2556t_97.md). No +5 V detect of the HDMI input is identified.
 */
#include "chip_fields.h"
#include "board_gen.h"
#include "hal/gpio.h"
#include "hal/led_soft.h"
#include "hal/reg.h"
#include "kernel/kshared.h"

void gpio_safe_init(void)
{
	/* backlight off before the supply (rule M1A.BL.FIRST) */
	gpio_panel_bl_off();
	gpio_panel_vcc_off();
	/*
	 * the two key lines to the converter (P3.4 = line 0, P3.5 = line 1, as the factory firmware
	 * sets them): at their reset function a line keeps its reset result F8 whatever
	 * is pressed, as on the first board
	 */
	reg_wr(P10_0C_REG, P10_0C_FN_KEY_ADC);
	reg_wr(P10_0D_REG, P10_0D_FN_KEY_ADC);
	/* both LEDs dark, then open drain, as the factory firmware has them */
	reg_wr(BOARD_PIN_LED1_REG, BOARD_PIN_LED1_OFF);
	reg_wr(BOARD_PIN_LED2_REG, BOARD_PIN_LED2_OFF);
	reg_wr(BOARD_PIN_LED1_FN_REG, BOARD_PIN_LED1_FN);
	reg_wr(BOARD_PIN_LED2_FN_REG, BOARD_PIN_LED2_FN);
}

void gpio_leds(uint8_t led2, uint8_t led1)
{
	/* while the software PWM runs, both pins are its driver's (hal/led_soft.h) */
	if (LED_SOFT_IMAGE && k_led_p != 0u)
		return;
	reg_wr(BOARD_PIN_LED2_REG, led2);
	reg_wr(BOARD_PIN_LED1_REG, led1);
}

/*
 * What the image drives, not what the pins show: the port registers read back their latches here
 * (SYS_PORT_READ_SRC stays at its reset), because P6.2, P6.4 and P8.3 read 0 at the pin whatever
 * they are let go to. All three are active low.
 */
uint8_t gpio_pin_levels(void)
{
	uint8_t v = 0u;

	if (reg_ftest(MCU_FE23_PORT83_PIN_REG) != 0u)
		v |= GPIO_LV_HPD;
	if (reg_ftest(MCU_FE12_LEVEL) != 0u)
		v |= GPIO_LV_VCC;
	if (reg_ftest(MCU_FE14_LEVEL) != 0u)
		v |= GPIO_LV_BL;
	return v;
}
