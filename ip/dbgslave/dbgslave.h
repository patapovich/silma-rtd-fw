/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* Debug slave 0x35 on the HDMI DDC (spec/debug_slave.md, spec/debug_slave_park.md). */
#ifndef SILMA_IP_DBGSLAVE_H
#define SILMA_IP_DBGSLAVE_H

#include <stdbool.h>
#include "port/compiler.h"

/**
 * dbgslave_init() - set up the debug slave 0x35 on the HDMI DDC (phase 05)
 *
 * Configured with the address parked, connected with the address last (rule R4).
 * Source: spec/seq/debug_slave.tsv.
 * Context: boot, main context; enables INT1 and the Timer2 interrupt.
 */
void dbgslave_init(void);
/* DEBUG builds (ip/dbgslave/dbgslave_dbg.c): park / connect for the C5 05 pause */
void dbgslave_park(void);
bool dbgslave_parked(void);
void dbgslave_connect(void);

#endif /* SILMA_IP_DBGSLAVE_H */
