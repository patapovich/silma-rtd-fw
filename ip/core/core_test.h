/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * 8051 core test of DEBUG builds (C5 41 t a, spec/core_test.md, BL-145): the test runs in the main
 * loop and writes the export block DC00-DC4F (kernel/kshared.h X_CORE_TEST,
 * ip/core/core_test_blk.h). The images with the bench studies (lib/study_image.h) link
 * ip/core/core_test_dbg.c in code bank 5; release, LAB, DP and L1b DEBUG builds do not (no room:
 * the LAB main area for the INT1 part, the DP XDATA, the L1b code banks) and get no declaration.
 */
#ifndef SILMA_IP_CORE_CORE_TEST_H
#define SILMA_IP_CORE_CORE_TEST_H

#include "port/compiler.h"
#include "lib/records.h"     /* uint8_t, E_* codes */
#include "lib/study_image.h" /* SILMA_STUDY */

/*
 * the builds that link the core test (svc/svc.h hooks, kernel/int1.h INT1_CORE_IMAGE), and the core
 * image of a new board, which runs it by itself (spec/first.md)
 */
#ifdef SILMA_FIRST_CORE
#define CORE_TEST_IMAGE 1
#else
#define CORE_TEST_IMAGE SILMA_STUDY
#endif

#if CORE_TEST_IMAGE
/**
 * core_test_run() - run core test @t with argument @a and export what it saw
 * @t: test number (CORE_TEST_T_*); CORE_TEST_T_INIT clears the block and writes its tag (boot)
 * @a: the test's argument (main checks its range: state CORE_TEST_ST_REFUSED, E_ARG)
 *
 * Context: main only (the debug service), DEBUG builds (not LAB, not DP); BANKED (code bank 5).
 */
void core_test_run(uint8_t t, uint8_t a) BANKED;

/**
 * core_test_idle_pass() - one idle entry of a T8 soak (spec/core_test.md test 8), counted
 *
 * Context: main only, at the end of a main loop pass (svc/svc.h svc_core_pass()) while
 * core_test_soak is 1; EA = 1. BANKED (code bank 5).
 */
void core_test_idle_pass(void) BANKED;

/* 1 while a T8 soak runs: set and cleared by core_test_run() (main), read by svc_core_pass() */
extern uint8_t XDATA core_test_soak;

/*
 * ---- test 7 handlers -> test 7: the entry log (ip/core/core_test_blk.h CORE_TEST_PR_N ...
 * CORE_TEST_PR_GUARD, the same offsets as the result field). Written by the Timer0 / INT3 handlers
 * of kernel/isr_core_test_dbg.c while test 7 has them enabled; cleared and copied by test 7 with
 * both off. Plain volatile bytes.
 */
extern volatile uint8_t XDATA core_test_ilog[];
#endif

#endif /* SILMA_IP_CORE_CORE_TEST_H */
