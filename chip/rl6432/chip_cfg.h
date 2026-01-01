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

/*
 * the display PLL is set in steps with waits between them (ip/dpll/dpll_mn.c), so the
 * display service comes back to it by its timer; 0 on a chip that sets it in one call
 */
#define CHIP_DPLL_STEPS 1

/*
 * 0 = the display service takes no plan and the panel keeps its free-run frames: the
 * numbers of the display clock, the capture and the scaler are still the RL6492's (below), and a
 * display PLL left half way takes the panel's clock away
 */
#define CHIP_PICTURE_PATH 0

/*
 * no cell search and no link-quality monitor: they turn the clock recovery of the RL6492
 * and read its error counters; for this PHY there is one row a band (ip/hdmi_rx/phy_rl6432.c).
 * The compile check has them: it is there to compile every service module
 */
#ifdef SILMA_COMPILE_CHECK
#define CHIP_RX_LINK_QUALITY 1
#else
#define CHIP_RX_LINK_QUALITY 0
#endif
/*
 * The clock detector has a range register, and its count is that of the RL6492 only with the
 * divider that goes with it (26.984 kHz a step with both)
 */
#define CHIP_TMDS_DET_RANGE 1
/*
 * looks at the lane counter, 5 us apart: 60 us, a count takes 43 us at the lowest clock
 * (loader/first_rxphy.c)
 */
#define CHIP_TMDS_LANE_TRIES 13u
/*
 * Rows of the PHY table (ip/hdmi_rx/phy_rl6432.c) and their lower edges in 100 kHz: has
 * the edges 37.5, 70, 75, 100, 150, 200 and 250 MHz and the top, 290 MHz. the lowest row
 * begins where the detector's widest window does (ip/hdmi_rx/clkdet.c)
 */
#define CHIP_TMDS_BANDS           8u
#define CHIP_TMDS_BAND_LO_100KHZ  { 240u, 375u, 700u, 750u, 1000u, 1500u, 2000u, 2500u }
#define CHIP_TMDS_RATE_MAX_100KHZ 2900u
/* halved input of the lane counter and of the measure: above the top of this receiver, belief */
#define CHIP_TMDS_LANE_DIV_100KHZ 3000u
#define CHIP_MEAS_DIV2_100KHZ     3300u

#if defined(SILMA_COMPILE_CHECK) || defined(SILMA_STANDIN)
/*
 * Numbers of the RL6492 that say nothing about this die: display PLL (another divider form here),
 * capture and scaler offsets. The names of the clocks are in both files with the same text, so the
 * compiler reports a difference; the receiver's numbers above keep those of that file out.
 */
#include "chip/rl6492/chip_cfg.h"
#else
/*
 * Off-line measure clock: M2PLL / 4 with the clock divider the running firmware sets
 * (a line of 37.5 kHz counted 2338 clocks with it, 381 on the crystal)
 */
#define CHIP_MEAS_CLK_KHZ (CHIP_M2PLL_KHZ / 4UL)
#endif

#endif /* SILMA_CHIP_RL6432_CHIP_CFG_H */
