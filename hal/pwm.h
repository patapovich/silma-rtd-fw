/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The PWM block of the chip (MCU FF3A-FF54, spec/backlight.md "Hardware PWM"): the steps on one
 * channel, for every driver of the block. hal/led_pwm.c (red LED) and hal/bl_hw.c (backlight) are
 * made of them, so no two drivers write a register of the block in two ways, and none touches the
 * bits of another channel: every shared register is read, changed and written back.
 *
 * Which channel a driver has, its pin, frequency and level are the board's: the arguments ch (the
 * channel: PWM0, PWM5) and pair (the two channels of a shared register: PWM01, PWM45) are pasted
 * into the names of chip/<chip>/regs.tsv, so a channel without rows does not compile, and every
 * address is a constant the never-write gate sees. Expression macros, as those of hal/reg.h.
 *
 * The clock source (FF3A, which holds a watchdog enable too) is written by no driver: all channels
 * run from the crystal, in every power state.
 */
#ifndef SILMA_HAL_PWM_H
#define SILMA_HAL_PWM_H

#include "chip/chip.h" /* CHIP_XTAL_KHZ */
#include "chip_fields.h"
#include "hal/reg.h"
#include "port/compiler.h"

/* a 12-bit duty (FF53 bit of the channel = BITS12): a period of 4096 counts */
#define PWM_PERIOD 4096u
/* the largest second divider value, 12 bits */
#define PWM_DIV2_MAX 4095u
/* the source of a channel at reset is the crystal */
#define PWM_SRC_HZ (CHIP_XTAL_KHZ * 1000UL)
/* source counts of a period with the second divider value n (it divides by n + 1) */
#define PWM_SRC_COUNTS(n) (((uint32_t)(n) + 1u) * PWM_PERIOD)
/* the frequency behind it, rounded */
#define PWM_FREQ_HZ(n) ((uint16_t)((PWM_SRC_HZ + PWM_SRC_COUNTS(n) / 2u) / PWM_SRC_COUNTS(n)))

/* the names, the arguments expanded first: a register of a channel or pair, a field of one */
#define PWM_REG_(c, name)              MCU_##c##name
#define PWM_REG(c, name)               PWM_REG_(c, name)
#define PWM_FLD_(reg, ch, name)        MCU_##reg##ch##name
#define PWM_FLD(reg, ch, name)         PWM_FLD_(reg, ch, name)
#define PWM_PFLD_(pair, reg, ch, name) MCU_##pair##reg##ch##name
#define PWM_PFLD(pair, reg, ch, name)  PWM_PFLD_(pair, reg, ch, name)

/* the second divider (12 bits) and the counter clock behind both dividers */
#define pwm_clock(ch, pair, n)                                                              \
	(reg_upd(PWM_REG(pair, _DIV2_HI_REG), PWM_PFLD(pair, _DIV2_HI_, ch, _DIV2_HI_MASK), \
		 HI8(n)),                                                                   \
	 reg_wr(PWM_REG(ch, _DIV2_LO_REG), LO8(n)),                                         \
	 reg_upd(MCU_PWM_CLK_STAGE_REG, PWM_FLD(PWM_CLK_STAGE_, ch, _STAGE2_MASK),          \
		 PWM_FLD(PWM_CLK_STAGE_, ch, _STAGE2_DIV2)))

/*
 * the second divider's low byte alone, on a running channel: the share of the duty counts in the
 * period stays, the frequency changes
 */
#define pwm_div2_lo(ch, n)                                      \
	do {                                                    \
		if (reg_rd(PWM_REG(ch, _DIV2_LO_REG)) != (n))   \
			reg_wr(PWM_REG(ch, _DIV2_LO_REG), (n)); \
	} while (0)

/* the pin during the duty counts of a period: low, or high */
#define pwm_level_low(ch)                                                             \
	reg_upd(MCU_PWM_OUT_LEVEL_REG, PWM_FLD(PWM_OUT_LEVEL_, ch, _ACTIVE_LOW_MASK), \
		PWM_FLD(PWM_OUT_LEVEL_, ch, _ACTIVE_LOW_LOW))
#define pwm_level_high(ch)                                                            \
	reg_upd(MCU_PWM_OUT_LEVEL_REG, PWM_FLD(PWM_OUT_LEVEL_, ch, _ACTIVE_LOW_MASK), \
		PWM_FLD(PWM_OUT_LEVEL_, ch, _ACTIVE_LOW_HIGH))

