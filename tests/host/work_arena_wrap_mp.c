// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Poisoning wrappers of the public verbs of lib/mode_policy.c that begin a decision
 * (tests/host/work_arena_poison.c); its steps keep the arena from the start to the last step
 */
#include "tests/host/work_arena_poison.h"

uint8_t __wrap_mode_policy_decide(const struct policy_in XDATA *in, uint8_t aspect,
				  const struct policy_panel XDATA *panel,
				  struct mode_decision XDATA *out)
{
	arena_poison();
	return __real_mode_policy_decide(in, aspect, panel, out);
}

void __wrap_mode_policy_start(const struct policy_in XDATA *in, uint8_t aspect,
			      const struct policy_panel XDATA *panel)
{
	arena_poison();
	__real_mode_policy_start(in, aspect, panel);
}
