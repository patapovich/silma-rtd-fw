// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Watchdog configuration (spec/seq/watchdog.tsv, spec/watchdog.md). */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/wdt.h"

void wdt_init(void)
{
	/*
	 * precondition (spec/seq/watchdog.tsv): Timer2 runs, EA = 1; the main loop starts
	 * checking in right after the init
	 */
	/* watchdog -> INT2 (already written in phase 05) */
	reg_wr_byte(MCU_IRQ_ROUTE, MCU_IRQ_ROUTE_WDT_IRQ_PRI_INT2 | MCU_IRQ_ROUTE_DDC_IRQ_PRI_INT1);
	/* no stale INT2 request before the enable (Q8) */
	EXIF &= (uint8_t)(0xFFu ^ SFR_EXIF_IE2_MASK);
	/* INT2 enable */
	EIE = 0x01u;
	/* threshold bits 11:8 = 0xF, no mask */
	reg_wr_byte(WDT_THR_H, WDT_THR_H_THR_H_MAX | WDT_THR_H_MASK_H_NONE);
	/* threshold bits 7:0 */
	reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);
	/* no mask */
	reg_wr_byte(WDT_THR_MASK_L, WDT_THR_MASK_L_WATCHDOG_TIMER_THRESHOLD_MASK_NONE);
	/* timer mode, latch strobe */
	reg_wr_byte(WDT_TIMER_CFG, WDT_TIMER_CFG_TIMER_MODE_ON | WDT_TIMER_CFG_LATCH_STROBE);
	/* enable, clear, N = 8 */
	wdt_kick();
	/* clear the match flag, timer mode, latch strobe */
	reg_wr_byte(WDT_TIMER_CFG, WDT_TIMER_CFG_OVF_FLAG_CLEAR | WDT_TIMER_CFG_TIMER_MODE_ON |
					   WDT_TIMER_CFG_LATCH_STROBE);
	wdt_irq_on();
	/* clear a stale INT2 request */
	EXIF &= (uint8_t)(0xFFu ^ SFR_EXIF_IE2_MASK);
}
