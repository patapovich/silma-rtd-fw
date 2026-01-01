// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the backlight level arithmetic (lib/bl_duty.c, compiled in) as the PWM's main half
 * uses it (hal/bl_pwm.c, compiled in; spec/backlight.md BLD.CURVE, BLD.DARK, BLD.RES): for every
 * level the pulse limits, the light (share of the ON time) against the line from the dark end to
 * the shortest OFF time, the frequency of the dark end away from the multiples of the frame rates;
 * the same at other frequencies and limits; a raw duty keeps the set frequency. The edges
 * themselves are checked on the emulator and the board.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* as the Makefile's rule sets it; the static check of the tests passes no build flags */
#ifndef SILMA_BL_PWM
#define SILMA_BL_PWM 1
#define SILMA_DEBUG  1 /* with the frame lock, bl_pwm_period() */
#endif
#include "port/compiler.h"
#include "tests/host/expect.h"

/* the target's keywords */
#define __bit   uint8_t
#define __at(a) /* placed by the linker on the target */
#define __critical
#define __naked
#define __interrupt(n)
/* the registers as plain bytes */
static volatile uint8_t TH0, TL0, TH1, TL1, TR0, TR1, TF1, IP, ET1;

#include "lib/bl_duty.c"
#include "hal/bl_pwm.c"

volatile uint8_t XDATA st_blk[ST_SIZE];

void st_put8(uint8_t off, uint8_t v)
{
	st_blk[off] = v;
}

void st_put16(uint8_t off, uint16_t v)
{
	st_blk[off] = HI8(v);
	st_blk[off + 1u] = LO8(v);
}

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define FULL          BL_PWM_LEVEL_FULL
/* spec/backlight.md BLD.DARK: Hz to a multiple of a frame rate, less the rounding of the period */
#define BEAT_MIN 3.49

/* the next duty as handed to the handler */
static double on_got, period_got, light_got;

static void got(void)
{
	period_got = k_bl_next_period;
	on_got = k_bl_next_dark ? period_got - k_bl_next_pulse : k_bl_next_pulse;
	light_got = on_got / period_got;
}

/* Hz from @hz to the nearest multiple of the frame rate @rate */
static double beat(double hz, double rate)
{
	return fabs(hz - rate * floor(hz / rate + 0.5));
}

/* every level at one setting of the PWM */
static void levels(unsigned int hz0, unsigned int on_us, unsigned int off_us, unsigned int step)
{
	static const double rates[] = { 24.0, 25.0, 30.0, 48.0, 50.0, 60.0 };
	double cyc = (double)BL_PWM_CYCLE_HZ;
	double base_n = floor(cyc / hz0 + 0.5);
	double low_n = ceil(on_us * cyc / 1e6) + BL_PWM_MARGIN;
	double high_n = base_n - ceil(off_us * cyc / 1e6) - BL_PWM_MARGIN;
	double dark = low_n * BL_FLOOR_HZ / cyc; /* the light of level 0 */
	double prev = 0.0;
	unsigned int l, r;

	for (l = 0u; l < FULL; l += step) {
		double want = dark + (high_n / base_n - dark) * l / FULL;
		double hz;

		bl_pwm_level((uint16_t)l, false);
		got();
		hz = cyc / period_got;
		EXPECT(on_got >= low_n && period_got - on_got >= base_n - high_n,
		       "%u Hz %u us level %u: ON %g of %g", hz0, on_us, l, on_got, period_got);
		/* half a count of the ON time or the period, and 1/8 count of the arithmetic */
		EXPECT(fabs(light_got - want) <= 0.6 * want / low_n + 0.2 / base_n,
		       "%u Hz %u us level %u: light %.6f, want %.6f", hz0, on_us, l, light_got,
		       want);
		EXPECT(light_got >= prev - 1.1 * prev / low_n, "level %u: less light", l);
		prev = light_got;
		EXPECT(period_got < 0x8000u && hz > BL_FLOOR_HZ - BL_BEAT_HZ, "level %u: %.1f Hz",
		       l, hz);
		EXPECT(fabs(U16(st_blk[ST_BL_FREQ], st_blk[ST_BL_FREQ + 1u]) - hz) <= 0.51,
		       "level %u: status %u Hz, is %.1f", l,
		       U16(st_blk[ST_BL_FREQ], st_blk[ST_BL_FREQ + 1u]), hz);
		EXPECT(U16(st_blk[ST_BL_ON], st_blk[ST_BL_ON + 1u]) == on_got, "level %u: status",
		       l);
		if (period_got == base_n) /* the whole period of the set frequency */
			continue;
		for (r = 0u; r < ARRAY_SIZE(rates); r++)
			EXPECT(beat(hz, rates[r]) >= BEAT_MIN,
			       "level %u: %.1f Hz near a multiple of %g", l, hz, rates[r]);
	}
}

int main(void)
{
	static const unsigned int tune[][3] = { { 1000u, 75u, 41u },  { 2400u, 75u, 41u },
						{ 1000u, 20u, 20u },  { 1000u, 250u, 20u },
						{ 1000u, 20u, 250u }, { 2400u, 20u, 20u },
						{ 2400u, 250u, 41u } };
	unsigned int i;

	/* the defaults, every level */
	levels(BL_PWM_FREQ_HZ, BL_PWM_ON_MIN_US, BL_PWM_OFF_MIN_US, 1u);
	bl_pwm_level(0u, false);
	got();
	EXPECT(on_got == 551.0 && fabs(light_got - 0.0240) < 0.0001, "dark end: ON %g, light %.4f",
	       on_got, light_got);
	bl_pwm_level(FULL - 1u, false);
	got();
	EXPECT(period_got == 4026.0 && on_got == 3724.0, "below 100 %%: %g of %g", on_got,
	       period_got);
	bl_pwm_level(FULL, false);
	EXPECT(k_bl_next_full && st_blk[ST_BL_DUTY] == PERCENT, "%s", "100 % is steady on");

	/* the frame lock keeps its period: the dark end stops at the shortest ON time in it */
	bl_pwm_period(4041u, false);
	for (i = 0u; i <= FULL; i += FULL / 64u) {
		bl_pwm_level((uint16_t)i, false);
		got();
		EXPECT(period_got == 4041.0 && on_got >= 551.0 && on_got <= 4041.0 - 302.0,
		       "locked, level %u: %g of %g", i, on_got, period_got);
	}
	bl_pwm_level(0u, false);
	got();
	EXPECT(on_got == 551.0, "locked, level 0: ON %g", on_got);
	bl_pwm_period(0u, false);
	got();
	EXPECT(fabs(light_got - 0.0240) < 0.0001, "unlocked: light %.4f", light_got);

	/* a raw duty keeps the set frequency */
	for (i = 1u; i < PERCENT; i++) {
		bl_pwm_set((uint8_t)i, false);
		got();
		EXPECT(period_got == 4026.0 && on_got >= 551.0 && on_got <= 3724.0,
		       "duty %u: %g of %g", i, on_got, period_got);
	}
	for (i = 0u; i < ARRAY_SIZE(tune); i++) {
		bl_pwm_tune((uint16_t)tune[i][0], (uint8_t)tune[i][1], (uint8_t)tune[i][2], false);
		levels(tune[i][0], tune[i][1], tune[i][2], 7u);
	}
	return expect_summary("test_bl_pwm");
}
