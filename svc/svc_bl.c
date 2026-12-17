// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The brightness boundary of the backlight (spec/backlight.md BLD.DDC, BLD.CURVE, "Release slice"):
 * every side that sets a brightness (the firmware menu, later the settings store and DDC/CI) ends
 * here. Slice 2 (BL-109, the perceptual curve) replaces the body only. code bank 5.
 */
#include "port/compiler.h"
#include "hal/bl_pwm.h"
#include "svc/svc.h"

/* until the curve of slice 2: duty = brightness, 0 % = the lowest duty (BLD.CURVE: not off)
 */
#define BL_DUTY_LOWEST 1u
/* brightness is 0-100 % (spec/backlight.md BLD.DDC); more is clamped here, the boundary */
#define BL_PCT_MAX 100u

#if SILMA_BL_PWM
void svc_bl_brightness(uint8_t pct) BANKED
{
	if (pct > BL_PCT_MAX)
		pct = BL_PCT_MAX;
	bl_pwm_set(pct < BL_DUTY_LOWEST ? BL_DUTY_LOWEST : pct, svc_panel_bl_lit());
}
#else
void svc_bl_brightness(uint8_t pct) BANKED
{
	(void)pct; /* no PWM in this image: the menu keeps the value */
}
#endif
