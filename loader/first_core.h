/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The core image: a first image that also tests the core, the end of the XRAM, the code banks and
 * the RUN clock by itself at the start (spec/first.md "The core image"; make first CORE=1)
 */
#ifndef SILMA_FIRST_CORE_H
#define SILMA_FIRST_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "port/compiler.h"

#ifdef SILMA_FIRST_CORE
#define FIRST_CORE_IMAGE 1
#else
#define FIRST_CORE_IMAGE 0
#endif

#if FIRST_CORE_IMAGE
/**
 * first_core_tests() - run every group of tests that no earlier start of this build died in
 *
 * Context: boot, main context, after wdt_init(); not in safe mode. Takes less than a second and
 * may leave the MCU on the RUN clock.
 */
void first_core_tests(void);

/**
 * first_core_pass() - the soak: every 4 ms the sum of one code page, read in one of the eight banks
 * @now: the tick of this pass
 *
 * Context: main loop, once a tick, after first_core_tests().
 */
void first_core_pass(uint16_t now);

/**
 * first_bank_sum() - call first_bank_code() in a code bank through the bank trampoline
 * @page: argument of first_bank_code()
 * @bank: the code bank, which must hold a copy of this image (tools/first_pack.py)
 *
 * Return: what first_bank_code() returns there.
 * Context: main context.
 */
uint16_t first_bank_sum(uint8_t page, uint8_t bank);

/**
 * first_bank_code() - what runs in the bank: sum the 256 code bytes of a page, or stay a while
 * @page: high byte of the code address, or FIRST_BANK_STAY
 *
 * Return: the sum; for FIRST_BANK_STAY the bank's mark (high) and the shadow of the mapped bank.
 * Context: main context, through first_bank_sum() only.
 */
uint16_t first_bank_code(uint8_t page) BANKED;

/**
 * first_core_rec() - one record of another part of the image
 * @t: its number
 * @a: its argument
 * @detail: its result, 0 = good
 * @res: XDATA bytes of the record
 * @n: how many, up to CORE_TEST_SIZE - CORE_TEST_RES; more write nothing
 *
 * Context: boot, main context.
 */
void first_core_rec(uint8_t t, uint8_t a, uint8_t detail, const uint8_t XDATA *res, uint8_t n);

/**
 * first_core_look_begin() - the panel look is under way, as the group of tests it is in the other
 * images: a start that dies in it leaves it out the next time
 *
 * Return: false when an earlier start of this build died there: leave the panel off.
 * Context: main context, the show look only, after first_core_tests().
 */
bool first_core_look_begin(void);

/**
 * first_core_look_end() - it came to its end
 *
 * Context: main context, after first_core_look_begin().
 */
void first_core_look_end(void);

/* the records of this start: t, a, state, detail, n, 8 header bytes, n result bytes each */
extern uint8_t XDATA first_core_log[];

/* no page of the image: stay in the bank for some ticks with the interrupts on */
#define FIRST_BANK_STAY 0xFFu

/* the bank's mark and its complement: tools/first_pack.py writes them per bank, the sum stays */
extern const uint8_t CODE first_bank_mark[2];
#else
/* a plain first image has no tests */
inline void first_core_tests(void)
{
}

inline void first_core_pass(uint16_t now)
{
	(void)now;
}
#endif

#endif /* SILMA_FIRST_CORE_H */
