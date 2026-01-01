/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * eDP transmitter, internal to ip/edp/edp_*.c: the run state the step tables of the four parts
 * share (one context, main context only, pure runs without WAIT steps).
 */
#ifndef SILMA_IP_EDP_INT_H
#define SILMA_IP_EDP_INT_H

#include "port/compiler.h"
#include "lib/seq.h"

extern struct seq_ctx XDATA edptx_seq_ctx; /* defined in edp_clk.c */

/*
 * Efuse read done (spec/seq/dptx_init.tsv step 29, spec/edp/edp_phy.md): wait >= 10 us
 * after the read start (of that row), then poll the done bit up to 1 ms: one kernel tick,
 * the busy wait
 * stays inside one tick (first-tick). A timeout is status 3 of that row, the AUX status
 * code. The boot read (edp_phy.c) and the DEBUG dump (edp_efuse_dbg.c) use the same wait.
 */
#define EFUSE_WAIT_US 10u
#define EFUSE_POLL_US K_TICK_US
#define EFUSE_POLLS   (EFUSE_POLL_US / HAL_DELAY_STEP_US) /* poll-count */

#endif /* SILMA_IP_EDP_INT_H */
