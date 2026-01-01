/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The panel's pins on PCB800869 (spec/board/pcb800869_pins.tsv, pins 78 and 79). hal/gpio.h
 * includes this file by its plain name, so the board's include path picks the pins at build time.
 */
#ifndef SILMA_BOARD_PCB800869_BOARD_PINS_H
#define SILMA_BOARD_PCB800869_BOARD_PINS_H

#include "chip_fields.h"
#include "hal/reg.h"

/*
 * Panel pins (rule M1A.BL.FIRST: backlight off before VCC; callers keep the order). Plain C99
 * inline: the callers get the single store, no call, no body in the image.
 */
/**
 * gpio_panel_vcc_on() - panel VCC on (pin 78, FE21 = 1)
 *
 * Context: main context.
 */
inline void gpio_panel_vcc_on(void)
{
	reg_wr(SYS_PIN_PANEL_VCC_REG, SYS_PIN_PANEL_VCC_PORT81_PIN_REG_HIGH);
}

/**
 * gpio_panel_vcc_off() - panel VCC off (pin 78, FE21 = 0)
 *
 * Context: main context.
 */
inline void gpio_panel_vcc_off(void)
{
	reg_wr(SYS_PIN_PANEL_VCC_REG, SYS_PIN_PANEL_VCC_PORT81_PIN_REG_LOW);
}

/**
 * gpio_backlight_on() - backlight enable on (FE23 = 0, the pin is active low)
 *
 * Context: main context; the Timer1 handler while the DEBUG backlight PWM runs.
 */
inline void gpio_backlight_on(void)
{
	reg_wr(SYS_PIN_BL_EN_REG, SYS_PIN_BL_EN_PORT83_PIN_REG_LOW);
}

/**
 * gpio_backlight_off() - backlight enable off (FE23 = 1, the pin is active low)
 *
 * Context: main context; the Timer1 handler while the DEBUG backlight PWM runs.
 */
inline void gpio_backlight_off(void)
{
	reg_wr(SYS_PIN_BL_EN_REG, SYS_PIN_BL_EN_PORT83_PIN_REG_HIGH);
}

/**
 * gpio_hotplug_show() - nothing: the full images drive the hot plug of this board, not a first one
 *
 * Context: main context.
 */
inline void gpio_hotplug_show(void)
{
}

#endif /* SILMA_BOARD_PCB800869_BOARD_PINS_H */
