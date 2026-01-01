/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * RL6432, compile check only (spec/chip/README.md, "Second chip"): no constant of this die is known
 * to Silma yet, so the chip-neutral code is compiled with the RL6492 numbers, which say nothing
 * about the RL6432. An image must never be built with them: the check below stops every other
 * build.
 */
#ifndef SILMA_CHIP_RL6432_CHIP_CFG_H
#define SILMA_CHIP_RL6432_CHIP_CFG_H

#ifndef SILMA_COMPILE_CHECK
#error "chip/rl6432 is a compile check (make compile-rl6432), not a supported chip"
#endif

#include "chip/rl6492/chip_cfg.h"

#endif /* SILMA_CHIP_RL6432_CHIP_CFG_H */
