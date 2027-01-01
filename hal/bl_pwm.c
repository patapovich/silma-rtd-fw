// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Software PWM on the backlight enable pin, the main-context half (spec/backlight.md,
 * seq/bl_pwm.tsv). The handler is kernel/bl_pwm_run.c. Hand-over without masking interrupts: a
 * masked window would delay an edge. A double buffer: main clears k_bl_new, writes the next duty
 * (the k_bl_next_ shadows), sets k_bl_new last; the handler reads the next duty only while k_bl_new
 * is set, and only at a period start (BLD.EDGE, kernel/bl_pwm_run.c).
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/bl_pwm.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/bl_duty.h"

#define PERCENT 100u /* a duty is in percent */
/* half a divisor is added first: rounded to the nearest */
#define HALF 2u
/* a difference of 16-bit times from here on is one below 0 */
#define T_BELOW 0x8000u
/* duty: the value is the level of bl_pwm_level, not a per cent (no per cent is 255) */
#define BY_LEVEL 0xFFu

volatile uint16_t XDATA k_bl_next_pulse;
volatile uint16_t XDATA k_bl_next_period;
volatile __bit k_bl_next_dark;
volatile __bit k_bl_next_full;
volatile __bit k_bl_dark;
volatile __bit k_bl_full;
volatile struct bl_times PDATA k_bl_t;
volatile uint8_t XDATA k_bl_made;
volatile uint8_t XDATA k_bl_part[2];
volatile uint8_t XDATA k_bl_rest;
volatile __bit k_bl_to_off;
volatile __bit k_bl_in_pulse;
volatile __bit k_bl_slow;
volatile __bit k_bl_new;
volatile __bit k_bl_run;

static uint8_t XDATA duty;   /* per cent, or BY_LEVEL; 0 = no default loaded yet in this boot */
static uint16_t XDATA level; /* bl_pwm_level() while duty is BY_LEVEL */
static uint16_t XDATA freq;
static uint8_t XDATA on_min;
static uint8_t XDATA off_min;

/* Silma has no initialised RAM: the defaults are loaded at the first use after a boot */
static void defaults(void)
{
	if (duty != 0u)
		return;
	duty = PERCENT;
	freq = BL_PWM_FREQ_HZ;
	on_min = BL_PWM_ON_MIN_US;
	off_min = BL_PWM_OFF_MIN_US;
}

/* counts of one period, rounded */
static uint16_t period_counts(uint16_t freq_hz)
{
	return (uint16_t)((BL_PWM_CYCLE_HZ + freq_hz / HALF) / freq_hz);
}

/* counts of a limit: no pulse is shorter than the limit itself */
static uint16_t limit_counts(uint8_t us)
{
	return (uint16_t)(BL_PWM_US(us) + BL_PWM_MARGIN);
}

#if SILMA_BL_SYNC
volatile uint16_t XDATA k_bl_start_max;
volatile uint8_t XDATA k_bl_moved;

static uint16_t XDATA locked; /* bl_pwm_period(); 0 = the period of freq */
#define PERIOD_NOW() (locked != 0u ? locked : period_counts(freq))
/* a locked PWM keeps its period: no light below the shortest ON time at it */
#define DARK_HZ() (locked != 0u ? freq : BL_FLOOR_HZ)
#else
#define PERIOD_NOW() period_counts(freq)
#define DARK_HZ()    BL_FLOOR_HZ
#endif

/* the settings as the next duty; k_bl_new must be 0 */
static void phases_set(void)
{
	uint16_t period = PERIOD_NOW();
	/* hard limits until OF-BL-MINPULSE is measured (spec/backlight.md) */
	uint16_t low = limit_counts(on_min);
	uint16_t high = (uint16_t)(period - limit_counts(off_min));
	uint16_t on;

	st_put16(ST_BL_FREQ, freq);
	if (duty == BY_LEVEL) {
		k_bl_next_full = (level >= BL_PWM_LEVEL_FULL);
		bl_duty.clk = BL_PWM_CYCLE_HZ;
		bl_duty.level = level;
		bl_duty.low = low;
		bl_duty.high = high;
		bl_duty.floor_hz = DARK_HZ();
		bl_duty.hz = freq;
		bl_duty.period = period;
		bl_duty_level();
		period = bl_duty.period;
		on = bl_duty.on;
		st_put16(ST_BL_FREQ, bl_duty.hz);
	} else {
		on = (uint16_t)(((uint32_t)period * duty + PERCENT / HALF) / PERCENT);
		k_bl_next_full = (duty == PERCENT);
		if (on < low)
			on = low;
		if (on > high)
			on = high;
	}
	k_bl_next_period = period;
	k_bl_next_dark = (on > (uint16_t)(period - on));
	k_bl_next_pulse = k_bl_next_dark ? (uint16_t)(period - on) : on;
	/* the per cent set, or the one of a level, rounded */
	st_put8(ST_BL_DUTY,
		duty != BY_LEVEL ? duty :
		k_bl_next_full   ? (uint8_t)PERCENT :
				   (uint8_t)(((uint32_t)on * PERCENT + period / HALF) / period));
	st_put16(ST_BL_ON, k_bl_next_full ? period : on);
	st_put8(ST_BL_ON_MIN, on_min);
	st_put8(ST_BL_OFF_MIN, off_min);
}

/* hand the settings to the PWM; with the backlight off they wait for bl_pwm_start() */
static void apply(bool lit)
{
	k_bl_new = 0; /* from here the handler leaves the next duty and k_bl_run alone */
	phases_set();
	if (!lit)
		return;
	k_bl_new = 1;
	k_bl_slow = 1;
	/* asked after the hand-over: a PWM that has just ended at 100 % takes nothing any more */
	if (!k_bl_run) {
		k_bl_new = 0;
		bl_pwm_start();
	}
}

