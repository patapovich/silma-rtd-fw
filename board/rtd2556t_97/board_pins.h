/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The pins of the RTD2556T 9.7 inch board that an image drives (spec/board/rtd2556t_97_pins.tsv):
 * the hot plug of the HDMI input, and in the panel look (loader/first_look.c) the supply of the
 * chip's power group A, the panel's supply and the enable of its backlight. Only the light look
 * (make first LIGHT=1) switches the backlight on; a reset makes both pins inputs, and the panel has
 * no supply then.
 *
 * The full firmware switches the panel's supply and the backlight's enable (svc/svc_panel.c, with
 * the times of panel/lp097qx1_rl6432.c); the brightness is PWM5 on P6.5 (hal/bl_hw.c). An image
 * made with DARK=1 (BOARD_LIGHT_DARK) does all of it but the enable: a bench can stop and restart
 * it at any time without taking the supply from a lit backlight.
 */
#ifndef SILMA_BOARD_RTD2556T_97_BOARD_PINS_H
#define SILMA_BOARD_RTD2556T_97_BOARD_PINS_H

#include "chip_fields.h"
#include "hal/reg.h"

/*
 * The brightness of the full firmware (hal/bl_hw.c): PWM5 on P6.5, the enable is P6.4. The pin
 * high is dark: the duty register of the factory firmware runs against its brightness value
 *, and a board of the same chip and pins is at full light with a duty of 0
 * (@f578296)
 */
#define BOARD_BL_PWM_CH      PWM5 /* channel, and the two that share its registers (hal/pwm.h) */
#define BOARD_BL_PWM_PAIR    PWM45
#define BOARD_BL_PWM_PLAIN() pwm5_plain()
#define BOARD_BL_PWM_DARK()  pwm_level_high(BOARD_BL_PWM_CH)
/*
 * spec/backlight.md "Hardware PWM": the crystal / 4096 = 3496 Hz, the highest a 12-bit duty
 * gets from the crystal, 4.4 Hz from a multiple of a frame rate (BLD.DARK)
 */
#define BOARD_BL_PWM_DIV2 0u
/* the same: 98 of 4096 counts, 2.4 % of full light, as the first board at 0 % */
#define BOARD_BL_PWM_ON_MIN 98u
/*
 * BLD.DARK: a dim light has a longer period, never a shorter pulse than this.
 * 1470 counts of the crystal = 103 us, the pulse 0 % had at 233 Hz: what the LED driver of
 * this board makes of a shorter one is not known (OF-BL-DRIVER)
 */
#define BOARD_BL_PWM_PULSE 1470u
/*
 * spec/backlight.md "Hardware PWM": the dividers of the crystal, rising, whose frequency is
 * 3.5 Hz or more from every multiple of 24, 25 and 30 Hz: 3496, 1165, 583, 437, 318 and 233 Hz
 */
#define BOARD_BL_PWM_DIVS { 1u, 3u, 6u, 8u, 11u, 15u }

#ifndef BOARD_LIGHT_DARK
#define BOARD_LIGHT_DARK 0 /* 1: an image that leaves the light off (make trial DARK=1) */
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

#ifndef SILMA_FIRST
/**
 * gpio_backlight_on() - the backlight on (P6.4 = 0); nothing in an image made with DARK=1
 *
 * Context: main context, video in sync for 200 ms and the brightness PWM running.
 */
inline void gpio_backlight_on(void)
{
	if (!BOARD_LIGHT_DARK)
		reg_wr(MCU_FE14_REG, MCU_FE14_LEVEL_LOW);
}

/**
 * gpio_bl_pwm_pin() - the brightness PWM on its pin (P6.5 = PWM5, push-pull)
 *
 * Context: main context, the PWM set up and running.
 */
inline void gpio_bl_pwm_pin(void)
{
	reg_wr(P10_25_REG, P10_25_FN_PWM5);
}

/**
 * gpio_bl_pwm_release() - P6.5 an input again, as a reset leaves it
 *
 * Context: main context, the backlight's enable off for 10 ms.
 */
inline void gpio_bl_pwm_release(void)
{
	reg_wr(P10_25_REG, P10_25_FN_INPUT);
}
#endif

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
