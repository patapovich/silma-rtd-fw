// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Busy-wait calibration against Timer2 (seq/timer2.tsv step 12,
 * seq/clock_run.tsv the recalibration).
 */
#include "chip_sfr.h"
#include "hal/delay.h"
#include "kernel/kshared.h"
#include "kernel/k.h"

volatile uint16_t DATA hal_loops5;

#define CAL_LOOPS 256u /* about 0.2 ms at 14.318 MHz, well under one Timer2 period */

static uint16_t t2_read(void)
{
	uint8_t hi = TH2;
	uint8_t lo = TL2;

	/* cppcheck-suppress knownConditionTrueFalse ; TH2 is a volatile SFR, read again */
	if (TH2 != hi) { /* the low byte wrapped between the reads */
		hi = TH2;
		lo = TL2;
	}
	return U16(hi, lo);
}

#ifndef SILMA_FIRST /* a first image stays on the crystal (spec/first.md) */
/* EA by hand: __critical takes a RAM bit, and a DP image has none left */
void hal_loops5_set(uint16_t loops)
{
	EA = 0;
	hal_loops5 = loops;
	EA = 1;
}
#endif

void hal_delay_cal(uint16_t period)
{
	uint16_t t0;
	uint16_t t1;
	uint16_t delta;
	uint32_t num;
	uint32_t den;
	uint32_t loops;

	__critical {
		t0 = t2_read();
		hal_spin(CAL_LOOPS);
		t1 = t2_read();
	}
	delta = (uint16_t)(t1 - t0);
	if (t1 < t0) {
		/* one reload in between: counts run reload..0xFFFF */
		delta = (uint16_t)(delta + period);
	}
	if (delta == 0u)
		delta = 1u;
	/*
	 * Timer2 counts per 5 us = period (1 ms) / HAL_SPIN5_PER_MS; loops per count = CAL_LOOPS /
	 * delta; round up
	 */
	num = (uint32_t)CAL_LOOPS * (uint32_t)period;
	den = (uint32_t)HAL_SPIN5_PER_MS * (uint32_t)delta;
	loops = (num + den - 1u) / den;
	if (loops == 0u)
		loops = 1u;
	if (loops > U16_MAX)
		loops = U16_MAX;
	__critical {
		hal_loops5 = (uint16_t)loops;
	}
	st_put16(ST_LOOPS5, (uint16_t)loops);
}

void hal_delay_5us(uint8_t n)
{
	while (n != 0u) {
		hal_spin(hal_loops5);
		n--;
	}
}
