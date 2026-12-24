/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef SILMA_HAL_GPIO_H
#define SILMA_HAL_GPIO_H

/*
 * The pins of the board. Which pin does what is a board fact: the functions are in
 * board/<board>/gpio.c, the panel's pin writes (gpio_panel_vcc_on() and the others) are inlines of
 * board/<board>/board_pins.h, which the include path of the build picks.
 */
#include "board_pins.h"
#include "port/compiler.h"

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

/* the bits of gpio_pin_levels(): the pin is high */
#define GPIO_LV_5V   (1u << 0u) /* HDMI +5 V (FE05) */
#define GPIO_LV_HPD  (1u << 1u) /* HDMI hot plug (FE04) */
#define GPIO_LV_WP   (1u << 2u) /* flash /WP (FE02) */
#define GPIO_LV_VCC  (1u << 3u) /* panel VCC (FE21) */
#define GPIO_LV_BL   (1u << 4u) /* backlight enable (FE23) */
#define GPIO_LV_MUTE (1u << 5u) /* amplifier mute (FE24) */
#define GPIO_LV_VBUS (1u << 6u) /* VBUS switch (pin 23, P3.7) */

/**
 * gpio_pin_levels() - read the pin byte of the status block (GPIO_LV_ bits)
 *
 * Context: main context.
 * Return: the pin levels, one bit per pin.
 */
uint8_t gpio_pin_levels(void);

#endif /* SILMA_HAL_GPIO_H */
