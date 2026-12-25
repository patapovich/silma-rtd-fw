// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Pins of the RTD2556T 9.7 inch board (hal/gpio.h): only those a first image has driven
 * (spec/board/rtd2556t_97.md). The LEDs, the +5 V detect and the levels of the status byte wait for
 * the first run of the full firmware on the board (BL-445).
 */
#include "hal/gpio.h"

void gpio_safe_init(void)
{
	/* backlight off before the supply (rule M1A.BL.FIRST) */
	gpio_panel_bl_off();
	gpio_panel_vcc_off();
}

void gpio_leds(uint8_t led2, uint8_t led1)
{
	(void)led2;
	(void)led1;
}

uint8_t gpio_pin_levels(void)
{
	return 0u;
}
