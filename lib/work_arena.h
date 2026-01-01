/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * One XDATA arena for the per-call working values of main-context verbs that never run nested
 * (docs/banking.md "Work arena"). The large model keeps every file-scope work struct in XDATA
 * for the whole run; work structs whose values live only inside one call of their module's public
 * verbs can share one place instead. Users: lib/mode_policy.c (its policy and arithmetic scratch:
 * one decision, in one call or in steps), lib/disp_plan.c (its working values, the display plan
 * verbs), lib/dp_clk.c and lib/dp_msa.c (DP images: the numbers and the check of one stream, one
 * call each), ip/colour/srgb.c (one part of the tables, one call), ip/colour/sathue.c (the numbers
 * of one matrix, one call; its test poisons the arena itself) and in layout L1b images the updater
 * (lib/upd_int.h struct upd_work, the entries
 * svc/svc_upd.c calls); svc/svc_disp.c runs the policy decision in steps (mode_policy_start() /
 * mode_policy_step()) and then the disp_plan verbs, svc/svc_dp.c calls mode_policy_decide() alone,
 * all in main context. The first bytes are the operands of the long division (lib/long_div.h): the
 * users that divide put them first in their work struct, and callers outside the arena (the fine
 * tune lib/disp_tune.c, the DPLL fit, the receiver's frame wait, sync width and clock rates) write
 * only them, within one call; nothing is kept in them from one division to the next.
 *
 * Rule for a user: write every value before reading it within one call of a public verb (the
 * policy: within one decision, from mode_policy_start() to the step that ends it); keep nothing
 * there from one call (decision) to the next (another user may have written the arena in between;
 * between two steps of a decision mode_policy_step() finds that by a sum of its values, and its
 * caller starts again);
 * no interrupt handler and no other user's verb runs while a verb of a user works on it (interrupt
 * handlers make no calls, kernel/isr_*.c). The host proof make host-test-arena poisons the arena
 * before every call from outside a user's file that begins its work and checks the results stay
 * the same.
 */
#ifndef SILMA_LIB_WORK_ARENA_H
#define SILMA_LIB_WORK_ARENA_H

#include "chip/chip.h" /* CHIP_WORK_ABS */
#include "port/compiler.h"

/*
 * Bytes of the arena: the largest user's work struct in the SDCC build (lib/mode_policy.c 448 B,
 * lib/disp_plan.c 258 B, the updater 246 B). Host builds have wider pointers and padding, hence
 * their own size. Each user checks its struct with WORK_ARENA_FITS().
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

/*
 * lib/work_arena.c in the linker's window; kernel/work_arena_abs.s at a fixed address on a chip
 * whose window is too small, kernel/work_arena_dp_abs.s in the images with the USB-C input and the
 * updater, whose window has no room for both (spec/build/modules.tsv). Host builds:
 * lib/work_arena.c
 */
#if defined(__SDCC) && defined(SILMA_UPD) && defined(SILMA_DP) && SILMA_DP
#define WORK_ARENA_DP_ABS 1
#else
#define WORK_ARENA_DP_ABS 0
#endif
extern union work_arena XDATA work_arena;

/* WORK_ARENA(type): the arena as the user's work struct (constant address, direct XDATA access) */
#define WORK_ARENA(type) ((type XDATA *)&work_arena)

/* WORK_ARENA_FITS(type): compile error when the user's work struct is larger than the arena */
#define WORK_ARENA_FITS(type) \
	STATIC_ASSERT(sizeof(type) <= WORK_ARENA_BYTES, "work struct larger than the arena")

/*
 * WORK_OWN: storage class of a work struct outside the arena that lies at a fixed place below the
 * linker's window on a chip whose window is too small (CHIP_WORK_ABS, kernel/work_arena_abs.s): the
 * slider bars' (ip/osd/osd_bar.c) and the fine tune's (lib/disp_tune.c). Static elsewhere, host
 * builds included. Nothing clears these places at boot, so the first half of the rule above holds:
 * every value is written before it is read, in one call of a verb
 */
#if defined(__SDCC) && CHIP_WORK_ABS
#define WORK_OWN extern
#else
#define WORK_OWN static
#endif
/* the room of each in kernel/work_arena_abs.s, checked where the object is */
#define WORK_ABS_TN 40u
#define WORK_ABS_VR 16u
#define WORK_ABS_BR 24u
#define WORK_ABS_BW 28u
/* host builds have wider pointers and padding, and no fixed places: some room more */
#ifdef __SDCC
#define WORK_ABS_FITS(type, room) (sizeof(type) <= (room))
#else
#define WORK_ABS_FITS(type, room) (sizeof(type) <= 4u * (room))
#endif

#endif /* SILMA_LIB_WORK_ARENA_H */
