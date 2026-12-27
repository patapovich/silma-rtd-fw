/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Software PWM of the green LED (spec/led.md "Green LED", design:led-soft-pwm, BL-155 part 2):
 * LED2 (pin 46, FE0F, lit by a low pin) has no PWM pin function, so the 1 ms kernel tick switches
 * the pin: lit at slot 0 of a period of p slots, dark at slot n. This driver is the only main
 * context writer of the three bytes (kernel/kshared.h k_led_p / k_led_n / k_led_s) and, while
 * p != 0, of FE0F; it writes them with all interrupts masked for a few instructions (never Timer2
 * alone: spec/watchdog.md "main loop and Timer2"). Core test 11 is its bench proof
 * (spec/core_test.md); every image links it: the LED service dims the green LED by it
 * (spec/led_menu.md).
 */
#ifndef SILMA_HAL_LED_SOFT_H
#define SILMA_HAL_LED_SOFT_H

#include "port/compiler.h"

#ifndef SILMA_DEBUG
#define SILMA_DEBUG 0 /* DEBUG build: set by the Makefile */
#endif
#ifndef SILMA_LAB
#define SILMA_LAB 0 /* LAB build: set by the Makefile */
#endif
#ifndef SILMA_DP
#define SILMA_DP 0 /* DP build: set by the Makefile */
#endif

/*
 * the builds that link hal/led_soft.c (spec/build/modules.tsv; the board's second LED has no PWM
 * pin, spec/led_menu.md "Swap and the pins"). The Timer2 handler, the LED pin writer gpio_leds()
 * of the board and the erase callers test it as a constant, so a board without such an LED (its
 * module list lacks the driver: SILMA_NO_LEDS) carries no slot code. A first image (spec/first.md)
 * writes no pin at all
 */
#if defined(SILMA_FIRST) || defined(SILMA_NO_LEDS)
#define LED_SOFT_IMAGE 0
#else
#define LED_SOFT_IMAGE 1
#endif

#if LED_SOFT_IMAGE
#include "chip_fields.h"
#include "board_gen.h" /* the LED pins, spec/board/<board>_pins.tsv roles led1 and led2 */
#endif

/*
 * the red LED has no PWM (BACKLIGHT=hw-pwm: the backlight has PWM0, spec/led.md "Red LED without
 * PWM0", or no LED pin has a PWM function, spec/led.md "The RTD2556T board"): both LEDs take the
 * slots, at one light, on the pins led_soft_pins() names
 */
#if LED_SOFT_IMAGE && defined(SILMA_LED1_SOFT)
#define LED_SOFT_RED 1
#else
#define LED_SOFT_RED 0
#endif

/* the LEDs that led_soft_pins names */
#define LED_SOFT_PIN_RED   0x01u
#define LED_SOFT_PIN_GREEN 0x02u

/*
 * spec/led.md "Slots, levels and frequency": the longest period in slots of one tick
 * (1.00012 ms at the RUN clock) that keeps the 200 Hz floor of BL-155: 5 slots = 199.98 Hz
 */
#define LED_SOFT_P_MAX 5u
/* a period needs a lit and a dark slot */
#define LED_SOFT_P_MIN 2u
/* the slot after slot 0, where a new period goes on after the driver wrote slot 0 */
#define LED_SOFT_S1 1u
/* spec/led.md: the periods of the levels, each with one lit slot (n = 1) */
#define LED_SOFT_P50 2u /* 50 %, 500 Hz */
#define LED_SOFT_P25 4u /* 25 %, 250 Hz */
#define LED_SOFT_P20 5u /* 20 %, 200 Hz: the lowest level */
/* spec/led.md: the 10 % level would need 10 slots (100 Hz): refused */
#define LED_SOFT_P10 10u
/* spec/led.md: the lit slots of every level */
#define LED_SOFT_N1 1u

/* the lit and the dark part of a period: the pins of the driver and of the slots */
#if LED_SOFT_RED
#define led_soft_pin(pin, reg, low, high) \
	reg_wr(reg, (uint8_t)((k_led_pins & (pin)) != 0u ? (low) : (high)))