/*
 * a duty of 0 to PWM_PERIOD - 1 counts: bits 3:0, then 11:4, whose write loads all twelve. A
 * running channel takes it at the end of its period
 */
#define pwm_duty(ch, pair, duty)                                                            \
	(reg_upd(PWM_REG(pair, _DUTY_LO_REG), PWM_PFLD(pair, _DUTY_LO_, ch, _DUTY_LO_MASK), \
		 (uint8_t)(LO8(duty) << PWM_PFLD(pair, _DUTY_LO_, ch, _DUTY_LO_SHIFT))),    \
	 reg_wr(PWM_REG(ch, _DUTY_HI_REG),                                                  \
		REG_VFROM(duty, PWM_PFLD(pair, _DUTY_LO_, ch, _DUTY_LO_WIDTH))))

/* the channel on or off; one that is off rests at the level outside its duty */
#define pwm_on(ch)                                                      \
	reg_upd(MCU_PWM_ENABLE_REG, PWM_FLD(PWM_ENABLE_, ch, _EN_MASK), \
		PWM_FLD(PWM_ENABLE_, ch, _EN_ON))
#define pwm_off(ch)                                                     \
	reg_upd(MCU_PWM_ENABLE_REG, PWM_FLD(PWM_ENABLE_, ch, _EN_MASK), \
		PWM_FLD(PWM_ENABLE_, ch, _EN_OFF))

/*
 * PWM0 as the steps above take it, whatever the block held before: no first divider, 12 bits, no
 * restart at a frame, a duty in force by the write of its high byte. hal/led_pwm.c leaves these at
 * their reset values (spec/led.md)
 */
#define pwm0_plain()                                                                  \
	(reg_upd(MCU_PWM_DIV1_REG, MCU_PWM_DIV1_PWM0_DIV1_MASK, REG_FIELDS_OFF),      \
	 reg_upd(MCU_PWM_DUTY_WIDTH_REG, MCU_PWM_DUTY_WIDTH_PWM0_DUTY_8BIT_MASK,      \
		 MCU_PWM_DUTY_WIDTH_PWM0_DUTY_8BIT_BITS12),                           \
	 reg_upd(MCU_PWM_FRAME_RESET_REG, MCU_PWM_FRAME_RESET_PWM0_FRAME_RST_MASK,    \
		 MCU_PWM_FRAME_RESET_PWM0_FRAME_RST_OFF),                             \
	 reg_upd(MCU_PWM_ENABLE_REG,                                                  \
		 MCU_PWM_ENABLE_WIDTH_DBUF_MASK | MCU_PWM_ENABLE_LOW_NIBBLE_OFF_MASK, \
		 REG_FIELDS_OFF))

#ifdef MCU_PWM_COUNT_MODE_REG
/*
 * PWM5 as the steps above take it, whatever the block held before: no first divider, 12 bits, no
 * restart at a frame, a duty and not a count, its output not a gate of another channel, a duty in
 * force by the write of its high byte
 */
#define pwm5_plain()                                                                  \
	(reg_upd(MCU_PWM45_DIV1_REG, MCU_PWM45_DIV1_PWM5_DIV1_MASK, REG_FIELDS_OFF),  \
	 reg_upd(MCU_PWM_DUTY_WIDTH_REG, MCU_PWM_DUTY_WIDTH_PWM5_DUTY_8BIT_MASK,      \
		 MCU_PWM_DUTY_WIDTH_PWM5_DUTY_8BIT_BITS12),                           \
	 reg_upd(MCU_PWM_FRAME_RESET_REG, MCU_PWM_FRAME_RESET_PWM5_FRAME_RST_MASK,    \
		 MCU_PWM_FRAME_RESET_PWM5_FRAME_RST_OFF),                             \
	 reg_upd(MCU_PWM_COUNT_MODE_REG, MCU_PWM_COUNT_MODE_PWM5_COUNT_MODE_MASK,     \
		 MCU_PWM_COUNT_MODE_PWM5_COUNT_MODE_DUTY),                            \
	 reg_upd(MCU_PWM_CLK_STAGE_REG, MCU_PWM_CLK_STAGE_PWM5_GATE_MASK,             \
		 MCU_PWM_CLK_STAGE_PWM5_GATE_OFF),                                    \
	 reg_upd(MCU_PWM_ENABLE_REG,                                                  \
		 MCU_PWM_ENABLE_WIDTH_DBUF_MASK | MCU_PWM_ENABLE_LOW_NIBBLE_OFF_MASK, \
		 REG_FIELDS_OFF))
#endif

#endif /* SILMA_HAL_PWM_H */
