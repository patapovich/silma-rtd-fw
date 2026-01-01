/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Compiler portability: SDCC (mcs51) for the target, any C99 compiler for the host tests of lib/.
 *
 * Every pointer in Silma names its memory space, so SDCC never needs generic pointers (and never
 * links its generic-pointer helpers). On the host the space qualifiers expand to nothing.
 * BANKED marks a function linked in code bank 1 (Makefile BANK1_SRCS) that other code calls through
 * the bank trampoline kernel/bankcall.s (docs/banking.md); on the host it expands to nothing too.
 * PDATA puts a file-scope object into the one paged XDATA page (linker area PSEG at the start of
 * the linker XRAM), reached by MOVX @R0 / @R1 in one byte less than MOV DPTR + MOVX: crt0 sets
 * MPAGE to that page before any C and nothing else changes it (coding rule 7, docs/banking.md
 * "Paged XDATA"). Never on a parameter or a local (SDCC ignores it there) and never on an object
 * whose address goes to an XDATA pointer (SDCC refuses that).
 */
#ifndef SILMA_PORT_COMPILER_H
#define SILMA_PORT_COMPILER_H

#include <stdint.h>

#ifdef __SDCC
#define XDATA        __xdata
#define PDATA        __pdata
#define CODE         __code
#define DATA         __data
#define IDATA        __idata
#define BANKED       __banked
#define PLACED_AT(a) __at(a) /* an object at a fixed place: behind its memory space */
#define SILMA_TARGET 1
#else
#define XDATA
#define PDATA
#define CODE
#define DATA
#define IDATA
#define BANKED
#define PLACED_AT(a)
#define SILMA_TARGET 0
#endif

/*
 * A cold variable: XDATA, so that the upper IRAM stays free for the stack (gate imgcheck G6,
 * tightest in the layout L1b). The IDATA area in the images whose XDATA is full: those with the DP
 * receiver, and those with the backlight on a PWM of the chip, whose stack is smaller (no Timer1
 * handler).
 */
#if (defined(SILMA_DP) && SILMA_DP) || (defined(SILMA_BL_HW) && SILMA_BL_HW)
#define COLD IDATA
#else
#define COLD XDATA
#endif

/* Booleans are uint8_t, tested with '!' and compared with 0 only (coding rule 2). */
typedef uint8_t bool8_t;

/*
 * Byte helpers: take the byte from the 16-bit source value, never from a narrowed composite (rule
 * 4).
 */
#define HI8(x) ((uint8_t)((uint16_t)(x) >> 8))
#define LO8(x) ((uint8_t)((uint16_t)(x) & 0xFFu))
/* bits 23:16 of a 32-bit value (a 24-bit flash address: its high byte) */
#define HI8_24(x) ((uint8_t)((uint32_t)(x) >> 16))

/* Compose a 16-bit value from bytes, most significant byte first (rule 3). */
#define U16(hi, lo) ((uint16_t)(((uint16_t)(uint8_t)(hi) << 8) | (uint8_t)(lo)))

/* The largest uint8_t, every bit set: saturation limit and complement base (C limit). */
#define U8_MAX 0xFFu

/* The largest uint16_t: saturation limit of 16-bit sums (C limit). */
#define U16_MAX 0xFFFFu

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/*
 * Compile-time assertion, at file scope. SDCC gives a failed _Static_assert only as warning 215 and
 * makes the object all the same, so there the array of negative size is what stops the build; the
 * keyword on its own would not and is refused.
 */
#ifdef __SDCC
#define STATIC_ASSERT(cond, msg)   \
	_Static_assert(cond, msg); \
	typedef char silma_static_assert[(cond) ? 1 : -1]
#pragma GCC poison _Static_assert
#else
#define STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

#endif /* SILMA_PORT_COMPILER_H */
