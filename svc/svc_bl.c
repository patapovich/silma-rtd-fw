// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The brightness boundary of the backlight (spec/backlight.md BLD.DDC, BLD.CURVE, "Release slice"):
 * every side that sets a brightness (the firmware menu, the settings store and so DDC/CI) ends
 * here. A new brightness is a ramp of BL_RAMP_MS in equal steps of lightness (BLD.RAMP), one step
 * per display frame: svc_osd has the frame edges (EV_OSD_RAMP) and calls svc_bl_frame() at them.
 * code bank 5.
 */
#include "port/compiler.h"
#include "hal/bl_pwm.h"
#include "kernel/k.h"
#include "svc/svc.h"

/* brightness is 0-100 % (spec/backlight.md BLD.DDC); more is clamped here, the boundary */
#define BL_PCT_MAX 100u

#if SILMA_BL_PWM
/*
 * BLD.CURVE: the brightness is the CIE lightness L* (0-100) and the light its relative luminance
 * Y = ((L* + 16) / 116)^3, below L* = 8 the straight part Y = L* x 27 / 24389. The
 * lightness is kept in eighths of a per cent: with x = 8 L* + 128 the level Y x 0x8000 is
 * x^3 / 29^3, because (8 x 116)^3 = 0x8000 x 29^3; so both parts share the divisor 29^3 = 24389.
 */
#define L8_PER_PCT   8u                        /* steps of the ramp in 1 % */
#define L8_MAX       (BL_PCT_MAX * L8_PER_PCT) /* 100 % */
#define LSTAR_KNEE   (8u * L8_PER_PCT)         /* the end of the straight part */
#define LSTAR_OFFSET (16u * L8_PER_PCT)
#define LSTAR_CUBE   24389UL /* 29^3 */
#define LSTAR_SLOPE  27u     /* kappa = 24389 / 27 */
/* the straight part's factor of one step, 27 x 0x8000 / 8 = 110592: needs 32 bits */
#define LSTAR_STRAIGHT ((uint32_t)LSTAR_SLOPE * ((uint32_t)BL_PWM_LEVEL_FULL / L8_PER_PCT))
/* rounded to the nearest level */
#define LSTAR_ROUND (LSTAR_CUBE / 2u)
STATIC_ASSERT((uint32_t)(L8_MAX + LSTAR_OFFSET) * (uint32_t)(L8_MAX + LSTAR_OFFSET) *
			      (uint32_t)(L8_MAX + LSTAR_OFFSET) ==
		      LSTAR_CUBE * (uint32_t)BL_PWM_LEVEL_FULL,
	      "the cube of 100 % is BL_PWM_LEVEL_FULL x 29^3");

/*
 * BLD.RAMP: a new brightness is reached in this time, the lightness moving evenly
 * [BL-187, 100-200 ms; longer than the key repeat (125 ms, spec/keys/timing.tsv), so a held
 * key moves the light without a stop between two repeats]
 */
#define BL_RAMP_MS 150u
/*
 * the most time one step counts (a frame at 15 Hz is under it; a longer stall stretches
 * the ramp): the distance, at most L8_MAX, times it stays within 16 bits
 */
#define BL_STEP_MS_MAX 75u
STATIC_ASSERT((UINT16_MAX - BL_RAMP_MS) / BL_STEP_MS_MAX >= L8_MAX, "a ramp step is 16-bit math");

/* L12: the one state of the module; zeroed at boot */
static struct {
	uint8_t set;    /* 0 = no brightness set in this boot: the PWM is at 100 % */
	uint8_t left;   /* ms to the end of the ramp, 0 = none runs */
	uint16_t shown; /* lightness the PWM has, in L8_PER_PCT steps */
	uint16_t goal;  /* lightness asked for */
	uint16_t t;     /* k_now16() at the last step, or at the ramp's start */
} XDATA bl;

/* the lightness bl.shown to the PWM: its luminance as a level of the usable band */
static void light(void)
{
	uint32_t y;

	if (bl.shown <= LSTAR_KNEE) {
		/*
		 * (osd3 pwm1b): SDCC folded a product of two 16-bit constants
		 * in 16 bits, so 1-8 % all gave the lowest light: the factor is a 32-bit constant
		 */
		y = (uint32_t)bl.shown * LSTAR_STRAIGHT;
	} else {
		y = (uint32_t)(bl.shown + LSTAR_OFFSET);
		y = y * y * y;
	}
	/* 0 % = the lowest steady light (BLD.CURVE: not off), 100 % = steady on */
	bl_pwm_level((uint16_t)((y + LSTAR_ROUND) / LSTAR_CUBE), svc_panel_bl_lit());
}

/* the brightness asked for, clamped, as the goal; the first one of a boot starts at 100 % */
static void goal_set(uint8_t pct)
{
	if (pct > BL_PCT_MAX)
		pct = BL_PCT_MAX;
	if (bl.set == 0u) {
		bl.set = 1u;
		bl.left = 0u;
		bl.shown = L8_MAX;
	}
	bl.goal = (uint16_t)pct * L8_PER_PCT;
}

/* the goal at once, a running ramp ends */
static void jump(void)
{
	bl.left = 0u;
	bl.shown = bl.goal;
	light();
}

void svc_bl_now(uint8_t pct) BANKED
{
	goal_set(pct);
	jump();
}

void svc_bl_brightness(uint8_t pct) BANKED
{
	uint16_t old = bl.goal;

	goal_set(pct);
	if (bl.left != 0u && bl.goal == old)
		return; /* the store hands the menu's value on: the ramp to it runs */
	/* no light to ramp, or no way to go: the PWM takes the value now */
	if (bl.goal == bl.shown || !svc_panel_bl_lit()) {
		jump();
		return;
	}
	if (bl.left == 0u)
		bl.t = k_now16();
	bl.left = BL_RAMP_MS; /* a new goal during a ramp: on from the light of now */
	k_post(SVC_OSD, EV_OSD_RAMP);
}

/* the share of @way that @dt of the bl.left ms takes, rounded */
static uint16_t share(uint16_t way, uint8_t dt)
{
	return (uint16_t)((uint16_t)(way * dt) + (bl.left >> 1u)) / bl.left;
}

/* @dt ms of the ramp, less than it has left; small functions: no compiler temporaries in IRAM */
static void step(uint8_t dt)
{
	uint16_t to;

	if (bl.goal > bl.shown)
		to = bl.shown + share(bl.goal - bl.shown, dt);
	else
		to = bl.shown - share(bl.shown - bl.goal, dt);
	bl.left -= dt;
	if (to == bl.shown)
		return;
	bl.shown = to;
	light();
}

/* ms since the last step, at most BL_STEP_MS_MAX; the next one counts from now */
static uint8_t since(void)
{
	uint16_t now = k_now16();
	uint16_t dt = (uint16_t)(now - bl.t);

	bl.t = now;
	return dt > BL_STEP_MS_MAX ? BL_STEP_MS_MAX : (uint8_t)dt;
}

uint8_t svc_bl_frame(void) BANKED
{
	uint8_t dt;

	if (bl.left == 0u)
		return 0u;
	dt = since();
	/* the time is over, or the backlight went off: the goal */
	if (dt >= bl.left || !svc_panel_bl_lit()) {
		jump();
		return 0u;
	}
	step(dt);
	return 1u;
}
#else
void svc_bl_brightness(uint8_t pct) BANKED
{
	(void)pct; /* no PWM in this image: the menu keeps the value */
}
#endif
