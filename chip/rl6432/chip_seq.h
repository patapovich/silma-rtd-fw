/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Chip-neutral name of this chip's generated step tables: code outside chip/ includes "chip_seq.h"
 * and the include path of the build picks the chip.
 */
#ifndef SILMA_CHIP_SEQ_FWD_H
#define SILMA_CHIP_SEQ_FWD_H

#include "seq_tables.h"

/*
 * STAND-IN: the transmitter's off steps (table tx_off of the RL6492), empty in
 * ip/edp/edp_tx_rl6432.c until the transmitter of this chip is made (BL-446)
 */
extern SEQ_CODE const uint8_t seq_tx_off[];

#endif
