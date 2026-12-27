/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Software PWM on the backlight enable pin (spec/backlight.md, spec/seq/bl_pwm.tsv): Timer1 and its
 * handler kernel/bl_pwm_run.c toggle BL_EN at one free-running frequency, a lower one at the dark
 * end of the brightness (BLD.DARK, lib/bl_duty.h); Timer0 is the time base. Release and DEBUG
 * images without LAB and with the RUN clock (SILMA_BL_PWM=1, set by the Makefile).
 *
 * A board with a brightness input beside the enable (BLD.METHOD hw-pwm) has the same functions from
 * hal/bl_hw.c, on a PWM of the chip (SILMA_BL_HW=1): of the notes below, those on Timer1, on the
 * pulse limits and on a frequency that changes are the software PWM's only.
 */
#ifndef SILMA_HAL_BL_PWM_H
#define SILMA_HAL_BL_PWM_H

#include "port/compiler.h"
#include "chip/chip.h"
#include "hal/clk.h"
#include "kernel/k.h" /* SILMA_BL_SYNC */
#include "lib/bl_duty.h"

/* the values after every boot */
/* spec/backlight.md: free-running, so away from every multiple of the frame rates */
#define BL_PWM_FREQ_HZ 1815u
/* shortest ON and OFF time that gave steady light */
#define BL_PWM_ON_MIN_US  75u
#define BL_PWM_OFF_MIN_US 41u
/* spec/backlight.md: no command sets a shorter ON or OFF time */
#define BL_PWM_FLOOR_US 20u
/* spec/backlight.md OF-BL-JITTER: an edge later than this counts as late */
#define BL_PWM_LATE_US 2u

/*
 * the Timer1 interrupt comes this many counts (23 us) before the end of a
 * pulse, for the time until the pin loop runs from the code cache; limit 220 (bl_edge_at())
 */
#define BL_PWM_LEAD 170u
/* a pulse up to this many counts (50 us) is made in one handler run; limit 400 */
#define BL_PWM_ONE_RUN 366u
/*
 * a pulse up to this many counts (110 us) that starts on the long way of the
 * handler ends in the same run: up to 75 us of code from the flash, the lead and 11 us of room
 */
#define BL_PWM_LONG_RUN 800u
/* bl_pulse_short waits for a longer one in parts, the last of this length */
#define BL_PWM_PART 180u
/* limit of bl_pulse_short() for the parts before the last one */
#define BL_PWM_PART_MAX 200u
/*
 * on the long way bl_pulse_short makes every pulse up to this many counts
 * (76 us): what comes after its start is in the pin loop, nothing that may miss in the code cache
 */
#define BL_PWM_SHORT_MAX 560u

/* a pulse can be this much shorter than set: added to both limits */
#define BL_PWM_MARGIN 2u

/* Timer0 and Timer1 count machine cycles of the RUN clock, as Timer2 does (t2_reload) */
#define BL_PWM_CYCLE_HZ (CHIP_MCU_RUN_KHZ * 1000UL / T2_CLKS_PER_CYCLE)
/* counts of a time, rounded up (a minimum stays a minimum) */
#define BL_PWM_US(us) ((uint16_t)(((us) * BL_PWM_CYCLE_HZ + 999999UL) / 1000000UL))

/**
 * bl_pwm_set() - set the backlight duty
 * @percent: 1-100 (checked by the caller, kernel/int1.h); 100 = steady on. The shortest ON and OFF
 * times limit the values between.
 * @lit: the backlight is on now
 *
 * A running PWM takes the new duty at the start of its next period: the running one ends on its old
 * values (BLD.EDGE). With the backlight off the value waits for bl_pwm_start().
 * Context: main context.
 */
void bl_pwm_set(uint8_t percent, bool lit);

/* bl_pwm_level(): steady on; every lower level is a point of the band below */
#define BL_PWM_LEVEL_FULL BL_LEVEL_FULL

/**
 * bl_pwm_level() - set the backlight as a level of the usable band (spec/backlight.md BLD.CURVE)
 * @level: 0 = the shortest ON time at BL_FLOOR_HZ, BL_PWM_LEVEL_FULL = steady on; between them the
 * share of the ON time in the period is linear in the level, up to the period less the shortest OFF
 * time, at the limits in force
 * @lit: the backlight is on now
 *
 * Where the share asks for less than the shortest ON time at the set frequency, the ON time stays
 * at its limit and the period grows (BLD.DARK). The light is about linear in the share, so a level
 * is a share of the light the PWM can make, and no step of the level falls into a dead band.
 * Takes effect as bl_pwm_set(). Context: main context.
 */
