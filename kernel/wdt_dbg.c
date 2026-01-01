// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Watchdog test hangs of the debug commands C5 01 / C5 02 (bench B0.3, OF-WDT-*), DEBUG builds
 * only.
 */
#include "chip_sfr.h"
#include "kernel/wdt.h"

/**
 * wdt_test_hang() - spin forever without checking in, to test a watchdog path
 * @irq_off: true: interrupts off as well (the hardware watchdog); false: the INT2 crash path
 *
 * Context: main context, DEBUG builds; never returns.
 */
void wdt_test_hang(bool irq_off)
{
	if (irq_off)
		EA = 0;
	for (;;)
		;
}
