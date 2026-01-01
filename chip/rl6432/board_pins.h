/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The pins that an image drives on a board with an RL6432; which pins they are and which level
 * means on is in hw/boards/<board>.conf (board_gen.h): the hot plug of the HDMI input, and in the
 * panel look (loader/first_look.c) the supply of the chip's power group A, the panel's supply and
 * the enable of its backlight. Only the light look (make first LIGHT=1) switches the backlight on;
 * a reset makes both pins inputs, and the panel has no supply then.
 *
 * The full firmware switches the panel's supply and the backlight's enable (svc/svc_panel.c, with
 * the times of panel_profile.c); the brightness is a PWM of the chip (hal/bl_hw.c). An image
 * made with DARK=1 (BOARD_LIGHT_DARK) does all of it but the enable: a bench can stop and restart
 * it at any time without taking the supply from a lit backlight.
 */
#ifndef SILMA_CHIP_RL6432_BOARD_PINS_H
#define SILMA_CHIP_RL6432_BOARD_PINS_H

#include "chip_fields.h"
#include "hal/reg.h"
#include "board_gen.h"
#include "bl_pwm_cfg.h"
#include "lib/hdmi2_image.h"

#ifndef BOARD_LIGHT_DARK
#define BOARD_LIGHT_DARK 0 /* 1: an image that leaves the light off (make trial DARK=1) */
#endif

#if defined(SILMA_FIRST_LIGHT) || !defined(SILMA_FIRST)
#define BOARD_LIGHTS 1 /* the crash paths switch the backlight off */
#else
#define BOARD_LIGHTS 0
#endif

/**
 * gpio_backlight_off() - the backlight off on the crash and watchdog paths
 *
 * Nothing to do in an image that never switches it on.
 *
 * Context: any.
 */
inline void gpio_backlight_off(void)
{
	if (BOARD_LIGHTS)
		reg_wr(BOARD_PIN_BL_EN_REG, BOARD_PIN_BL_EN_OFF);
}

/**
 * gpio_hotplug_show() - the HDMI source sees a display
 *
 * The level comes before the function, so the pin starts at it. The board's file says how it is
 * driven: open drain where an inverting transistor holds a released pin near 0 V.
 *
 * Context: main context, after the EDID is served.
 */
inline void gpio_hotplug_show(void)
{
	reg_wr(BOARD_PIN_HDMI_HPD_REG, BOARD_PIN_HDMI_HPD_ON);
	reg_wr(BOARD_PIN_HDMI_HPD_FN_REG, BOARD_PIN_HDMI_HPD_FN);
}

#if defined(SILMA_FIRST_INPUT) || !defined(SILMA_FIRST)
/**
 * gpio_hotplug_hide() - the HDMI source sees no display
 *
 * Context: main context, after gpio_hotplug_show(), which ends it.
 */
inline void gpio_hotplug_hide(void)
{
	reg_wr(BOARD_PIN_HDMI_HPD_REG, BOARD_PIN_HDMI_HPD_OFF);
}
#endif

#if HDMI2_IMAGE
#ifdef BOARD_PIN_HDMI_HPD2_BIT
#include "chip_sfr.h"
#define HOTPLUG2_LEVEL(v) ((void)(BOARD_PIN_HDMI_HPD2_BIT = (v)))
#else
#define HOTPLUG2_LEVEL(v) reg_wr(BOARD_PIN_HDMI_HPD2_REG, (v))
#endif

/**
 * gpio_hotplug2_show() - the source at the second HDMI connector sees a display
 *
 * As gpio_hotplug_show(). Context: main context, after ddc_second_edid().
 */
inline void gpio_hotplug2_show(void)
{
	HOTPLUG2_LEVEL(BOARD_PIN_HDMI_HPD2_ON);
	reg_wr(BOARD_PIN_HDMI_HPD2_FN_REG, BOARD_PIN_HDMI_HPD2_FN);
}

/**
 * gpio_hotplug2_hide() - the source at the second HDMI connector sees no display
 *
 * Context: main context.
 */
inline void gpio_hotplug2_hide(void)
{
	HOTPLUG2_LEVEL(BOARD_PIN_HDMI_HPD2_OFF);
}
#elif !defined(SILMA_FIRST)
#define gpio_hotplug2_show() ((void)0)
#define gpio_hotplug2_hide() ((void)0)
#endif

