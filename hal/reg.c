// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Multi-byte register access: byte by byte, most significant byte at the lowest address (coding
 * rule 3).
 */
#include "hal/reg.h"

void reg_wr16be(uint16_t a, uint16_t v)
{
	uint8_t hi = HI8(v);
	uint8_t lo = LO8(v);

	REG8(a) = hi;
	REG8(a + 1u) = lo;
}

uint16_t reg_rd16be(uint16_t a)
{
	uint8_t hi = REG8(a);
	uint8_t lo = REG8(a + 1u);

	return U16(hi, lo);
}
