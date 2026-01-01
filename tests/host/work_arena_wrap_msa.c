// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Poisoning wrappers of the public verbs of lib/dp_msa.c (tests/host/work_arena_poison.c) */
#include "tests/host/work_arena_poison.h"

uint32_t __wrap_dp_msa_pixel_khz(uint8_t link_bw, uint32_t mvid, uint32_t nvid)
{
	arena_poison();
	return __real_dp_msa_pixel_khz(link_bw, mvid, nvid);
}

uint8_t __wrap_dp_msa_check(const struct dp_msa XDATA *m, uint8_t link_bw, uint8_t lanes,
			    struct video_timing XDATA *t)
{
	arena_poison();
	return __real_dp_msa_check(m, link_bw, lanes, t);
}

uint8_t __wrap_dp_msa_refusal(uint8_t why, const struct dp_msa XDATA *m, uint8_t link_bw,
			      uint8_t lanes, struct mode_decision XDATA *d)
{
	arena_poison();
	return __real_dp_msa_refusal(why, m, link_bw, lanes, d);
}
