// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Poisoning wrappers of the public verb of lib/mode_policy.c (tests/host/work_arena_poison.c) */
#include "tests/host/work_arena_poison.h"

uint8_t __wrap_mode_policy_decide(const struct policy_in XDATA *in, uint8_t aspect,
				  const struct policy_panel XDATA *panel,
				  struct mode_decision XDATA *out)
{
	arena_poison();
	return __real_mode_policy_decide(in, aspect, panel, out);
}
