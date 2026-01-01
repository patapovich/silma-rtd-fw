// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Poisoning wrappers of the public verbs of lib/dp_clk.c (tests/host/work_arena_poison.c) */
#include "tests/host/work_arena_poison.h"

bool __wrap_dp_clk_plan(const struct video_timing XDATA *t, uint8_t link_bw, uint8_t depth,
			struct dp_clk XDATA *c)
{
	arena_poison();
	return __real_dp_clk_plan(t, link_bw, depth, c);
}
