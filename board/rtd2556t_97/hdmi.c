// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * HDMI connector of the RTD2556T 9.7 inch board: the hot-plug line to the source, P8.3 through an
 * inverting transistor (spec/board/rtd2556t_97.md).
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
	return reg_rd(MCU_FE23_REG) == MCU_FE23_PORT83_PIN_REG_LOW;
}
