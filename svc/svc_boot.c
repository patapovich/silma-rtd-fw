// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Boot record service: uptime every second; boot_count = 0 after 30 s in RUN (spec/debug_slave.md
 * rule 5).
 */
#include "kernel/k.h"
#include "kernel/bootrec.h"
#include "lib/records.h"
#include "svc/svc.h"

#define UPTIME_PERIOD_MS 1000u

void svc_boot_run(uint8_t ev)
{
	switch (ev) {
	case EV_START:
		k_timer_start(TMR_BOOT, UPTIME_PERIOD_MS);
		break;
	case EV_TIMER:
		bootrec_uptime();
		k_timer_start(TMR_BOOT, UPTIME_PERIOD_MS);
		break;
	case EV_RUN:
		k_timer_start(TMR_BOOT_STABLE, BOOT_STABLE_MS);
		break;
	case EV_STABLE:
		bootrec_stable();
		break;
	default:
		break;
	}
}
