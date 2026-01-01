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

/**
 * gpio_pin_levels() - read the pin byte of the status block
 *
 * Bit 0 FE05, 1 FE04, 2 FE02, 3 FE21, 4 FE23, 5 FE24, 6 pin 23 (P3.7).
 * Context: main context.
 * Return: the pin levels, one bit per pin.
 */
uint8_t gpio_pin_levels(void);

#endif /* SILMA_HAL_GPIO_H */
