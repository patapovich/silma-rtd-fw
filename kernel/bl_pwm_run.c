// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The body of the Timer1 handler: the edges of the backlight PWM (spec/backlight.md,
 * seq/bl_pwm.tsv). DEBUG images without LAB only. Entered from kernel/isr_timer1.s, which also
 * holds the two pin loops.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/gpio.h"
#include "hal/bl_pwm.h"
#include "kernel/dbg_cmd.h"
#include "kernel/kshared.h"

/* counts after its time from which the end of a pulse is late */
#define LATE_COUNTS BL_PWM_US(BL_PWM_LATE_US)
/* constants that kernel/isr_timer1.s repeats: each has to be the number in that file */
#define ASM_LEAD        170u
#define ASM_LATE_MAX_AT 0x3Au
#define ASM_PERIODS_AT  0x3Cu
#define ASM_LATE        15u
#define ASM_AHEAD_US    4u
#define ASM_AHEAD       30u
STATIC_ASSERT(BL_PWM_LEAD == ASM_LEAD, "kernel/isr_timer1.s takes the same lead");
STATIC_ASSERT(ST_BL_LATE_MAX == ASM_LATE_MAX_AT && ST_BL_PERIODS == ASM_PERIODS_AT,
	      "and the same status bytes");
STATIC_ASSERT(LATE_COUNTS == ASM_LATE, "and sends every end later than this to bl_pwm_run()");
STATIC_ASSERT(BL_PWM_US(ASM_AHEAD_US) == ASM_AHEAD, "and starts a pulse 4 us ahead");
STATIC_ASSERT(BL_PWM_PART + (BL_PWM_PART_MAX << 1) > BL_PWM_SHORT_MAX, "two parts and the rest");

/*
 * a start later than this (96 us) moves the pulses after it as well. The first
 * run with a new duty comes from the flash and is often more than 35 us late (42 us seen); that
 * must not move the PWM against its frequency. At most a quarter of a period at the highest
 * frequency: the longer phase, at least half of a period, gives way
 */
#define START_LATE_MAX 700u
STATIC_ASSERT((BL_PWM_CYCLE_HZ / DBG_BL_FREQ_MAX_HZ >> 2) >= START_LATE_MAX,
	      "a quarter of a period");

/* scratch of the handler: XDATA statics, as in kernel/isr_exint1.c */
static uint8_t XDATA hi;
static uint8_t XDATA lo;
static uint16_t XDATA now;
static uint16_t XDATA over;

/* Timer0 into now; it runs on, so the high byte is read before and after the low byte */
#define T0_READ()                  \
	do {                       \
		hi = TH0;          \
		lo = TL0;          \
		if (hi != TH0) {   \
			hi = TH0;  \
			lo = TL0;  \
		}                  \
		now = U16(hi, lo); \
	} while (0)

/* the next interrupt @ahead counts before the Timer0 time @at, or at once */
#define RUN_AT(at, ahead)                                 \
	do {                                              \
		k_bl_t.wake = (uint16_t)((at) - (ahead)); \
		bl_wake_set();                            \
	} while (0)

/* 100 %: the pin is on, steady from here */
static void steady(void)
{
	ET1 = 0;
	TR1 = 0;
	TR0 = 0;
	IP = SFR_IP_PT2_MASK;
	k_bl_run = 0;
	st_blk[ST_BL_STATE] = BL_STATE_STEADY;
}

/* counts between the time an edge was made and now, at most 255 */
#define SINCE_MADE() ((uint8_t)(LO8(now) - k_bl_made))

/* start the pulse now; the time of its end, from the real start, into k_bl_t.edge */
static void pulse_start(void)
{
	k_bl_to_off = k_bl_dark;
	bl_edge_now();
	T0_READ();
	now -= SINCE_MADE();
	k_bl_t.edge = (uint16_t)(now + k_bl_t.pulse);
	k_bl_to_off = !k_bl_dark;
	k_bl_in_pulse = 1;
}

/* how late the end of the pulse was made, at most 255 counts, into over */
#define END_OVER() (over = (uint8_t)(k_bl_made - LO8(k_bl_t.edge)))

/* wait here for the end of the running pulse at k_bl_t.edge, as its interrupt would, and make it */
static void pulse_end(void)
{
	RUN_AT(k_bl_t.edge, BL_PWM_LEAD);
	while (!TF1)
		;
	bl_edge_at();
}

/* make the whole pulse now */
static void pulse_short(void)
{
	k_bl_to_off = k_bl_dark;
	k_bl_part[1] = 0u;
	if (k_bl_t.pulse > BL_PWM_PART) {
		over = (uint16_t)(k_bl_t.pulse - BL_PWM_PART);
		if (over > BL_PWM_PART_MAX) {
			k_bl_part[1] = LO8((uint16_t)(over - BL_PWM_PART_MAX));
			over = BL_PWM_PART_MAX;
		}
		k_bl_part[0] = LO8(over);
		k_bl_rest = BL_PWM_PART;
	} else {
		k_bl_part[0] = 0u;
		k_bl_rest = LO8(k_bl_t.pulse);
	}
	bl_pulse_short();
	if (k_bl_dark && k_bl_new) {
		/* its end may start a light pulse (bl_pwm_run()): the whole due time */
		T0_READ();
		k_bl_t.edge = (uint16_t)(now - (uint8_t)(LO8(now) - LO8(k_bl_t.edge)));
	}
}

