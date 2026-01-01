/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/* The backlight PWM of PCB800869 for hal/bl_hw.c, included by board_pins.h */
#ifndef SILMA_BOARD_PCB800869_BL_PWM_CFG_H
#define SILMA_BOARD_PCB800869_BL_PWM_CFG_H

/*
 * An image with BACKLIGHT=hw-pwm, for a board with the wire of spec/backlight.md "Board mod": PWM0
 * on pin 80 pulls the enable input of the boost converter low for the dark part of a period, BL_EN
 * still switches the light. Without the wire the light is always full.
 */
#define BOARD_BL_PWM_CH      PWM0 /* channel, and the two that share its registers (hal/pwm.h) */
#define BOARD_BL_PWM_PAIR    PWM01
#define BOARD_BL_PWM_PLAIN() pwm0_plain()
#define BOARD_BL_PWM_DARK()  pwm_level_low(BOARD_BL_PWM_CH)
/*
 * spec/backlight.md "Hardware PWM": the crystal / 11 / 4096 = 318 Hz, the frequency of the
 * software PWM at 0 %, which gave steady light with its shortest pulse
 */
#define BOARD_BL_PWM_DIV2 10u
/* the shortest pulse of steady light, 75 us: 98 of 4096 counts, 2.4 % of full light
 */
#define BOARD_BL_PWM_ON_MIN 98u

#endif /* SILMA_BOARD_PCB800869_BL_PWM_CFG_H */