#ifdef BOARD_PIN_GA_SUPPLY_REG
/**
 * gpio_group_a_on() - supply of the chip's power group A on
 *
 * Context: main context; the group needs 10 ms, then the ready probe (spec/chip/rl6432/power.md).
 */
inline void gpio_group_a_on(void)
{
	reg_wr(BOARD_PIN_GA_SUPPLY_REG, BOARD_PIN_GA_SUPPLY_ON);
	reg_wr(BOARD_PIN_GA_SUPPLY_FN_REG, BOARD_PIN_GA_SUPPLY_FN);
}

#ifndef SILMA_FIRST
/**
 * gpio_group_a_off() - supply of the chip's power group A off
 *
 * Context: main context; the group is isolated and nothing uses it (pwr_group_down()).
 */
inline void gpio_group_a_off(void)
{
	reg_wr(BOARD_PIN_GA_SUPPLY_REG, BOARD_PIN_GA_SUPPLY_OFF);
}
#endif
#endif

#ifndef SILMA_FIRST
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
	reg_wr(BOARD_PIN_BL_EN_FN_REG, BOARD_PIN_BL_EN_FN);
	reg_wr(BOARD_PIN_PANEL_VCC_FN_REG, BOARD_PIN_PANEL_VCC_FN);
}
#endif

/**
 * gpio_panel_bl_off() - the backlight enable off
 *
 * Context: main context.
 */
inline void gpio_panel_bl_off(void)
{
	reg_wr(BOARD_PIN_BL_EN_REG, BOARD_PIN_BL_EN_OFF);
	reg_wr(BOARD_PIN_BL_EN_FN_REG, BOARD_PIN_BL_EN_FN);
}

#ifdef SILMA_FIRST_LIGHT
/**
 * gpio_panel_bl_on() - the backlight on
 *
 * Context: main context, video in sync for 200 ms and the brightness PWM running.
 */
inline void gpio_panel_bl_on(void)
{
	reg_wr(BOARD_PIN_BL_EN_REG, BOARD_PIN_BL_EN_ON);
}
#endif

/**
 * gpio_panel_vcc_off() - the panel's supply off
 *
 * Context: main context, after gpio_panel_bl_off().
 */
inline void gpio_panel_vcc_off(void)
{
	reg_wr(BOARD_PIN_PANEL_VCC_REG, BOARD_PIN_PANEL_VCC_OFF);
	reg_wr(BOARD_PIN_PANEL_VCC_FN_REG, BOARD_PIN_PANEL_VCC_FN);
}

#ifndef SILMA_FIRST
/**
 * gpio_backlight_on() - the backlight on; nothing in an image made with DARK=1
 *
 * Context: main context, video in sync for 200 ms and the brightness PWM running.
 */
inline void gpio_backlight_on(void)
{
	if (!BOARD_LIGHT_DARK)
		reg_wr(BOARD_PIN_BL_EN_REG, BOARD_PIN_BL_EN_ON);
}

/**
 * gpio_bl_pwm_pin() - the brightness PWM on its pin
 *
 * Context: main context, the PWM set up and running.
 */
inline void gpio_bl_pwm_pin(void)
{
	reg_wr(BOARD_PIN_BL_PWM_FN_REG, BOARD_PIN_BL_PWM_FN);
}

/**
 * gpio_bl_pwm_release() - that pin an input again, as a reset leaves it
 *
 * Context: main context, the backlight's enable off for 10 ms.
 */
inline void gpio_bl_pwm_release(void)
{
	reg_wr(BOARD_PIN_BL_PWM_FN_REG, BOARD_PIN_BL_PWM_FN_INPUT);
}
#endif

/**
 * gpio_panel_vcc_on() - the panel's supply on
 *
 * Context: main context, at least 600 ms after gpio_panel_vcc_off().
 */
inline void gpio_panel_vcc_on(void)
{
	reg_wr(BOARD_PIN_PANEL_VCC_REG, BOARD_PIN_PANEL_VCC_ON);
}

#endif /* SILMA_CHIP_RL6432_BOARD_PINS_H */
