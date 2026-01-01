/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * 32-bit long division in shift-and-subtract steps (design:mode-policy cost): quotient and
 * remainder from one pass, only as many steps as the quotient has bits. the compiler's
 * 32-bit divide always takes 32 steps and its remainder is a second call (about 6000 + 1400
 * cycles a pair in the emulator); the long divisions of the mode policy, the display plan and the
 * fine tune take most of their service events with it.
 *
 * The operands are the first bytes of the shared work arena (lib/work_arena.h): an arena user that
 * divides puts struct long_div first in its work struct; a caller outside the arena (the fine
 * tune, the receiver's frame wait, sync width and clock rates) uses them the same way within one
 * call. Main context only. Code bank 4 (with the mode policy and the fine tune, plain calls); other
 * banks call long_div_far().
 */
#ifndef SILMA_LIB_LONG_DIV_H
#define SILMA_LIB_LONG_DIV_H

#include <stddef.h> /* offsetof */
#include "port/compiler.h"
#include "lib/work_arena.h"

/**
 * struct long_div - the operands of long_div()
 * @n: dividend, then the remainder
 * @d: divisor, the same again after the call
 * @q: quotient (UINT32_MAX for a zero divisor, as the library divide)
 * @h: half the dividend: the divisor is shifted up to it
 * @k: divisor shifts still to undo
 */
struct long_div {
	uint32_t n;
	uint32_t d;
	uint32_t q;
	uint32_t h;
	uint8_t k;
};

/* LDIV: the operands at the start of the arena (constant address, direct XDATA access) */
#define LDIV (*WORK_ARENA(struct long_div))

/* LONG_DIV_FIRST(type, member): compile error unless @member (struct long_div) is at offset 0 */
#define LONG_DIV_FIRST(type, member) \
	STATIC_ASSERT(offsetof(type, member) == 0u, "struct long_div first in the work struct")

/**
 * long_div() - LDIV.q = LDIV.n / LDIV.d, LDIV.n = the remainder (LDIV.d unchanged)
 *
 * A zero divisor returns at once with LDIV.q = UINT32_MAX.
 *
 * Context: main; plain call from code bank 4.
 */
void long_div(void);

/**
 * long_div_far() - long_div() for code outside bank 4
 *
 * Context: main.
 */
void long_div_far(void) BANKED;

#endif /* SILMA_LIB_LONG_DIV_H */
