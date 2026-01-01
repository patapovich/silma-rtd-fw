// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Timer2 handler (vector 0x2B, high priority): 1 ms tick and the watchdog kick.
 * The kick (FFEA = 0xC7) is written only while the main loop checked in less than
 * WDT_CHECKIN_MAX_MS ago and the crash path has not stopped kicking (spec/watchdog.md). While a CEC
 * frame is on the line the timer overflows every 0.1 ms and every tenth overflow is the tick
 * (hal/cec_isr.h, DEBUG images). No calls, no runtime helpers.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/cec_isr.h"
#include "hal/led_soft.h"
#include "kernel/kshared.h"
#include "kernel/wdt.h"

void isr_timer2(void) __interrupt(VEC_TIMER2)
{
	uint8_t fff4 = reg_rd(MCU_SCA_IND_ADDR_REG);

	TF2 = 0;
	EXF2 = 0;
	if (CEC_ISR_FAST()) {
		CEC_ISR_STEP();
		if (CEC_ISR_MORE())
			return; /* no kernel tick */
		CEC_ISR_AGAIN();
	}
	if (++k_tick[3] == 0u) {
		if (++k_tick[2] == 0u) {
			if (++k_tick[1] == 0u)
				++k_tick[0];
		}
	}
	if (k_checkin) {
		k_checkin = 0;
		k_age = 0u;
	} else if (k_age != U16_MAX) {
		k_age++;
	}
	if (!k_wdt_stop && k_age < WDT_CHECKIN_MAX_MS)
		wdt_kick();
	else if (++st_blk[ST_WITHHELD + 1u] == 0u)
		++st_blk[ST_WITHHELD];
	st_blk[ST_TICK] = k_tick[0];
	st_blk[ST_TICK + 1u] = k_tick[1];
	st_blk[ST_TICK + BE32_15_8] = k_tick[2];
	st_blk[ST_TICK + BE32_7_0] = k_tick[3];
	st_blk[ST_AGE] = HI8(k_age);
	st_blk[ST_AGE + 1u] = LO8(k_age);
	/*
	 * the green LED's software PWM (spec/led.md "Green LED"): lit at slot 0, dark at slot n,
	 * nothing in the other slots; one byte test while it is off
	 */
	if (LED_SOFT_IMAGE && k_led_p != 0u)
		LED_SOFT_SLOT();
	CEC_ISR_TICK();
	reg_wr(MCU_SCA_IND_ADDR_REG, fff4);
}
