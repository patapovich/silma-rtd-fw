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

#if defined(SILMA_BL_HW) && SILMA_BL_HW
/*
 * An image with BACKLIGHT=hw-pwm, for a board with the wire of spec/backlight.md "Board mod": PWM0
 * on pin 80 pulls the enable input of the boost converter low for the dark part of a period, BL_EN
 * still switches the light. Without the wire the light is always full.
 */
#define BOARD_BL_PWM_CH      PWM0 /* channel, and the two that share its registers (hal/pwm.h) */
#define BOARD_BL_PWM_PAIR    PWM01
#define BOARD_BL_PWM_PLAIN() pwm0_plain()
#define BOARD_BL_PWM_DARK()  pwm_level_low(BOARD_BL_PWM_CH)
/*
 * spec/backlight.md "Hardware PWM": the crystal / 11 / 4096 = 318 Hz, the frequency of the
 * software PWM at 0 %, which gave steady light with its shortest pulse
 */
#define BOARD_BL_PWM_DIV2 10u
/* the shortest pulse of steady light, 75 us: 98 of 4096 counts, 2.4 % of full light
 */
#define BOARD_BL_PWM_ON_MIN 98u

/*
 * The PWM on its pin, and the pin an input again as a reset leaves it (main context; the first with
 * the PWM set up and running, the second with the backlight's enable off for 10 ms). Open drain,
 * never push-pull: the net behind the wire has a pull-up to 5 V. Macros, so that only the driver
 * names the pin function, which is this chip's (gate chipcompile)
 */
#define gpio_bl_pwm_pin()     reg_wr(SYS_PINFN_BL_PWM_REG, SYS_PINFN_BL_PWM_FN_PWM0_OPEN_DRAIN)
#define gpio_bl_pwm_release() reg_wr(SYS_PINFN_BL_PWM_REG, SYS_PINFN_BL_PWM_FN_INPUT)
#endif

/**
 * gpio_hotplug_show() - nothing: the full images drive the hot plug of this board, not a first one
 *
 * Context: main context.
 */
inline void gpio_hotplug_show(void)
{
}

#endif /* SILMA_BOARD_PCB800869_BOARD_PINS_H */
