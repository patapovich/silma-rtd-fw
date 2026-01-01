// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * 32-bit long division on the operands at the start of the work arena, see lib/long_div.h. Every
 * value lives in the operand struct (XDATA): SDCC spills a local that lives across the loop to
 * internal RAM (design:memory-map); a member costs no internal RAM byte.
 */
#include "lib/long_div.h"

#define BYTE_BITS 8u /* (C type): bits of a byte (a shift made with moves) */

void long_div(void)
{
	LDIV.q = UINT32_MAX; /* a zero divisor ends at once, as the library divide */
	if (!LDIV.d)
		return;
	LDIV.q = 0u;
	LDIV.k = 0u;
	/* divisor up to the dividend's top bit: whole bytes first (byte moves), then single bits */
	LDIV.h = LDIV.n >> 1;
	while (LDIV.d <= (LDIV.h >> BYTE_BITS)) {
		LDIV.d <<= BYTE_BITS;
		LDIV.k += BYTE_BITS;
	}
	while (LDIV.d <= LDIV.h) {
		LDIV.d <<= 1;
		LDIV.k++;
	}
	for (;;) {
		LDIV.q <<= 1;
		if (LDIV.n >= LDIV.d) {
			LDIV.n -= LDIV.d;
			LDIV.q |= 1u;
		}
		if (!LDIV.k)
			return;
		LDIV.d >>= 1;
		LDIV.k--;
	}
}

void long_div_far(void) BANKED
{
	long_div();
}
