// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The hot-plug line of the HDMI connector on a board with an RL6432: the pin becomes an output with
 * the first gpio_hotplug_show() (board_pins.h).
 */
#include "board.h"
#include "hal/gpio.h"

void board_hdmi_hpd(bool asserted)
{
	if (asserted)
		gpio_hotplug_show();
	else
		gpio_hotplug_hide();
}

bool board_hdmi_hpd_up(void)
{
	return reg_rd(BOARD_PIN_HDMI_HPD_REG) == BOARD_PIN_HDMI_HPD_ON;
}
