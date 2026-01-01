/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef SILMA_KERNEL_WDT_H
#define SILMA_KERNEL_WDT_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */
#include "chip_fields.h"
#include "hal/reg.h"

/*
 * The Timer2 handler kicks only while the main-loop check-in is younger than this
 * (spec/watchdog.md).
 */
#define WDT_CHECKIN_MAX_MS 500u

/*
 * Watchdog interrupt on: timer mode, latch strobe, interrupt enable (spec/seq/watchdog.tsv
 * step 10; also the debug command C5 08).
 */
#define wdt_irq_on()                                                                          \
	reg_wr_byte(WDT_TIMER_CFG, WDT_TIMER_CFG_TIMER_MODE_ON | WDT_TIMER_CFG_LATCH_STROBE | \
					   WDT_TIMER_CFG_IRQ_EN_ON)
/* Watchdog kick: enable, clear strobe, N = 8 (spec/seq/watchdog.tsv step 8). */
#define wdt_kick() \
	reg_wr_byte(WDT_CTRL, WDT_CTRL_WDT_EN_ON | WDT_CTRL_CLR_WDT_CLEAR | WDT_CTRL_CNT1_N8)

/**
 * wdt_init() - start the watchdog: timer mode, threshold 0xFFF (585.7 ms), INT2 (phase 06)
 *
 * Context: boot, main context.
 */
void wdt_init(void);

/* DEBUG builds only (kernel/wdt_dbg.c, not linked in release): the C5 01 / C5 02 test hangs */
#if SILMA_DEBUG
void wdt_test_hang(bool irq_off);
#endif

#endif /* SILMA_KERNEL_WDT_H */
