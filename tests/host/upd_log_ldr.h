/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The loader's form of the boot record log's scan beside the image's in one host test
 * (tests/host/upd_log_ldr.c).
 */
#ifndef SILMA_TESTS_HOST_UPD_LOG_LDR_H
#define SILMA_TESTS_HOST_UPD_LOG_LDR_H

#include "lib/upd.h"

/* what ldr_log_scan() found */
extern struct upd_log XDATA ldr_lg;

/**
 * ldr_log_scan() - lib/upd_log.c upd_log_scan() as the loader links it, into ldr_lg
 *
 * Context: host test.
 */
void ldr_log_scan(void);

#endif /* SILMA_TESTS_HOST_UPD_LOG_LDR_H */
