/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * RL6432 constants that pure library code needs (no register, no address): what a source gives or
 * the first images of this chip showed on their board; a number taken over from the RL6492 says so
 * (spec/chip/README.md, "Second chip").
 */
#ifndef SILMA_CHIP_RL6432_CHIP_CFG_H
#define SILMA_CHIP_RL6432_CHIP_CFG_H

/*
 * Clock inputs, belief unless a tag follows: crystal 14318 kHz (the core
 * tests and the tick agree with the host's clock; the board decides), M2PLL = crystal x 49 / 2 =
 * 350791 kHz (@f578296), reference of the sync
 * processor, the TMDS detector and the AUX channel = M2PLL / 13 (the same two sources). MCU RUN
 * clock = M2PLL / 4 = 87697 kHz, the divider of the RL6492 images: the 1 ms tick is right on it, so
 * M2PLL has this frequency.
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
 * display service comes back to it (disp_clock_step()); 0 on a chip that sets it in one call
 */
#define CHIP_DPLL_STEPS 1

/*
 * The display's power group goes off while the receiver sleeps, with every register in it: the
 * panel service brings it up again as after a start (spec/power/power.md P11); 0 on a chip where
 * it stays on
 */
#define CHIP_SLEEP_DISPLAY 1
/* 0 = no lock counts the VCO of the CDR (ip/hdmi_rx/phy_rl6432.c), none of its code */
#define CHIP_RX_VCO_STEP 0
/*
 * ms from the first step of the groups to their clocks (chip_pwr_up_step()), which a look of a
 * sleeping receiver waits for: the looks begin so much earlier. 10 ms of group A
 * and 2 ms for the switches and the tick
 */
#define CHIP_PWR_UP_MS 12u

/* lib/disp_tune.c is in bank 7, the long division in bank 4 (spec/build/modules.tsv) */
#define CHIP_DISP_TUNE_FAR 1

/* a frame with another V total lacks its first line in the measure (HDMI mode)
 */
#define CHIP_RX_LOST_LINE 1

/*
 * the switches of the colour stages, the entries of the scale-up port and some bits of the
 * capture and the line buffer come up in any state on this die,
 * so ip/scaler/scaler.c writes them all; 0 on a chip whose reset leaves them known
 */
#define CHIP_REGS_ANY_STATE 1

/*
 * A result of the key converter inside the threshold window of its line stops the auto mode, all
 * keys with it. The window of the reset holds the sample 00, which a key of the
 * RTD2556T board gives, so ip/sar_adc/sar_adc.c writes an empty one first; 0 on a chip whose keys
 * never give 00
 */
#define CHIP_SARADC_WINDOW 1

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
/* the deep colour path is written for the RL6492 only (ip/hdmi_rx/mac_deep.c) */
#define CHIP_RX_DEEP 0
/* the packet slots are not looked for on this chip (ip/hdmi_rx/mac_vary.c) */
#define CHIP_RX_PKT_SLOTS 0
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
 * Rows of the PHY table (ip/hdmi_rx/phy_rl6432.c) and their lower edges in 100 kHz, from the counts
 * (spec/first.md "The bands"): a source at exactly 37.5, 70, 75 or 100 MHz
 * belongs to the row below, one at 150, 200, 250, 290 or 300 MHz to the row above
 * (for the last two). the lowest row begins where the detector's
 * widest window does (ip/hdmi_rx/clkdet.c)
 */
#define CHIP_TMDS_BANDS 10u
#define CHIP_TMDS_BAND_LO_100KHZ \
	{ 240u, 376u, 701u, 751u, 1001u, 1500u, 2000u, 2500u, 2900u, 3000u }
/* the highest TMDS clock of HDMI 1.4; right on the board */
#define CHIP_TMDS_RATE_MAX_100KHZ 3400u
/* from this clock on the start values of the taps follow the adaptation */
#define CHIP_TMDS_FEED_100KHZ 2900u
/* halved input of the lane counter */
#define CHIP_TMDS_LANE_DIV_100KHZ 3000u
/* halved path of the off-line measure: the edge is the RL6492's, right here too at 330, 335 and
 * 340 MHz; what it does to the counts
 */
#define CHIP_MEAS_DIV2_100KHZ 3300u

/*
 * Off-line measure clock: M2PLL / 4 with the clock divider the running firmware sets
 * (a line of 37.5 kHz counted 2338 clocks with it, 381 on the crystal)
 */
