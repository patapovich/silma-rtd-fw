/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef SILMA_HAL_GPIO_H
#define SILMA_HAL_GPIO_H

#include "port/compiler.h"
#include "chip_fields.h"
#include "hal/reg.h"

/**
 * gpio_safe_init() - set the safe pin values first, then the pin functions (phase 02)
 *
 * Source: spec/seq/gpio_safe.tsv.
 * Context: boot, main context.
 */
void gpio_safe_init(void);

/**
 * gpio_leds() - set the two status LEDs, LED2 (FE0F) then LED1 (FE0E), whole-byte writes
 * @led2: 0 = on
 * @led1: 0 = on
 *
 * While the green LED's software PWM runs (hal/led_soft.h, k_led_p != 0) LED2 is left to its
 * driver and only LED1 is written.
 * Context: main context.
 */
void gpio_leds(uint8_t led2, uint8_t led1);

/**
 * gpio_pin_levels() - read the pin byte of the status block
 *
 * Bit 0 FE05, 1 FE04, 2 FE02, 3 FE21, 4 FE23, 5 FE24, 6 pin 23 (P3.7).
 * Context: main context.
 * Return: the pin levels, one bit per pin.
 */
uint8_t gpio_pin_levels(void);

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

#endif /* SILMA_HAL_GPIO_H */
