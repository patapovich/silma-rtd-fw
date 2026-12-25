/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * RL6432 constants that pure library code needs (no register, no address). Desk facts: none was
 * measured on this die (spec/chip/README.md, "Second chip"). Only what a source gives stands here.
 * The compile check and the link of a board that has only a first image (make link, stand-ins for
 * the blocks of this die) borrow the rest from the RL6492; every build that makes an image stops at
 * the name it misses.
 */
#ifndef SILMA_CHIP_RL6432_CHIP_CFG_H
#define SILMA_CHIP_RL6432_CHIP_CFG_H

/*
 * Clock inputs, belief unless a tag follows: crystal 14318 kHz (the board decides),
 * M2PLL = crystal x 49 / 2 = 350791 kHz (
 *@f578296), reference of the sync processor, the
 * TMDS detector and the AUX channel = M2PLL / 13 (the same two sources). MCU RUN clock = M2PLL / 4
 * = 87697 kHz, the divider of the RL6492 images: the 1 ms tick is right on it, so M2PLL has this
 * frequency.
 */
#define CHIP_XTAL_KHZ     14318UL
#define CHIP_M2PLL_MUL    49UL
#define CHIP_M2PLL_PREDIV 2UL
#define CHIP_MCU_RUN_DIV  4UL
#define CHIP_TMDS_REF_DIV 13UL

/* expressions of the inputs above (formula keys in the comments) */
#define CHIP_M2PLL_KHZ   (CHIP_XTAL_KHZ * CHIP_M2PLL_MUL / CHIP_M2PLL_PREDIV)
#define CHIP_MCU_RUN_KHZ (CHIP_M2PLL_KHZ / CHIP_MCU_RUN_DIV)

#if defined(SILMA_COMPILE_CHECK) || defined(SILMA_STANDIN)
/*
 * Numbers of the RL6492 that say nothing about this die: receiver bands, display PLL
 * (another divider form here), capture and scaler offsets. The names above are in both files with
 * the same text, so the compiler reports a difference.
 */
#include "chip/rl6492/chip_cfg.h"
#else
/* off-line measure clock = M2PLL / 4 (belief: the two sources above) */
#define CHIP_MEAS_CLK_KHZ (CHIP_M2PLL_KHZ / 4UL)
#endif

#endif /* SILMA_CHIP_RL6432_CHIP_CFG_H */