#define CHIP_MEAS_CLK_KHZ (CHIP_M2PLL_KHZ / 4UL)
/* hw/chips, this chip's [display]: highest clock the panel's data may ask for */
#define CHIP_DCLK_MAX_KHZ 205350UL
/*
 * On-line measure time base: input V rate in 0.1 Hz from which the fastest one is used. the
 * edge of the RL6492 (chip/rl6492/chip_cfg.h), not looked for on this die
 */
#define CHIP_MEAS_ONLINE_TOP_V_RATE_DHZ 1043UL
/* one count step of the clock detector in Hz, 26984 */
#define CHIP_TMDS_COUNT_HZ ((CHIP_M2PLL_KHZ + (CHIP_TMDS_REF_DIV >> 1)) / CHIP_TMDS_REF_DIV)

/*
 * The analog input (spec/vga/README.md): clock of its sync processor, the unit of the H sync
 * period = M2PLL / 13, and the time H sync takes to the latch of the capture stage, in
 * 1/64 ns (belief; not measured, OF-VGA-EDGE)
 */
#define CHIP_SYNCP_KHZ     (CHIP_M2PLL_KHZ / CHIP_TMDS_REF_DIV)
#define CHIP_VGA_PATH_NS64 160UL

/*
 * Display PLL (ip/dpll/dpll_mn.c): a multiplier and an offset downwards of 1 / 32768. Its code for
 * the fine tune is 32768 - offset, the clock itself in steps, so there is no base to add and no bit
 * of it to cut before the product (lib/disp_tune.c). the largest clock is what four lanes
 * of 2.7 Gb/s carry at 24 bits a pixel
 */
#define CHIP_DPLL_HZ_MAX  360000000UL
#define CHIP_DPLL_NF_BASE 0UL
#define CHIP_DPLL_NF_CUT  0u

/*
 * Capture window, as the first images of this chip had it (loader/first_dplan.c), its CRC that of
 * the source's picture: H start 10 pixels at least and 2 less in
 * the register, the rest in the H sync delay up to 973; first pixel the one of the boundary search
 * + 1, first line that of the search, one line of it in the V sync delay
 */
#define CHIP_CAP_H_START_MIN     10u
#define CHIP_CAP_H_DELAY_MAX     973u
#define CHIP_CAP_H_START_REG_OFS 2u
#define CHIP_CAP_H_AUTO_OFS      1u
#define CHIP_CAP_V_AUTO_LEAD     1u

/*
 * Scaler. The scale-up as in the first images (loader/first_scale.c): factor
 * 2^20 / ratio, first phase 128 + 128 / ratio. The scale-down has never run on this die: belief,
 * the numbers of the RL6492
 */
#define CHIP_SD_FACTOR_ONE  0x100000UL
#define CHIP_SU_FACTOR_ONE  0x100000UL
#define CHIP_SU_PHASE_UNIT  128u
#define CHIP_SU_FIELD_PHASE 0x40u /* what the die makes of it: OF-ILACE-SENSE */
#define CHIP_SD_INIT_SHIFT  15u
#define CHIP_SD_INIT_MAX    0x7Fu
/* line buffer: shown is what is captured, clock from M2PLL */
#define CHIP_MEM_MAIN_SOURCE_CAPTURE 2u
#define CHIP_FIFO_CLK_SEL_M2PLL      3u

/* display totals beside that of the frame sync. those of the RL6492 */
#define CHIP_DISP_FR_DV_SETUP_LINES  1u
#define CHIP_DISP_WDOG_DV_MARGIN     64u
#define CHIP_DISP_FR_DV_ACTIVE_LINES 1u

/*
 * Delay from the capture to the display in 1/1000 input line: 2.5 lines through the scaler as it
 * is, 3 with a scale-up (lib/mode_policy.h). 1280x720 to 2048x1536 ran without a flag from 14.9 to
 * 16.6 lines of its whole delay, 15.9 is what 3 gives. Every height scale-up
 * takes 2.65 (CHIP_SYNC_DT_UP), seen with 24 bits a pixel only: at 1920 pixels a line 3 is at the
 * end of the window, and a display total rounded down moves the end of the picture over it
 * (spec/first.md)
 */
#define CHIP_SYNC_DT_PER_LINE 1000ul
#define CHIP_SYNC_DT_BYPASS   2500ul
#define CHIP_SYNC_DT_UP       2650u
#define CHIP_SYNC_DT_DRIFT    0u /* no part of the drift (lib/disp_plan.c plan_dt_up) */
#define CHIP_SYNC_MIN_LINES   2u

/* the registers hold the display H total - 4 (loader/first_display.c) */
#define CHIP_DTG_DH_TOTAL_REG_OFS 4u

#endif /* SILMA_CHIP_RL6432_CHIP_CFG_H */
