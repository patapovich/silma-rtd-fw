// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The loader's scan of the boot record log beside the image's in one test: lib/upd_log.c compiled
 * once more without SILMA_UPD and under other names. tests/host/test_svc_upd.c compares the two
 * forms (ldr_log_scan() and upd_log_scan()) on the same logs.
 */
#undef SILMA_UPD
#define upd_lg         ldr_lg
#define upd_log_scan   ldr_log_scan
#define upd_log_append ldr_log_append
#define upd_log_try    ldr_log_try
#define upd_tries_used ldr_tries_used
#include "lib/upd_log.c"
