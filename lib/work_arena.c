// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* The shared XDATA work arena (lib/work_arena.h): data only. */
#include "lib/work_arena.h"

#if !WORK_ARENA_DP_ABS
union work_arena XDATA work_arena;
#endif
