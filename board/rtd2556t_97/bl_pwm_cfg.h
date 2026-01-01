/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* The backlight PWM of the RTD2556T 9.7 inch board for hal/bl_hw.c, included by board_pins.h */
#ifndef SILMA_BOARD_RTD2556T_97_BL_PWM_CFG_H
#define SILMA_BOARD_RTD2556T_97_BL_PWM_CFG_H

/*
 * The brightness of the full firmware (hal/bl_hw.c): PWM5 on P6.5, the enable is P6.4. The pin
 * high is dark: the duty register of the factory firmware runs against its brightness value
 *, and a board of the same chip and pins is at full light with a duty of 0
 * (@f578296)
 */
#define BOARD_BL_PWM_CH      PWM5 /* channel, and the two that share its registers (hal/pwm.h) */
#define BOARD_BL_PWM_PAIR    PWM45
#define BOARD_BL_PWM_PLAIN() pwm5_plain()
#define BOARD_BL_PWM_DARK()  pwm_level_high(BOARD_BL_PWM_CH)
/*
 * spec/backlight.md "Hardware PWM": the crystal / 4096 = 3496 Hz for every brightness, the
 * highest a 12-bit duty gets from the crystal, 4.4 Hz from a multiple of a frame rate (BLD.DARK)
 */
#define BOARD_BL_PWM_DIV2 0u
/*
 * 165 of 4096 counts, 11.5 us, is the shortest pulse the LED driver of this board
 * makes light of, by eye; 0 % and the curve begin there
 */
#define BOARD_BL_PWM_ON_MIN 165u

#endif /* SILMA_BOARD_RTD2556T_97_BL_PWM_CFG_H */
