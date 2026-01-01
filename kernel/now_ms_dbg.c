// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The kernel tick as a 32-bit ms number for the debug views (HR2 black time, glitch-rate
 * window), DEBUG builds only.
 */
#include <limits.h>

#include "kernel/k.h"

/* unit conversion (a unit, not a hardware value): microseconds in one millisecond */
#define US_PER_MS 1000u

STATIC_ASSERT(K_TICK_US == US_PER_MS, "k_now_ms() counts ticks as ms: the tick must be 1 ms");
STATIC_ASSERT(sizeof(uint32_t) == K_NOW32_BYTES, "k_now_ms() joins the four tick bytes");

uint32_t k_now_ms(void)
{
	uint8_t XDATA now[K_NOW32_BYTES];

	k_now32(now); /* big-endian: the high byte first */
	/* two 16-bit halves: a byte loop held the sum in 4 IRAM spill bytes (LAB link) */
	return ((uint32_t)U16(now[0], now[1]) << ((K_NOW32_BYTES / 2u) * CHAR_BIT)) |
	       U16(now[2], now[3]);
}
