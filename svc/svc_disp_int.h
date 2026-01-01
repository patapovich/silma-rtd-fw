/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Display path service: its parts in other banks as svc/svc_disp.c calls them: the M1a boot part
 * (svc/svc_disp_boot.c) and the picture settings (svc/svc_disp_pic.c).
 */
#ifndef SILMA_SVC_SVC_DISP_INT_H
#define SILMA_SVC_SVC_DISP_INT_H

#include "chip/chip.h" /* CHIP_DPLL_STEPS */
#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* svc_disp states DS_* (HR byte HR_DISP_STATE; docs/disp_states.md) */
#define DS_FREERUN 0u /* boot: panel free run, background forced; no plan yet */
#define DS_PLAN    1u /* a timing arrived: 1:1 plan of it */
#define DS_SETUP   2u /* free run + background, capture, sync delay, display timing, DPLL */
#define DS_TUNE    3u /* frame sync on, background kept: clean frames counted */
#define DS_ACTIVE  4u /* watchdog armed, double buffers on, background released: picture */
#define DS_HOLD    5u /* input lost or a handover failed: free run + background, plan kept */
#define DS_STREAM  6u /* the panel writes the stream of the plan (MSA totals, Mvid, TU) */
#define DS_GLITCH  7u /* short source glitch, clock stable: parked black, plan + stream kept */
#define DS_QUIET   8u /* link-quality level 2: parked like DS_GLITCH while the PHY is set again */

/**
 * disp_boot_clock() - DPLL off and on at the panel clock
 *
 * See spec/seq/display_freerun.tsv steps 34-47. The timing part (display free run) and the rest
 * of the clock part (black background, display CRC restart) are scaler verbs svc_disp_run() calls
 * itself: ip/scaler is BANKED, and a BANKED function must not end with a BANKED call
 * (docs/banking.md).
 * Context: main context, EV_DISP_BOOT_CLOCK of the panel boot; svc_disp_error() tells a failure.
 */
void disp_boot_clock(void) BANKED;

#if CHIP_DPLL_STEPS
/**
 * disp_boot_busy() - true while the PLL waits between two steps of disp_boot_clock()
 *
 * TMR_DISP runs then; its event asks for EV_DISP_BOOT_CLOCK again, and the panel service gets its
 * answer after the last step. Context: main context.
 */
bool disp_boot_busy(void) BANKED;
#else
#define disp_boot_busy() false
#endif

/**
 * svc_disp_pic_show() - write the picture settings (range, sharpness, contrast, dither) for a show
 *
 * Leaves the display double buffer off; the caller turns it on again. Context: main context,
 * disp_show().
 */
void svc_disp_pic_show(void) BANKED;

/**
 * svc_disp_shown() - true while the picture shows (DS_ACTIVE)
 *
 * Context: main context, svc/svc_disp_pic.c.
 */
bool svc_disp_shown(void) BANKED;

#endif /* SILMA_SVC_SVC_DISP_INT_H */