#define led_soft_lit()                                                                  \
	do {                                                                            \
		led_soft_pin(LED_SOFT_PIN_RED, BOARD_PIN_LED1_REG, BOARD_PIN_LED1_ON,   \
			     BOARD_PIN_LED1_OFF);                                       \
		led_soft_pin(LED_SOFT_PIN_GREEN, BOARD_PIN_LED2_REG, BOARD_PIN_LED2_ON, \
			     BOARD_PIN_LED2_OFF);                                       \
	} while (0)
#define led_soft_dark()                                         \
	do {                                                    \
		reg_wr(BOARD_PIN_LED1_REG, BOARD_PIN_LED1_OFF); \
		reg_wr(BOARD_PIN_LED2_REG, BOARD_PIN_LED2_OFF); \
	} while (0)
#else
#define led_soft_lit()  reg_wr(BOARD_PIN_LED2_REG, BOARD_PIN_LED2_ON)
#define led_soft_dark() reg_wr(BOARD_PIN_LED2_REG, BOARD_PIN_LED2_OFF)
#endif

/*
 * the slot work of one tick while k_led_p != 0 (kernel/isr_timer2.c; the host test runs the same
 * text): lit at slot 0, dark at slot n, no other write, no call
 */
#if LED_SOFT_IMAGE
#define LED_SOFT_SLOT()                      \
	do {                                 \
		if (k_led_s == 0u)           \
			led_soft_lit();      \
		else if (k_led_s == k_led_n) \
			led_soft_dark();     \
		if (++k_led_s == k_led_p)    \
			k_led_s = 0u;        \
	} while (0)
#else
#define LED_SOFT_SLOT() ((void)0)
#endif

/**
 * led_soft_pins() - the LEDs the next led_soft_set() lights; the others are dark from then on
 * @pins: LED_SOFT_PIN_RED, LED_SOFT_PIN_GREEN, both or 0
 *
 * Only where the red LED has no PWM of its own (LED_SOFT_RED); else the driver has the green one
 * alone. A tick between the two calls can show the light before on the new pins, for one slot.
 * Context: main only.
 */
#if LED_SOFT_RED
#define led_soft_pins(pins) ((void)(k_led_pins = (uint8_t)(pins)))
#else
#define led_soft_pins(pins) ((void)(pins))
#endif

#if LED_SOFT_IMAGE
/**
 * led_soft_set() - set the green LED to a steady level or a software PWM level
 * @n: lit slots of the period (1 .. @p - 1); with @p = 0 the steady level: 0 dark, else lit
 * @p: period in slots (2 .. LED_SOFT_P_MAX), 0 = steady (no slot work)
 *
 * Interrupts masked: the bytes, the slot counter and the pin of slot 0 (a steady level stops the
 * slots before its pin write); interrupts back as they were. A period of 1 or above LED_SOFT_P_MAX
 * (the 200 Hz floor) or an @n outside the period is refused and changes nothing. Context: main
 * only. Return: E_OK, or E_ARG.
 */
uint8_t led_soft_set(uint8_t n, uint8_t p);

/**
 * led_soft_erase_begin() - before a flash erase: the slots held, a dimmed LED dark
 *
 * An erase stalls the core 45-300 ms (flash/README.md FL.STALL) with the pin as it is; the slot
 * work stops with the tick, so a lit pin would show bright for the stall. The period is kept and
 * set to 0 (the handler leaves the pin alone), the pin goes dark; Timer2 stays enabled (the
 * watchdog's halt evidence, spec/watchdog.md). Call right before the erase command;
 * led_soft_erase_end() right after it.
 * Context: main only.
 */
void led_soft_erase_begin(void);

/**
 * led_soft_erase_end() - after the erase command: the held period back
 *
 * The slots go on from their count; the pin stays dark until the next slot 0.
 * Context: main only, after led_soft_erase_begin().
 */
void led_soft_erase_end(void);
#else
/*
 * the images without the software PWM: no slot work to stop around an erase (macros, not empty
 * inline functions, which SDCC emits in every file that includes this header)
 */
#define led_soft_set(n, p)     ((void)(n), (void)(p))
#define led_soft_erase_begin() ((void)0)
#define led_soft_erase_end()   ((void)0)
#endif

#endif /* SILMA_HAL_LED_SOFT_H */
