/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The panel's pins on a board with an RL6492: which pins they are and which level means on is in
 * hw/boards/<board>.conf (board_gen.h). hal/gpio.h includes this file by its plain name, so the
 * chip's include path picks it at build time.
 */
#ifndef SILMA_CHIP_RL6492_BOARD_PINS_H
#define SILMA_CHIP_RL6492_BOARD_PINS_H

#include "chip_fields.h"
#include "hal/reg.h"
#include "board_gen.h"

/*
 * Panel pins (rule M1A.BL.FIRST: backlight off before VCC; callers keep the order). Plain C99
 * inline: the callers get the single store, no call, no body in the image.
 */
/**
 * gpio_panel_vcc_on() - panel supply on
 *
 * Context: main context.
 */
inline void gpio_panel_vcc_on(void)
{
	reg_wr(BOARD_PIN_PANEL_VCC_REG, BOARD_PIN_PANEL_VCC_ON);
}

/**
 * gpio_panel_vcc_off() - panel supply off
 *
 * Context: main context.
 */
inline void gpio_panel_vcc_off(void)
{
	reg_wr(BOARD_PIN_PANEL_VCC_REG, BOARD_PIN_PANEL_VCC_OFF);
}

/**
 * gpio_backlight_on() - backlight enable on
 *
 * Context: main context; the Timer1 handler while the DEBUG backlight PWM runs.
 */
inline void gpio_backlight_on(void)
{
	reg_wr(BOARD_PIN_BL_EN_REG, BOARD_PIN_BL_EN_ON);
}

/**
 * gpio_backlight_off() - backlight enable off
 *
 * Context: main context; the Timer1 handler while the DEBUG backlight PWM runs.
 */
inline void gpio_backlight_off(void)
{
	reg_wr(BOARD_PIN_BL_EN_REG, BOARD_PIN_BL_EN_OFF);
}

#if defined(SILMA_BL_HW) && SILMA_BL_HW
#include "bl_pwm_cfg.h"

/*
 * The PWM on its pin, and the pin an input again as a reset leaves it (main context; the first with
 * the PWM set up and running, the second with the backlight's enable off for 10 ms). Open drain,
 * never push-pull: the net behind the wire has a pull-up to 5 V. Macros, so that only the driver
 * names the pin function, which is this chip's (gate chipcompile)
 */
#define gpio_bl_pwm_pin()     reg_wr(BOARD_PIN_BL_PWM_FN_REG, BOARD_PIN_BL_PWM_FN)
#define gpio_bl_pwm_release() reg_wr(BOARD_PIN_BL_PWM_FN_REG, BOARD_PIN_BL_PWM_FN_INPUT)
#endif

/**
 * gpio_hotplug_show() - nothing: the full images drive the hot plug on this chip, not a first one
 *
 * Context: main context.
 */
inline void gpio_hotplug_show(void)
{
}

#endif /* SILMA_CHIP_RL6492_BOARD_PINS_H */
