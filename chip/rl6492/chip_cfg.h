/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * RL6492 constants that pure library code needs (no register, no address): included only through
 * chip/chip.h, so lib/ stays chip independent and host-testable.
 */
#ifndef SILMA_CHIP_RL6492_CHIP_CFG_H
#define SILMA_CHIP_RL6492_CHIP_CFG_H

/*
 * Clock inputs (seq/clock_run.tsv, reload formula): crystal 14318 kHz
 * (spec/board/pcb800869.md), M2PLL = crystal x 49 / 2 = 350791 kHz (phase 08
 * PLL setup), MCU RUN clock = M2PLL / 4 = 87697 kHz (MCU clock source write); TMDS
 * detector reference = M2PLL / 13 = 27 MHz (sync-processor clock).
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
 * Off-line measure clock, the unit of the H period count (formula key meas_clk): the MCU RUN
 * clock, M2PLL / 4 = 87697 kHz (the measured H period of mode
 * N30 is 1892 counts at 98.6328 MHz / 2128 = 46.350 kHz line rate = 87.69 MHz; mode N60 gives
 * 946 counts at 92.70 kHz, the same). The same above
 * CHIP_MEAS_DIV2_100KHZ.
 */
#define CHIP_MEAS_CLK_KHZ CHIP_MCU_RUN_KHZ
/* hw/chips, this chip's [display]: highest clock the panel's data may ask for */
#define CHIP_DCLK_MAX_KHZ 218700UL

/*
 * On-line measure time base (seq/meas_watch.tsv): the input V rate in 0.1 Hz at
 * and above which the fastest time base is used. the edge the reference run row gives
 * (104.3 Hz, named by the TIME_CLK values FROM_104HZ /
 * BELOW_104HZ); not derived from a clock here. The code doubles it per slower base (52.2 Hz,
 * 26.1 Hz are its halvings, the other edges of that row; at 24 to 60 Hz).
 */
#define CHIP_MEAS_ONLINE_TOP_V_RATE_DHZ 1043UL

/*
 * TMDS clock detector unit (formula key tmds_count_unit): one count step = round(M2PLL / 13 / 1000)
 * = 26984 Hz of TMDS clock, count = floor(f / unit) - 1. The unit in Hz equals the reference in kHz
 * because one count step spans 1000 reference cycles (fitted to, 98.6328
 * MHz at mode N30 reads 3654..3655; the rule gives the counts read at the
 * source clocks 44.46, 78.91, 98.63 and 164.39 MHz exactly).
 */
#define CHIP_TMDS_COUNT_HZ ((CHIP_M2PLL_KHZ + (CHIP_TMDS_REF_DIV >> 1)) / CHIP_TMDS_REF_DIV)

/*
 * The analog input (spec/vga/README.md): clock of its sync processor, the unit of the H sync
 * period = M2PLL / 13, and the time H sync takes to the latch of the capture stage, in
 * 1/64 ns (belief, a related chip has another one; not measured on this chip,
 * OF-VGA-EDGE)
 */
#define CHIP_SYNCP_KHZ     (CHIP_M2PLL_KHZ / CHIP_TMDS_REF_DIV)
#define CHIP_VGA_PATH_NS64 245UL

/* the chip's own switches and receiver numbers */
/* 1 = cell search and link-quality monitor (svc/svc_hdmi_learn.h, svc/svc_hdmi_lq.h) */
#define CHIP_RX_LINK_QUALITY 1
/* the deep colour path of the HDMI receiver is written (ip/hdmi_rx/mac_deep.c) */
#define CHIP_RX_DEEP 1
/* the packet slots with a type of their own are proven */
#define CHIP_RX_PKT_SLOTS 1
/* the clock detector has no range register and no divider of its own */
#define CHIP_TMDS_DET_RANGE 0
/* looks at the lane counter, 5 us apart: 45 us at most (ip/hdmi_rx/mac.c) */
#define CHIP_TMDS_LANE_TRIES 9u
/*
 * lane counter input halved from 300.0 MHz (seq/rx_mac_verify.tsv step 9;
 * not at 299 MHz, halved at 301 MHz)
 */
#define CHIP_TMDS_LANE_DIV_100KHZ 3000u
/*
 * Rows of the PHY rate table and their lower edges in 100 kHz, lowest row first (seven
 * edge-interval rows of band_cols.tsv, generated into rxphy_rows.h); below the first
 * edge no row fits. Evidence per row in band_cols.tsv (B3, B4
 *).
 */
#include "chip/rl6492/rxphy_rows.h"
#define CHIP_TMDS_BANDS          RXPHY_ROWS
#define CHIP_TMDS_BAND_LO_100KHZ RXPHY_ROW_LO_100KHZ
/* 340.0 MHz, the TMDS maximum = band_cols.tsv B4AL f_hi (top edge of the top row) */
#define CHIP_TMDS_RATE_MAX_100KHZ 3400u