void bl_pwm_level(uint16_t level, bool lit);

/**
 * bl_pwm_tune() - set the PWM frequency or the shortest ON and OFF times
 * @freq_hz: frequency; 0 = keep. The caller has checked the range (kernel/int1.h)
 * @on_min_us: shortest ON time; 0 = keep
 * @off_min_us: shortest OFF time; 0 = keep
 * @lit: the backlight is on now
 *
 * A time below BL_PWM_FLOOR_US is raised to it. Changes nothing when the two times do not fit into
 * one period. Takes effect as bl_pwm_set().
 *
 * hal/bl_hw.c has it in DEBUG images of a board with BOARD_BL_PWM_DIVS: the first divider is
 * 3496 Hz / @freq_hz rounded, or the next one of that list; the shortest pulse has no floor;
 * @off_min_us is not used.
 * Context: main context.
 */
void bl_pwm_tune(uint16_t freq_hz, uint8_t on_min_us, uint8_t off_min_us, bool lit);

/**
 * bl_pwm_start() - start the PWM for the duty set before; at 100 % only report steady on
 *
 * Context: main context, with the backlight pin driven on. Raises the priority of Timer1 and lowers
 * that of Timer2.
 */
void bl_pwm_start(void);

/**
 * bl_pwm_stop() - stop the PWM; the pin keeps the level it has
 *
 * After the return no interrupt writes the pin, so the caller's backlight-off write is final.
 * Context: main context, before every backlight-off write (rule BLD.ORDER).
 */
void bl_pwm_stop(void);

#if SILMA_BL_SYNC
/**
 * bl_pwm_period() - debug: a period in counts in place of the frequency (C5 4D)
 * @counts: period in BL_PWM_US() units, near the one of BL_PWM_FREQ_HZ (the caller's check);
 * 0 = the frequency again
 * @lit: the backlight is on now
 *
 * Takes effect as bl_pwm_set(), at the next period start. Context: main context.
 */
void bl_pwm_period(uint16_t counts, bool lit);

/**
 * bl_pwm_now() - debug: the time base of the PWM (Timer0)
 *
 * Context: main context. Return: the count; it stands while the PWM does not run.
 */
uint16_t bl_pwm_now(void);

/**
 * bl_pwm_starts_clear() - debug: clear the record of late pulse starts (kernel/kshared.h)
 *
 * Context: main context.
 */
void bl_pwm_starts_clear(void);

/**
 * bl_pwm_count() - debug: the periods of the PWM since the boot, wraps (status byte 0x3C)
 *
 * Context: main context. Return: the count.
 */
uint16_t bl_pwm_count(void);

/**
 * bl_pwm_phase() - debug: where in its period the PWM was
 * @at: a time of bl_pwm_now(), at most a few periods old
 *
 * Context: main context. Return: counts from a rising edge of the light to @at, below the period;
 * BL_PWM_QUIET_ALL while the PWM does not run.
 */
uint16_t bl_pwm_phase(uint16_t at);
#endif

#if defined(SILMA_BL_HW) && SILMA_BL_HW
/**
 * bl_pwm_ready() - set the PWM up for the brightness set before and put it on its pin
 *
 * Nothing when it is there already. Context: main context, panel VCC on, at least 10 ms before the
 * backlight's enable (panel time T14).
 */
void bl_pwm_ready(void);

/**
 * bl_pwm_end() - let go of the pin and stop the PWM
 *
 * Context: main context, the backlight's enable off for at least 10 ms (panel time T15).
 */
void bl_pwm_end(void);
#endif

/* bl_pwm_quiet() without a running PWM: no edge to keep away from */
#define BL_PWM_QUIET_ALL 0xFFFFu

#if SILMA_BL_PWM && !(defined(SILMA_BL_HW) && SILMA_BL_HW)
/**
 * bl_pwm_quiet() - counts until the next Timer1 interrupt of the PWM (an edge, or the lead before
 * one)
 *
 * A flash program piece that stalls the MCU (spec/flash/README.md FL.STALL) starts only when its
 * stall ends before this (BLD.FLASH): the remaining Timer1 counts, read without masking.
 * Context: main context.
 * Return: the counts (BL_PWM_US() units), BL_PWM_QUIET_ALL while the PWM does not run.
 */
uint16_t bl_pwm_quiet(void);
#else
#define bl_pwm_quiet() BL_PWM_QUIET_ALL
#endif

#endif /* SILMA_HAL_BL_PWM_H */
