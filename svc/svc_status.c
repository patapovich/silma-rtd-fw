// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Status service: stack high-water mark every 100 ms (spec/debug_slave.md, status block 0x1A, error
 * bit 3).
 */
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "svc/svc.h"

#define STATUS_PERIOD_MS 100u
#define STACK_FILL       0xA5u /* crt0 fills the stack area with this */
#define STACK_LOW        0x80u /* stack area IRAM 0x80 up to the IDATA area (crt0) */
/* the last byte of the stack area, below the IDATA area (Makefile IDATA_LOC, budget [idata]) */
#define STACK_TOP ((uint8_t)(SILMA_IDATA_LOC - 1u))
/* the top 8 bytes of the stack area: reaching them sets error bit 3 */
#define STACK_CANARY ((uint8_t)(SILMA_IDATA_LOC - 8u))

#define IRAM(a) (*(volatile uint8_t IDATA *)(uint8_t)(a))

static void stack_scan(void)
{
	uint8_t a = STACK_TOP;

	while (a >= STACK_LOW && IRAM(a) == STACK_FILL)
		a--;
	/* a = highest address no longer holding the fill byte (0x7F: stack never used) */
	st_blk[ST_STACK_HW] = a;
	if (a >= STACK_CANARY)
		st_set_error(ERR_STACK);
}

void svc_status_run(uint8_t ev)
{
	if (ev == EV_START || ev == EV_TIMER) {
		stack_scan();
		k_timer_start(TMR_STATUS, STATUS_PERIOD_MS);
	}
}
