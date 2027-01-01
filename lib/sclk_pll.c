// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Charge pump code of the stream clock generator's PLL (lib/sclk_pll.h): a fixed line through the
 * factory firmware's codes, from M and the VCO's gain at each calibration code. It gives every code
 * read from the factory for both users: a DP stream at every M of its range, 19 to 45
 *, and the deep colour modes.
 */
#include "lib/sclk_pll.h"

/* the gain in 256ths of a step: by the calibration code, for the TMDS clock another one at code 0
 */
#define GAIN_TMDS0 112u
#define GAIN_MAX   65u
#define GAIN_CAL2  46u
#define GAIN_CAL3  37u

static const uint8_t CODE gain[] = {
	GAIN_MAX,   GAIN_MAX, GAIN_CAL2, GAIN_CAL3, /* SCLK_PUMP_LINK */
	GAIN_TMDS0, GAIN_MAX, GAIN_CAL2, GAIN_CAL2, /* SCLK_PUMP_TMDS: code 3 not seen, as 2 */
};

#define PUMP_SHIFT 8u
#define PUMP_MUL   4u
#define PUMP_SUB   5u
#define PUMP_DIV   10u
#define PUMP_MAX   ((1u << 3) - 1u) /* three bits */

uint8_t sclk_pump(uint8_t m, uint8_t at) BANKED
{
	m = (uint8_t)((uint16_t)((uint16_t)(m + SCLK_CODE_LESS) * gain[at]) >> PUMP_SHIFT);
	m = (uint8_t)(m * PUMP_MUL);
	if (m < PUMP_SUB)
		return 0u;
	m = (uint8_t)((uint8_t)(m - PUMP_SUB) / PUMP_DIV);
	return m > PUMP_MAX ? PUMP_MAX : m;
}