/*
 * Off-line measure clock path (seq/rx_measure.tsv): above this TMDS rate the off-line
 * measure takes its clock path halved (not at 329 MHz, halved at 331 MHz) and
 * counts H total and H active in pairs of pixels.
 */
#define CHIP_MEAS_DIV2_100KHZ 3300u

/*
 * Display PLL (seq/dpll_plan.tsv):
 * post divider p = 3 .. 0 from 16 x DCLK <= 600 / 1200 / 2400 / 4800 MHz, that is the VCO
 * DCLK x 2^(p + 1) stays at or below 600 MHz with the largest p; N.F = VCO / crystal with 20
 * fraction bits, the register holds N.F - 2^21. Above 4800 MHz the fixed /2 bypass would be
 * needed: no listed plan, no code. The inputs are the VCO top (600 MHz), the largest post
 * divider and the fraction width; the 600 / 1200 / 2400 / 4800 table is 16 x VCO top / 2^(p + 1)
 * (in lib/disp_plan) and the code base 2^21 is below.
 */
#define CHIP_DPLL_P_MAX      3u
#define CHIP_DPLL_VCO_MAX_HZ 600000000UL
#define CHIP_DPLL_FRAC_BITS  20u
/* N.F - 2^(fraction bits + 1) is the register code (seq/dpll_plan.tsv) */
#define CHIP_DPLL_NF_BASE (1UL << (CHIP_DPLL_FRAC_BITS + 1u))
/* low bits the fine tune leaves out of N.F for a product of 32 bits (lib/disp_tune.c) */
#define CHIP_DPLL_NF_CUT 12u

/*
 * Scaler capture window (seq/disp_capture.tsv,
 *): the capture H start is at least 10 pixels; the rest of the measured
 * active start goes into the H sync delay, at most 973 pixels.
 */
#define CHIP_CAP_H_START_MIN 10u
#define CHIP_CAP_H_DELAY_MAX 973u
/*
 * capture H start register = start - 2 (seq/disp_capture.tsv
 * N30 10 -> 8)
 */
#define CHIP_CAP_H_START_REG_OFS 2u
/*
 * Capture coordinates of the auto-function result, H / V sync generated from DE
 * (seq/rx_mac_verify.tsv step 53; spec/video/disp_plan.tsv cap_h_auto_ofs,
 * cap_v_auto_lead, 2048x1536@30): the capture H start + H sync delay is
 * the auto H start
 * + 1 (70 -> 10 + 61, so the delay is the auto start - 9, as the reference's H start - 10 with H
 * start = auto + 1); the capture V start + V delay is the auto V start (7), so the window's V start
 * is one line before it (the plan keeps one line of V delay, svc_disp). The sync widths are not
 * part of the window (in this origin they moved the window by a jittering 1 count per boot).
 * One mode on the bench; belief for others.
 */
#define CHIP_CAP_H_AUTO_OFS  1u
#define CHIP_CAP_V_AUTO_LEAD 1u

/*
 * Scale-down factor of 1:1 (seq/disp_bypass.tsv): factor =
 * this x input size / FIFO size; the bypass writes it on both axes.
 */
#define CHIP_SD_FACTOR_ONE 0x100000UL
/*
 * Scaled passes (seq/disp_scale.tsv). Scale-up factor =
 * round(this x line-buffer size / window size) (V and H).
 */
#define CHIP_SU_FACTOR_ONE 0x100000UL
/* scale-up initial phase = ((line buffer + window) x this / window) mod 256 */
#define CHIP_SU_PHASE_UNIT 128u
/*
 * bob (spec/video/interlace.md B2; reference build the same, desk read 2026-12-16): an
 * interlaced input with V scale-up adds this to the V initial phase, the sum capped at the byte's
 * maximum (belief: the half-line meaning is open, OF-ILACE-SENSE)
 */
#define CHIP_SU_FIELD_PHASE 0x40u
/* scale-down initial phase, H and V = (factor >> this) - (one >> this) */
#define CHIP_SD_INIT_SHIFT 15u
/* the scale-down initial phase is at most this (min(..., 0x7F); belief: ratio 5 up) */
#define CHIP_SD_INIT_MAX 0x7Fu
/*
 * memory path display source: the capture path (seq/disp_bypass.tsv step 47,
 * input CRC = memory CRC with this value; the
 * other values are not isolated)
 */
#define CHIP_MEM_MAIN_SOURCE_CAPTURE 2u
/*
 * FIFO clock select of the memory path: M2PLL (seq/disp_bypass.tsv step 52,
 *)
 */
#define CHIP_FIFO_CLK_SEL_M2PLL 3u

