/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The pins of the RTD2556T 9.7 inch board that an image drives (spec/board/rtd2556t_97_pins.tsv):
 * the hot plug of the HDMI input, and in the panel look (loader/first_look.c) the supply of the
 * chip's power group A, the panel's supply and the enable of its backlight. Only the light look
 * (make first LIGHT=1) switches the backlight on; a reset makes both pins inputs, and the panel has
 * no supply then.
 *
 * The full firmware keeps the panel dark (BOARD_PANEL_DARK): it has no transmitter and no times of
 * the panel yet, so nothing in it writes the value that switches the supply or the backlight on.
 * The never-write table of the board refuses both values (BL-446 opens them).
 */
#ifndef SILMA_BOARD_RTD2556T_97_BOARD_PINS_H
#define SILMA_BOARD_RTD2556T_97_BOARD_PINS_H

#include "chip_fields.h"
#include "hal/reg.h"

#ifndef SILMA_FIRST
#define BOARD_PANEL_DARK 1 /* gpio_panel_vcc_on() and gpio_backlight_on() write nothing */
#endif

#if defined(SILMA_FIRST_LIGHT) || !defined(SILMA_FIRST)
#define BOARD_LIGHTS 1 /* the crash paths switch the backlight off */
#else
#define BOARD_LIGHTS 0
#endif

/**
 * gpio_backlight_off() - the backlight off on the crash and watchdog paths (P6.4 = 1)
 *
 * Nothing to do in an image that never switches it on.
 *
 * Context: any.
 */
inline void gpio_backlight_off(void)
{
	if (BOARD_LIGHTS)
		reg_wr(MCU_FE14_REG, MCU_FE14_LEVEL_HIGH);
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

#if defined(SILMA_FIRST_INPUT) || !defined(SILMA_FIRST)
/**
 * gpio_hotplug_hide() - the HDMI source sees no display (P8.3 released, the line goes low)
 *
 * Context: main context, after gpio_hotplug_show(), which ends it.
 */
inline void gpio_hotplug_hide(void)
{
	reg_wr(MCU_FE23_REG, MCU_FE23_PORT83_PIN_REG_HIGH);
}
#endif

/**
 * gpio_group_a_on() - supply of the chip's power group A on (P8.0 = 1, push-pull)
 *
 * Context: main context; the group needs 10 ms, then the ready probe (spec/chip/rl6432/power.md).
 */
inline void gpio_group_a_on(void)
{
	reg_wr(MCU_FE20_REG, MCU_FE20_LEVEL_HIGH);
	reg_wr(P10_30_REG, P10_30_FN_PUSH_PULL);
}

#ifdef BOARD_PANEL_DARK
/**
 * gpio_panel_pins() - the functions of the panel's two pins again, their levels stay as they are
 *
 * Power group A feeds the function registers: written before its supply they keep nothing
 *.
 *
 * Context: main context, after a passed ready probe of the group.
 */
inline void gpio_panel_pins(void)
{
	reg_wr(P10_24_REG, P10_24_FN_OPEN_DRAIN);
	reg_wr(P10_22_REG, P10_22_FN_PUSH_PULL);
}
#endif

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

#ifdef SILMA_FIRST_LIGHT
/**
 * gpio_panel_bl_on() - the backlight on (P6.4 = 0)
 *
 * Context: main context, video in sync for 200 ms and the brightness PWM running.
 */
inline void gpio_panel_bl_on(void)
{
	reg_wr(MCU_FE14_REG, MCU_FE14_LEVEL_LOW);
}
#endif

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

#ifdef BOARD_PANEL_DARK
/**
 * gpio_panel_vcc_on() - STAND-IN: nothing, the panel's supply stays off (BOARD_PANEL_DARK)
 *
 * Context: main context.
 */
inline void gpio_panel_vcc_on(void)
{
}

/**
 * gpio_backlight_on() - STAND-IN: nothing, the backlight stays off (BOARD_PANEL_DARK)
 *
 * Context: main context.
 */
inline void gpio_backlight_on(void)
{
}
#else
/**
 * gpio_panel_vcc_on() - the panel's supply on (P6.2 = 0)
 *
 * Context: main context, at least 600 ms after gpio_panel_vcc_off().
 */
inline void gpio_panel_vcc_on(void)
{
	reg_wr(MCU_FE12_REG, MCU_FE12_LEVEL_LOW);
}
#endif

#endif /* SILMA_BOARD_RTD2556T_97_BOARD_PINS_H */
