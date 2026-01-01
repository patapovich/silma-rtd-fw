/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Boot record rules (spec/debug_slave.md, "crt0 rules"). Pure C on a 32-byte copy of the record;
 * host-testable.
 */
#ifndef SILMA_LIB_BOOTREC_CALC_H
#define SILMA_LIB_BOOTREC_CALC_H

#include "port/compiler.h"
#include "lib/records.h"

/**
 * rec_check() - compute the check byte of a record: 0xA5 XOR bytes 0x00-0x1E
 * @r: the 32-byte record
 *
 * Context: any (pure).
 * Return: the check byte.
 */
uint8_t rec_check(const uint8_t XDATA *r);

/**
 * rec_seal() - write the check byte of a record
 * @r: the 32-byte record
 *
 * Context: any (pure).
 */
void rec_seal(uint8_t XDATA *r);

/**
 * rec_set_uptime() - set this boot's uptime in a record copy and seal it
 * @r: the 32-byte record copy
 * @t: the uptime, 4 bytes, most significant first
 *
 * Context: any (pure).
 */
void rec_set_uptime(uint8_t XDATA *r, const uint8_t XDATA *t);

/**
 * REC_UPTIME_STORE() - store the bytes rec_set_uptime() changed: the uptime and the check byte
 * @dst: the record; expanded five times, an array or pointer without side effects
 * @src: the sealed copy; as @dst
 *
 * A macro with five plain assignments: the kernel runs it with interrupts masked, and a loop or a
 * call with two pointers would make that window several times longer.
 * Context: any; the kernel masks interrupts around it.
 */
#define REC_UPTIME_STORE(dst, src)                                                   \
	do {                                                                         \
		(dst)[BR_UPTIME_NOW] = (src)[BR_UPTIME_NOW];                         \
		(dst)[BR_UPTIME_NOW + 1u] = (src)[BR_UPTIME_NOW + 1u];               \
		(dst)[BR_UPTIME_NOW + BE32_15_8] = (src)[BR_UPTIME_NOW + BE32_15_8]; \
		(dst)[BR_UPTIME_NOW + BE32_7_0] = (src)[BR_UPTIME_NOW + BE32_7_0];   \
		(dst)[BR_CHECK] = (src)[BR_CHECK];                                   \
	} while (0)

/**
 * REC_HEAD_STORE() - store the count, the flags and the check byte of a changed and sealed copy
 * @dst: the record; expanded three times, an array or pointer without side effects
 * @src: the sealed copy; as @dst
 *
 * A macro as REC_UPTIME_STORE(), for the same short window.
 * Context: any; the kernel masks interrupts around it.
 */
#define REC_HEAD_STORE(dst, src)                   \
	do {                                       \
		(dst)[BR_COUNT] = (src)[BR_COUNT]; \
		(dst)[BR_FLAGS] = (src)[BR_FLAGS]; \
		(dst)[BR_CHECK] = (src)[BR_CHECK]; \
	} while (0)

/**
 * bootrec_decide() - boot decision on a copy of the boot record
 * @r: the 32-byte record copy (count, cause, flags, snapshot, uptimes, check byte updated)
 * @build_id: the 4 build-id bytes of this image
 * @snapshot: CRT0_SNAP_LEN bytes from crt0 (the 9 snapshot registers, then FF2E)
 *
 * Context: any (pure).
 * Return: 1 for safe mode, else 0.
 */
uint8_t bootrec_decide(uint8_t XDATA *r, const uint8_t CODE *build_id,
		       const uint8_t XDATA *snapshot);

#endif /* SILMA_LIB_BOOTREC_CALC_H */
