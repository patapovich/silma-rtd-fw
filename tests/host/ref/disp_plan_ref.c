// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Readable reference of the plan math for the host tests (assessment 2026-12-10, A 32): the
 * straight-line form of lib/disp_plan.c that the bench proved at 0ffc447, before the image copy was
 * rewritten as indexed steps on one accumulator to save code space. Built only into host tests,
 * never into an image. Its public names get a ref_ prefix so both forms link into one test.
 *
 * disp_plan_0ffc447.c is a FROZEN copy (verbatim, not maintained): it is exempt from the code
 * rules 2-5 (named values, sourced constants, findings comments) because it must stay the form
 * the bench proved; change it only to compile against today's headers. The gates leave it alone
 * without an allow entry: the public gates read no file under tests/ for these rules, which the
 * copy passes as it did as lib code at 0ffc447.
 *
 * Prototype check: the copy includes lib/disp_plan.h under the renames below, so its definitions
 * are checked against the lib prototypes; disp_plan_ref.h included after it is then checked
 * against the same definitions (a mismatch is a conflicting-types error). Every rename has its
 * prototype there.
 */
#define disp_dpll_nf    ref_disp_dpll_nf
#define disp_plan_1to1  ref_disp_plan_1to1
#define disp_fsync_ok   ref_disp_fsync_ok
#define disp_sync_delay ref_disp_sync_delay
#define disp_stream     ref_disp_stream
#include "tests/host/ref/disp_plan_0ffc447.c"
#include "tests/host/ref/disp_plan_ref.h"