/*
 * Display timing beside the frame-sync DV total (spec/video/disp_plan.tsv fr_dv_total_setup,
 * wd_dv_total, fr_dv_total_active): the free-run set-up
 * total is the frame-sync total + 1 line, the display watchdog total is the set-up total + 64
 * lines and the free-run total from the first ACTIVE on is the watchdog total + 1 line (one
 * reference run point each; watchdog total = frame-sync total + 65 and free-run
 * total = + 66 at two frame-sync totals, 1545 and 1608; the split of the 65 is the reference
 * run's).
 */
#define CHIP_DISP_FR_DV_SETUP_LINES  1u
#define CHIP_DISP_WDOG_DV_MARGIN     64u
#define CHIP_DISP_FR_DV_ACTIVE_LINES 1u

/*
 * Input-to-display V sync delay (seq/disp_sync_delay.tsv). The line buffer
 * gives the picture position: capture start to display active start must last
 * CHIP_SYNC_REF_LATENCY input clocks. The reference run's initial Dt of 2.5 lines
 * is 34 clocks longer: saw the picture 34..41 px shifted on the panel
 * H axis. The same count of lines holds at other H totals.
 */
/* reference firmware steady state at N30 (spec/video/disp_plan.tsv ref_*)
 */
#define CHIP_SYNC_REF_IH_TOTAL 2128ul
#define CHIP_SYNC_REF_DELAY    994ul
#define CHIP_SYNC_REF_CAP_V    4ul
#define CHIP_SYNC_REF_CAP_H    10ul
#define CHIP_SYNC_REF_DISP_V   6ul
#define CHIP_SYNC_REF_DISP_H   48ul
#define CHIP_SYNC_REF_DH_TOTAL 2208ul
/* disp_plan.sync_lat_n30 (5286 input clocks) */
#define CHIP_SYNC_REF_LATENCY                                                     \
	(CHIP_SYNC_REF_DELAY + CHIP_SYNC_REF_DISP_V * CHIP_SYNC_REF_IH_TOTAL +    \
	 CHIP_SYNC_REF_DISP_H * CHIP_SYNC_REF_IH_TOTAL / CHIP_SYNC_REF_DH_TOTAL - \
	 (CHIP_SYNC_REF_CAP_V * CHIP_SYNC_REF_IH_TOTAL + CHIP_SYNC_REF_CAP_H))
/* Dt unit 1/1000 line (keeps the reference latency within one clock) */
#define CHIP_SYNC_DT_PER_LINE 1000ul
/* disp_plan.sync_dt_bypass (2484) */
#define CHIP_SYNC_DT_BYPASS (CHIP_SYNC_REF_LATENCY * CHIP_SYNC_DT_PER_LINE / CHIP_SYNC_REF_IH_TOTAL)
/*
 * (spec/video/disp_plan.tsv sync_dt_up, sync_dt_drift): Dt of a height scale-up and the
 * share of the display's drift over a frame it moves by, in 1/1000 (lib/disp_plan.c plan_dt_up()).
 * A longer Dt overfills the line buffer (65536 / bits a pixel, beside the scaler's two lines), a
 * shorter one empties it, both black. 3 lines and, with 30 bits a pixel, 2.66 were too long for
 * some inputs of 1920 and 2560 pixels a line, 2.46 too short for another.
 */
#define CHIP_SYNC_DT_UP    2600u
#define CHIP_SYNC_DT_DRIFT 700u
/* the display V start keeps at least 2 input lines before the input start */
#define CHIP_SYNC_MIN_LINES 2u

/*
 * Display timing port (seq/disp_timing.tsv steps 21-24): the DH
 * total and the fixed last line registers hold the display H total - 4 (DH 2208 -> 0x89C).
 */
#define CHIP_DTG_DH_TOTAL_REG_OFS 4u

/* 0 = dpll_set_khz_step sets the display clock in one call, without waits */
#define CHIP_DPLL_STEPS 0
/* the display group stays on while the receiver sleeps (spec/power/power.md P11) */
#define CHIP_SLEEP_DISPLAY 0
/* 1 = a lock above 200 MHz steps the band of the CDR's VCO by its count (phy_rl6492.c) */
#define CHIP_RX_VCO_STEP 1
/* 0 = the power-up of the receiver's groups is part of its look */
#define CHIP_PWR_UP_MS 0u
/* 0 = lib/disp_tune.c shares bank 4 with the long division */
#define CHIP_DISP_TUNE_FAR 0
/* 0 = no frame of a source that varies was seen without its first line */
#define CHIP_RX_LOST_LINE 0
/* 0 = a reset leaves the registers of the display side known (ip/scaler/scaler.c) */
#define CHIP_REGS_ANY_STATE 0
/*
 * 0 = the thresholds of the key converter stay at their reset, a window of the sample 00
 * alone (ip/sar_adc/sar_adc.c): the lowest key of the PCB800869 gives 08, and the
 * pins of the other three lines are not given to the converter
 */
#define CHIP_SARADC_WINDOW 0

#endif /* SILMA_CHIP_RL6492_CHIP_CFG_H */
