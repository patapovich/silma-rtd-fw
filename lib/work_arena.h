/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * One XDATA arena for the per-call working values of main-context verbs that never run nested
 * (docs/banking.md "Work arena"). The large model keeps every file-scope work struct in XDATA
 * for the whole run; work structs whose values live only inside one call of their module's public
 * verbs can share one place instead. Users: lib/mode_policy.c (its policy and arithmetic scratch,
 * one public verb) and lib/disp_plan.c (its working values, the display plan verbs); svc/svc_disp.c
 * calls mode_policy_decide() and the disp_plan verbs one after the other, svc/svc_dp.c calls
 * mode_policy_decide() alone, all in main context.
 *
 * Rule for a user: write every value before reading it within one call of a public verb; keep
 * nothing there from one call to the next (another user may have written the arena in between); no
 * interrupt handler and no other user's verb runs while a verb of a user works on it (interrupt
 * handlers make no calls, kernel/isr_*.c). The host proof make host-test-arena poisons the arena
 * before every call from outside a user's file and checks the results stay the same.
 */
#ifndef SILMA_LIB_WORK_ARENA_H
#define SILMA_LIB_WORK_ARENA_H

#include "port/compiler.h"

/*
 * Bytes of the arena: the largest user's work struct in the SDCC build (lib/mode_policy.c 448 B,
 * lib/disp_plan.c 258 B). Host builds have wider pointers and padding, hence their own size.
 * Each user checks its struct with WORK_ARENA_FITS().
 */
#ifdef __SDCC
#define WORK_ARENA_BYTES 448u
#else
#define WORK_ARENA_BYTES 1024u
#endif

/* the arena; the members other than the bytes give host builds the alignment of any work struct */
union work_arena {
	uint8_t bytes[WORK_ARENA_BYTES];
	uint32_t align_u32;
	const void *align_ptr;
};

extern union work_arena XDATA work_arena;

/* WORK_ARENA(type): the arena as the user's work struct (constant address, direct XDATA access) */
#define WORK_ARENA(type) ((type XDATA *)&work_arena)

/* WORK_ARENA_FITS(type): compile error when the user's work struct is larger than the arena */
#define WORK_ARENA_FITS(type) \
	STATIC_ASSERT(sizeof(type) <= WORK_ARENA_BYTES, "work struct larger than the arena")

#endif /* SILMA_LIB_WORK_ARENA_H */
