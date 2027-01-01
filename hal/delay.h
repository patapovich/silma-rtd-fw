/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Busy waits (design:hal). Delays are minimums. The loop count per 5 us is calibrated against
 * Timer2 after the Timer2 start and after every MCU clock change (code runs from SPI flash through
 * the cache, so the speed of a loop is measured, not assumed). Waits of 50 us and longer use the
 * kernel timers.
 */
#ifndef SILMA_HAL_DELAY_H
#define SILMA_HAL_DELAY_H

#include "port/compiler.h"

/**
 * hal_spin() - run @n iterations of a fixed loop (hal/spin.s)
 * @n: number of iterations, 0 returns at once
 *
 * Registers only, no RAM. Context: any, the reset paths of the handlers included.
 */
void hal_spin(uint16_t n);
/* loop count per 5 us (written by hal_delay_cal and hal_loops5_set, read by the reset paths) */
extern volatile uint16_t DATA hal_loops5;

/**
 * hal_loops5_set() - write the loop count per 5 us
 * @loops: the count for the MCU clock in force
 *
 * In one piece: the reset paths of the handlers read it. Context: main, interrupts on.
 */
void hal_loops5_set(uint16_t loops);

/**
 * hal_delay_cal() - calibrate the busy-wait loop of hal_delay_5us() against Timer2
 * @period: Timer2 counts per tick (0x10000 - reload)
 *
 * Interrupts are off for under 1 ms.
 * Context: boot, main context, Timer2 running.
 */
void hal_delay_cal(uint16_t period);

/**
 * hal_delay_5us() - busy-wait at least @n x 5 us
 * @n: number of 5 us units
 *
 * Context: any context; calibrated by hal_delay_cal() first.
 */
void hal_delay_5us(uint8_t n);

#define HAL_DELAY_STEP_US 5u /* resolution of hal_delay_5us */
/* hal_spin(hal_loops5) passes in one millisecond: 1000 us / HAL_DELAY_STEP_US */
#define HAL_SPIN5_PER_MS (1000u / HAL_DELAY_STEP_US)
/* compile-time check: us a multiple of 5 in 5..1275 */
#define HAL_DELAY_US_CHECK(us)                                                            \
	(0u * sizeof(char[((us) % HAL_DELAY_STEP_US == 0u && (us) >= HAL_DELAY_STEP_US && \
			   (us) <= U8_MAX * HAL_DELAY_STEP_US) ?                          \
				  1 :                                                     \
				  -1]))
/*
 * hal_delay_us() - busy wait of at least us microseconds (constant; same code as
 * hal_delay_5us(us / 5)). Context: any.
 */
#define hal_delay_us(us) hal_delay_5us((uint8_t)((us) / HAL_DELAY_STEP_US + HAL_DELAY_US_CHECK(us)))
/*
 * hal_delay_us_rt() - busy wait of at least us microseconds for a run-time value (0..251, rounded
 * up to the 5 us step). Context: any.
 */
#define hal_delay_us_rt(us)                                                           \
	hal_delay_5us((uint8_t)((uint8_t)((us) + (uint8_t)(HAL_DELAY_STEP_US - 1u)) / \
				HAL_DELAY_STEP_US))

#endif /* SILMA_HAL_DELAY_H */
