/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The INT1 peek allowlist check (kernel/int1_peek.h) declared without inline: the file that
 * includes this before kernel/int1_peek.h holds its external definition (C11 6.7.4), for
 * tests/host/test_int1_peek.c. The target inlines the check into the handler and has no such
 * definition.
 */
#ifndef SILMA_TESTS_INT1_PEEK_HOST_H
#define SILMA_TESTS_INT1_PEEK_HOST_H

void int1_peek_check(void);

#endif /* SILMA_TESTS_INT1_PEEK_HOST_H */
