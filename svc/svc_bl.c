// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The brightness boundary of the backlight (spec/backlight.md BLD.DDC, BLD.CURVE, "Release slice"):
 * every side that sets a brightness (the firmware menu, the settings store and so DDC/CI) ends
 * here. code bank 5.
 */
#include "port/compiler.h"
#include "hal/bl_pwm.h"
#include "svc/svc.h"

/* brightness is 0-100 % (spec/backlight.md BLD.DDC); more is clamped here, the boundary */
#define BL_PCT_MAX 100u

#if SILMA_BL_PWM
/*
 * BLD.CURVE: the brightness is the CIE lightness L* (0-100) and the light its relative luminance
 * Y = ((L* + 16) / 116)^3, below L* = 8 the straight part Y = L* x 27 / 24389. 116^3 is
 * 64 x 24389, so both parts share the divisor.
 */
#define LSTAR_KNEE      8u /* the end of the straight part */
#define LSTAR_OFFSET    16u
#define LSTAR_SLOPE     27u     /* kappa = 24389 / 27 */
#define LSTAR_CUBE      24389UL /* 29^3 = 116^3 / 64 */
#define LSTAR_CUBE_PART 64u     /* 116^3 / 29^3 */
/* the straight part's factor of one per cent, 27 x 0x8000 = 884736: needs 32 bits */
#define LSTAR_STRAIGHT ((uint32_t)LSTAR_SLOPE * (uint32_t)BL_PWM_LEVEL_FULL)
/* rounded to the nearest level */
#define LSTAR_ROUND (LSTAR_CUBE / 2u)

void svc_bl_brightness(uint8_t pct) BANKED
{
	uint32_t y;

	if (pct > BL_PCT_MAX)
		pct = BL_PCT_MAX;
	if (pct <= LSTAR_KNEE) {
		/*
		 * (osd3 pwm1b): SDCC folded LSTAR_SLOPE x BL_PWM_LEVEL_FULL
		 * in 16 bits (0x8000), so 1-8 % all gave the lowest light: the product is a
		 * 32-bit constant of its own
		 */
		y = (uint32_t)pct * LSTAR_STRAIGHT;
	} else {
		y = (uint32_t)(pct + LSTAR_OFFSET);
		y = y * y * y * (BL_PWM_LEVEL_FULL / LSTAR_CUBE_PART);
	}
	/* 0 % = the lowest steady light (BLD.CURVE: not off), 100 % = steady on */
	bl_pwm_level((uint16_t)((y + LSTAR_ROUND) / LSTAR_CUBE), svc_panel_bl_lit());
}
#else
void svc_bl_brightness(uint8_t pct) BANKED
{
	(void)pct; /* no PWM in this image: the menu keeps the value */
}
#endif
