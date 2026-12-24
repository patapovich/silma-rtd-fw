/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The pins of the RTD2556T 9.7 inch board that an image drives (spec/board/rtd2556t_97_pins.tsv):
 * the hot plug of the HDMI input. The pins of the panel's supply and of its backlight stay as the
 * reset left them, so the crash and reset paths have no backlight to switch off.
 */
#ifndef SILMA_BOARD_RTD2556T_97_BOARD_PINS_H
#define SILMA_BOARD_RTD2556T_97_BOARD_PINS_H

#include "chip_fields.h"
#include "hal/reg.h"

/**
 * gpio_backlight_off() - nothing to do: no image of this board switches the backlight on
 *
 * Context: any.
 */
inline void gpio_backlight_off(void)
{
}

/**
 * gpio_hotplug_show() - the HDMI source sees a display (P8.3 low; the line is inverted)
 *
 * The level comes before the function, so the pin starts at it. Open drain, never push-pull: an
 * inverting transistor behind the pin holds a released pin near 0 V.
 *
 * Context: main context, after the EDID is served.
 */
inline void gpio_hotplug_show(void)
{
	reg_wr(MCU_FE23_REG, MCU_FE23_PORT83_PIN_REG_LOW);
	reg_wr(P10_33_REG, P10_33_FN_OPEN_DRAIN);
}

#endif /* SILMA_BOARD_RTD2556T_97_BOARD_PINS_H */
