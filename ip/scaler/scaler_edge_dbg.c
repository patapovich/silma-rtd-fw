// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The time of a display enable stop on the time base of the backlight PWM (spec/backlight.md
 * "Frame lock"): DEBUG images with the PWM, not DP. Code bank 6.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/bl_pwm.h"
#include "ip/scaler/scaler.h"
#include "kernel/k.h"

#if SILMA_BL_SYNC
#define EDGE_MIDDLE 2u /* the edge is taken at the middle between the two polls */

/* the result of scaler_den_stop_time(): not on the stack, IRAM is full */
uint16_t XDATA scaler_edge_at;

uint16_t scaler_den_stop_time(uint8_t ms) BANKED
{
	uint16_t t0 = k_now16();
	uint16_t last;

	/* as scaler_den_stop_wait(): write 1 to clear the stop flag only */
	reg_clear(SYS_IRQ_CTRL1_TOTAL_STOP_IRQ);
	last = bl_pwm_now();
	do {
		if (reg_ftest(SYS_IRQ_CTRL1_TOTAL_STOP_IRQ) != 0u) {
			/* the edge came between the last poll and now; an interrupt makes it long
			 */
			scaler_edge_at = bl_pwm_now();
			last = (uint16_t)(scaler_edge_at - last);
			scaler_edge_at -= last / EDGE_MIDDLE;
			return last;
		}
		last = bl_pwm_now();
	} while ((uint16_t)(k_now16() - t0) < ms);
	return SCALER_EDGE_NONE;
}
#endif
