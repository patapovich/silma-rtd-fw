// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Poisoning wrappers of the image updater's entries the glue svc/svc_upd.c calls (lib/upd_int.h
 * struct upd_work, tests/host/work_arena_poison.c). Not upd_log_scan(): lib/upd_ci.c calls it
 * inside a COMMIT too, and a poison there would test a call that is no boundary.
 */
#include "tests/host/work_arena_poison.h"

void __wrap_upd_ci_start(void)
{
	arena_poison();
	__real_upd_ci_start();
}

bool8_t __wrap_upd_ci_ready(void)
{
	arena_poison();
	return __real_upd_ci_ready();
}

uint8_t __wrap_upd_ci_serve(const uint8_t XDATA *p, uint8_t n)
{
	arena_poison();
	return __real_upd_ci_serve(p, n);
}

bool8_t __wrap_upd_ci_open(void)
{
	arena_poison();
	return __real_upd_ci_open();
}

void __wrap_upd_ci_abort(void)
{
	arena_poison();
	__real_upd_ci_abort();
}

uint8_t __wrap_upd_confirm(uint32_t id)
{
	arena_poison();
	return __real_upd_confirm(id);
}
