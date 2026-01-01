/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * 8051 core test of DEBUG builds (C5 41 t a, spec/core_test.md, BL-145): the test runs in the main
 * loop and writes the export block DC00-DC4F (kernel/kshared.h X_CORE_TEST,
 * ip/core/core_test_blk.h). DEBUG builds link ip/core/core_test_dbg.c in code bank 5; release, LAB
 * and DP builds do not (no room: the LAB main area for the INT1 part, the DP XDATA) and get no
 * declaration.
 */
#ifndef SILMA_IP_CORE_CORE_TEST_H
#define SILMA_IP_CORE_CORE_TEST_H

#include "port/compiler.h"
#include "lib/records.h" /* uint8_t, E_* codes */

/* the builds that link the core test (svc/svc.h hooks, kernel/int1.h INT1_CORE_IMAGE) */
#define CORE_TEST_IMAGE (SILMA_DEBUG && !SILMA_LAB && !SILMA_DP)

#if CORE_TEST_IMAGE
/**
 * core_test_run() - run core test @t with argument @a and export what it saw
 * @t: test number (CORE_TEST_T_*); CORE_TEST_T_INIT clears the block and writes its tag (boot)
 * @a: the test's argument (main checks its range: state CORE_TEST_ST_REFUSED, E_ARG)
 *
 * Context: main only (the debug service), DEBUG builds (not LAB, not DP); BANKED (code bank 5).
 */
void core_test_run(uint8_t t, uint8_t a) BANKED;
#endif

#endif /* SILMA_IP_CORE_CORE_TEST_H */
