/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The DEBUG INT1 hook (kernel/int1_dbg.h) declared without inline: the file that includes this
 * after kernel/int1.h holds its external definition (C11 6.7.4), for tests/host/test_int1_dbg.c.
 * The target inlines the hook into the handler and has no such definition.
 */
#ifndef SILMA_TESTS_INT1_DBG_HOST_H
#define SILMA_TESTS_INT1_DBG_HOST_H

#include <stdbool.h>
#include <stdint.h>

bool int1_dbg_cmd(uint8_t g);
#if SILMA_DP
/* the DP build's hooks (kernel/int1_dp.h), declared the same way */
bool int1_dp_test(uint8_t b);
bool int1_dp_post(uint8_t b);
#endif

#endif /* SILMA_TESTS_INT1_DBG_HOST_H */