/* the pulse has ended, over counts late: one more period */
static void pulse_count(void)
{
	k_bl_in_pulse = 0;
	if (over > LATE_COUNTS) {
		if (++st_blk[ST_BL_LATE + 1u] == 0u)
			++st_blk[ST_BL_LATE];
	}
	if (over > U16(st_blk[ST_BL_LATE_MAX], st_blk[ST_BL_LATE_MAX + 1u])) {
		st_blk[ST_BL_LATE_MAX] = HI8(over);
		st_blk[ST_BL_LATE_MAX + 1u] = LO8(over);
	}
	if (++st_blk[ST_BL_PERIODS + 1u] == 0u)
		++st_blk[ST_BL_PERIODS];
}

/* the next duty into force */
static void duty_take(void)
{
	k_bl_new = 0;
	k_bl_t.pulse = k_bl_next_pulse;
	k_bl_t.period = k_bl_next_period;
	k_bl_dark = k_bl_next_dark;
	k_bl_full = k_bl_next_full;
}

/**
 * bl_pwm_run() - one run of the Timer1 handler: an edge of the backlight PWM
 *
 * The shorter phase of a period is the pulse. Its start is made when the interrupt comes, its end
 * at an exact Timer0 count after the real start: the length of the pulse does not depend on the
 * code cache, only its place does. The starts follow the period, whatever their delays. A pulse of
 * at most BL_PWM_ONE_RUN counts ends in the same run.
 *
 * Every period starts with its rising edge (BLD.EDGE): a light pulse (ON, duty below 50 %) is the
 * start of its period, a dark pulse (OFF) its end, so the end of a dark pulse is the next period
 * start. A new duty is taken only at a period start and the period before it ends on its own
 * values, also when the duty crosses 50 %: from light to dark the period start is a bare rising
 * edge with the dark pulse at its end; from dark to light the light pulse starts with
 * the end of the dark one.
 *
 * This is the long way, for everything that is not the same in every period (k_bl_slow) and for a
 * late end of a pulse. The other periods stay in kernel/isr_timer1.s. Its code comes from the flash
 * and may take longer than a short pulse leaves before the interrupt for its end, so a pulse of at
 * most BL_PWM_LONG_RUN counts that starts here also ends here.
 *
 * Context: interrupt (Timer1, high priority); called by isr_timer1() only (kernel/isr_timer1.s).
 */
void bl_pwm_run(void)
{
	if (!k_bl_in_pulse) {
		if (k_bl_full || !k_bl_dark) {
			/* a period start, after the OFF phase of a light pulse: the pin is off */
			if (k_bl_new)
				duty_take();
			if (k_bl_full || k_bl_dark) {
				/* the rising edge: on for good, or the ON phase before a dark pulse
				 * (a late run shortens this ON phase once; the dark pulse keeps its
				 * planned start)
				 */
				k_bl_to_off = 0;
				bl_edge_now();
				if (k_bl_full) {
					steady();
					return;
				}
				k_bl_t.start += (uint16_t)(k_bl_t.period - k_bl_t.pulse);
				RUN_AT(k_bl_t.start, 0u);
				return;
			}
		}
		T0_READ();
		over = (uint16_t)(now - k_bl_t.start);
		if (over < BL_PWM_T_BELOW) {
			BL_START_NOTE(over);
			if (over > START_LATE_MAX) {
				BL_START_MOVED();
				k_bl_t.start = now;
			}
		}
		if (k_bl_t.pulse > BL_PWM_SHORT_MAX) {
			pulse_start();
			if (k_bl_t.pulse > BL_PWM_LONG_RUN) {
				RUN_AT(k_bl_t.edge, BL_PWM_LEAD);
				return;
			}
			pulse_end();
		} else {
			pulse_short();
		}
	} /* else isr_timer1() has just made the end of the pulse */
	END_OVER();
	if (k_bl_dark && k_bl_new && !k_bl_next_dark && !k_bl_next_full) {
		/* the light pulse of the next duty runs already, from the end of the dark one as
		 * made (due + over): its end first, then the books of the dark one
		 */
		k_bl_t.edge += (uint16_t)(over + k_bl_next_pulse);
		k_bl_to_off = 1;
		if (k_bl_next_pulse <= BL_PWM_LONG_RUN)
			pulse_end();
		pulse_count();
		k_bl_t.start += k_bl_t.pulse;
		duty_take();
		if (k_bl_t.pulse > BL_PWM_LONG_RUN) {
			k_bl_in_pulse = 1;
			k_bl_slow = 0;
			RUN_AT(k_bl_t.edge, BL_PWM_LEAD);
			return;
		}
		END_OVER();
	}
	pulse_count();
	if (!k_bl_dark) {
		/* a light pulse has ended: off for the rest of its period */
		k_bl_t.start += k_bl_t.period;
	} else {
		/* a dark pulse has ended: the pin is on, a period starts */
		k_bl_t.start += k_bl_t.pulse;
		if (k_bl_new) {
			duty_take();
			if (k_bl_full) {
				steady();
				return;
			}
		}
		k_bl_t.start += (uint16_t)(k_bl_t.period - k_bl_t.pulse);
	}
	k_bl_slow = k_bl_full || k_bl_new || k_bl_t.pulse <= BL_PWM_ONE_RUN;
	RUN_AT(k_bl_t.start, 0u);
}
