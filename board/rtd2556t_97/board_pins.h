/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The pins of the RTD2556T 9.7 inch board that an image drives (spec/board/rtd2556t_97_pins.tsv):
 * the hot plug of the HDMI input, and in the panel look (loader/first_look.c) the panel's supply
 * and the enable of its backlight. No image switches the backlight on, so the crash and reset paths
 * have none to switch off; a reset makes both pins inputs, and the panel has no supply then
 *.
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

/**
 * gpio_panel_bl_off() - the backlight enable released (P6.4 = 1, open drain, active low)
 *
 * Context: main context.
 */
inline void gpio_panel_bl_off(void)
{
	reg_wr(MCU_FE14_REG, MCU_FE14_LEVEL_HIGH);
	reg_wr(P10_24_REG, P10_24_FN_OPEN_DRAIN);
}

/**
 * gpio_panel_vcc_off() - the panel's supply off (P6.2 = 1, push-pull, active low)
 *
 * Context: main context, after gpio_panel_bl_off().
 */
inline void gpio_panel_vcc_off(void)
{
	reg_wr(MCU_FE12_REG, MCU_FE12_LEVEL_HIGH);
	reg_wr(P10_22_REG, P10_22_FN_PUSH_PULL);
}

/**
 * gpio_panel_vcc_on() - the panel's supply on (P6.2 = 0)
 *
 * Context: main context, at least 600 ms after gpio_panel_vcc_off().
 */
inline void gpio_panel_vcc_on(void)
{
	reg_wr(MCU_FE12_REG, MCU_FE12_LEVEL_LOW);
}

#endif /* SILMA_BOARD_RTD2556T_97_BOARD_PINS_H */
