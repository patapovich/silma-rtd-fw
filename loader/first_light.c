// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The backlight of a first image (spec/first.md "The light look"), the only module that lets it on.
 * How long it stays on is the caller's: loader/first_colour.c or loader/first_show.c. Every value
 * is written as a constant, so that the write gate sees it (spec/first/writes_light.tsv).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/kshared.h"
#include "board_pins.h"
#include "loader/first_core.h"
#include "loader/first_look.h"
#include "loader/first_light.h"

#define LI_T_LIGHT 0x44u /* record number after those of loader/first_colour.c */
#define LI_REC_N   8u    /* its bytes */

#define LI_PWM_DIV 233u /* 14.318 MHz / 233 / 256 = 240 Hz, four times the frame rate */
#define LI_DUTY    127u /* half, what the factory firmware starts with */
#define LI_PWM_MS  20u  /* T14, T15 >= 10 ms: PWM around the enable */

static uint8_t XDATA li_rec[LI_REC_N];

void first_light_rec(uint8_t a)
{
	li_rec[0] = reg_rd(BOARD_PIN_BL_EN_REG);
	li_rec[1] = reg_rd(BOARD_PIN_BL_EN_FN_REG);
	li_rec[2] = reg_rd(BOARD_PIN_BL_PWM_FN_REG);
	li_rec[3] = reg_rd(MCU_PWM45_DIV2_HI_REG);
	li_rec[4] = reg_rd(MCU_PWM5_DIV2_LO_REG);
	li_rec[5] = reg_rd(MCU_PWM_ENABLE_REG);
	li_rec[6] = reg_rd(MCU_PWM_CLK_STAGE_REG);
	li_rec[7] = reg_rd(MCU_PWM5_DUTY_HI_REG);
	first_core_rec(LI_T_LIGHT, a, FL_OK, li_rec, LI_REC_N);
}

/* brightness first, the enable last */
void first_light_on(void)
{
	reg_upd(MCU_PWM45_DIV2_HI_REG, MCU_PWM45_DIV2_HI_PWM5_DIV2_HI_MASK, REG_FIELDS_OFF);
	reg_wr(MCU_PWM5_DIV2_LO_REG, LI_PWM_DIV - 1u);
	reg_upd(MCU_PWM_CLK_STAGE_REG, MCU_PWM_CLK_STAGE_PWM5_STAGE2_MASK,
		MCU_PWM_CLK_STAGE_PWM5_STAGE2_DIV2);
	reg_upd(MCU_PWM_DUTY_WIDTH_REG, MCU_PWM_DUTY_WIDTH_PWM5_DUTY_8BIT_MASK,
		MCU_PWM_DUTY_WIDTH_PWM5_DUTY_8BIT_BITS8);
	reg_wr(MCU_PWM5_DUTY_HI_REG, LO8(LI_DUTY));
	reg_upd(MCU_PWM_ENABLE_REG, MCU_PWM_ENABLE_PWM5_EN_MASK, MCU_PWM_ENABLE_PWM5_EN_ON);
	reg_wr(BOARD_PIN_BL_PWM_FN_REG, BOARD_PIN_BL_PWM_FN);
	first_look_wait(LI_PWM_MS);
	gpio_panel_bl_on();
}

void first_light_off(void)
{
	gpio_panel_bl_off();
	first_look_wait(LI_PWM_MS);
	reg_wr(BOARD_PIN_BL_PWM_FN_REG, BOARD_PIN_BL_PWM_FN_INPUT); /* as found */
	reg_upd(MCU_PWM_ENABLE_REG, MCU_PWM_ENABLE_PWM5_EN_MASK, MCU_PWM_ENABLE_PWM5_EN_OFF);
	first_look_wait(FIRST_LIGHT_VIDEO_MS);
}
