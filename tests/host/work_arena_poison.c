// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host proof of the work arena rule (lib/work_arena.h): the arena's users keep nothing in it from
 * one call of a public verb to the next. Linked into the host tests of the users with
 * -Wl,--wrap=<verb> for each public verb and the wrappers of tests/host/work_arena_wrap_*.c
 * (Makefile host-test-arena): every call from outside the user's own file then fills the arena with
 * the byte of SILMA_ARENA_POISON (hex, default A5) first, as if another user had worked on it in
 * between. The tests must pass unchanged with 00, A5 and FF. Calls inside a user's file (one verb
 * calling another) are not wrapped: they are one call.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lib/work_arena.h"
#include "tests/host/work_arena_poison.h"

static unsigned long poisoned; /* wrapped calls, printed at exit */

static void arena_report(void)
{
	fprintf(stderr, "work_arena_poison: %lu wrapped calls\n", poisoned);
}

void arena_poison(void)
{
	static int byte = -1;
	const char *env;

	if (byte < 0) {
		env = getenv("SILMA_ARENA_POISON");
		byte = env ? (int)strtol(env, NULL, 16) & 0xFF : 0xA5;
		atexit(arena_report);
	}
	memset(&work_arena, byte, sizeof(work_arena));
	poisoned++;
}
