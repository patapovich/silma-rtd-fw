// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The hot-plug lines of the HDMI connectors on a board with an RL6432: a pin becomes an output with
 * its first gpio_hotplug_show() (board_pins.h). A second connector follows the first one
 * (lib/hdmi2_image.h).
 */
#include "board.h"
#include "hal/gpio.h"

void board_hdmi_hpd(bool asserted)
{
	if (asserted) {
		gpio_hotplug_show();
		gpio_hotplug2_show();
	} else {
		gpio_hotplug_hide();
		gpio_hotplug2_hide();
	}
}

bool board_hdmi_hpd_up(void)
{
	return reg_rd(BOARD_PIN_HDMI_HPD_REG) == BOARD_PIN_HDMI_HPD_ON;
}
