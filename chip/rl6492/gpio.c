// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The pins of a board with an RL6492 (hal/gpio.h). Which pin does what is in
 * hw/boards/<board>.conf; board_gen.h has the pins by their role and the writes of the safe set-up.
 * Port latches come up as 1; a pin function that makes a pin an output drives its latch at once,
 * so every latch gets its safe value before its function register is written. Pin registers are
 * never read-modify-written.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/gpio.h"
#include "hal/led_soft.h"
#include "kernel/kshared.h"
#include "board_gen.h"

void gpio_safe_init(void)
{
	/* the USB-C power switch off, before anything else */
	BOARD_PINS_LEVEL_FIRST();
	/* ports read back pin levels */
	reg_wr_byte(SYS_PORT_READ_SRC, SYS_PORT_READ_SRC_PORT_READ_CONTROL_PIN_LEVEL_ALL);
	reg_wr_byte(SYS_PORT_READ_SRC2, SYS_PORT_READ_SRC2_PORT_READ_CONTROL_2_PIN_LEVEL_ALL |
						SYS_PORT_READ_SRC2_DUMMY_ALL_ONES);
	/*
	 * the backlight before the panel supply (rule M1A.BL.FIRST: an ISP-halt restart keeps the
	 * levels of a lit panel)
	 */
	BOARD_PINS_LEVELS();
	/*
	 * a line of the keys needs its converter function: at the reset function the converter
	 * never sees the pin and keeps its reset result F8 whatever is pressed
	 * (factory value). A pin without a line in the board's
	 * file stays at reset
	 */
	BOARD_PINS_FUNCTIONS();
}

void gpio_leds(uint8_t led2, uint8_t led1)
{
	/*
	 * while the software PWM runs, LED2 is its driver's (spec/led.md "Green LED"), and LED1 too
	 * where the backlight has the PWM of the red LED
	 */
	if (!LED_SOFT_IMAGE || k_led_p == 0u)
		reg_wr(BOARD_PIN_LED2_REG, led2 & BOARD_PIN_LED2_MASK);
	if (!LED_SOFT_RED || k_led_p == 0u)
		reg_wr(BOARD_PIN_LED1_REG, led1 & BOARD_PIN_LED1_MASK);
}

/* the levels at the pins; a pin the board does not have reads as low */
uint8_t gpio_pin_levels(void)
{
	uint8_t v = 0u;

	if (BOARD_LEVEL_HDMI_5V() != 0u)
		v |= GPIO_LV_5V;
	if (BOARD_LEVEL_HDMI_HPD() != 0u)
		v |= GPIO_LV_HPD;
	if (BOARD_LEVEL_FLASH_PROTECT() != 0u)
		v |= GPIO_LV_WP;
	if (BOARD_LEVEL_PANEL_VCC() != 0u)
		v |= GPIO_LV_VCC;
	if (BOARD_LEVEL_BL_EN() != 0u)
		v |= GPIO_LV_BL;
	if (BOARD_LEVEL_AMP_MUTE() != 0u)
		v |= GPIO_LV_MUTE;
	if (BOARD_LEVEL_VBUS_SW() != 0u)
		v |= GPIO_LV_VBUS;
	return v;
}