void bl_pwm_set(uint8_t percent, bool lit)
{
	defaults();
	duty = percent;
	apply(lit);
}

void bl_pwm_level(uint16_t value, bool lit)
{
	defaults();
	duty = BY_LEVEL;
	level = value;
	apply(lit);
}

void bl_pwm_tune(uint16_t freq_hz, uint8_t on_min_us, uint8_t off_min_us, bool lit)
{
	defaults();
	if (freq_hz == 0u)
		freq_hz = freq;
	if (on_min_us == 0u)
		on_min_us = on_min;
	if (off_min_us == 0u)
		off_min_us = off_min;
	if (on_min_us < BL_PWM_FLOOR_US)
		on_min_us = BL_PWM_FLOOR_US;
	if (off_min_us < BL_PWM_FLOOR_US)
		off_min_us = BL_PWM_FLOOR_US;
	if ((uint16_t)(limit_counts(on_min_us) + limit_counts(off_min_us)) > period_counts(freq_hz))
		return; /* the old values stay */
	freq = freq_hz;
	on_min = on_min_us;
	off_min = off_min_us;
	apply(lit);
}

void bl_pwm_start(void)
{
	uint16_t wait;

	if (duty == 0u) { /* first backlight of this boot */
		defaults();
		phases_set();
	}
	if (k_bl_next_full) {
		st_put8(ST_BL_STATE, BL_STATE_STEADY);
		return;
	}
	k_bl_t.pulse = k_bl_next_pulse;
	k_bl_t.period = k_bl_next_period;
	k_bl_dark = k_bl_next_dark;
	k_bl_full = 0;
	st_put16(ST_BL_LATE, 0u);
	st_put16(ST_BL_LATE_MAX, 0u);
	/* the pin is driven on: a whole ON phase first, as the pulse or before a dark one */
	k_bl_in_pulse = !k_bl_next_dark;
	k_bl_to_off = 1;
	k_bl_t.start = 0u;
	k_bl_t.edge = k_bl_next_pulse;
	wait = (uint16_t)(k_bl_next_period - k_bl_next_pulse);
	if (k_bl_next_dark)
		k_bl_t.start = wait;
	else
		wait = (k_bl_next_pulse > BL_PWM_LEAD) ? (uint16_t)(k_bl_next_pulse - BL_PWM_LEAD) :
							 1u;
	TR0 = 0;
	TR1 = 0;
	TH0 = 0u;
	TL0 = 0u;
	TH1 = HI8((uint16_t)(0u - wait));
	TL1 = LO8((uint16_t)(0u - wait));
	TF1 = 0;
	/* rule BLD.ISR: Timer2 low, or every tick could hold an edge back */
	IP = SFR_IP_PT1_MASK;
	k_bl_run = 1;
	k_bl_slow = 1;
	st_put8(ST_BL_STATE, BL_STATE_PWM);
	ET1 = 1;
	TR0 = 1;
	TR1 = 1;
}

void bl_pwm_stop(void)
{
	ET1 = 0;
	TR1 = 0;
	TR0 = 0;
	TF1 = 0;
	IP = SFR_IP_PT2_MASK; /* the tick high again, as timer2_start() */
	k_bl_run = 0;
	k_bl_new = 0;
	st_put8(ST_BL_STATE, BL_STATE_OFF);
}

uint16_t bl_pwm_quiet(void)
{
	uint8_t hi;
	uint8_t lo;

	if (!k_bl_run)
		return BL_PWM_QUIET_ALL;
	/* Timer1 counts up to its overflow (bl_wake_set()); a carry between the reads: again */
	hi = TH1;
	lo = TL1;
	if (hi != TH1) {
		hi = TH1;
		lo = TL1;
	}
	return (uint16_t)(0u - U16(hi, lo));
}

#if SILMA_BL_SYNC
void bl_pwm_period(uint16_t counts, bool lit)
{
	defaults();
	locked = counts;
	apply(lit);
}

uint16_t bl_pwm_now(void)
{
	uint8_t hi;
	uint8_t lo;

	/* a carry between the reads, also one in an interrupt: again */
	do {
		hi = TH0;
		lo = TL0;
	} while (hi != TH0);
	return U16(hi, lo);
}

void bl_pwm_starts_clear(void)
{
	/* three stores, well under the lead of a pulse end */
	__critical {
		k_bl_start_max = 0u;
		k_bl_moved = 0u;
	}
}

uint16_t bl_pwm_count(void)
{
	uint8_t hi;
	uint8_t lo;

	/* a carry between the reads: again */
	do {
		hi = st_blk[ST_BL_PERIODS];
		lo = st_blk[ST_BL_PERIODS + 1u];
	} while (hi != st_blk[ST_BL_PERIODS]);
	return U16(hi, lo);
}

uint16_t bl_pwm_phase(uint16_t at)
{
	uint16_t t;

	if (!k_bl_run)
		return BL_PWM_QUIET_ALL;
	/* the handler moves the start on: two equal reads are one value */
	do {
		t = k_bl_t.start;
	} while (t != k_bl_t.start);
	/* a dark pulse starts after the light: the rising edge is its end */
	if (k_bl_dark)
		t += k_bl_t.pulse;
	t = (uint16_t)(at - t);
	while (t >= T_BELOW)
		t += k_bl_t.period;
	while (t >= k_bl_t.period)
		t -= k_bl_t.period;
	return t;
}
#endif
