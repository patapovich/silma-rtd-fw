/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Hooks of the INT1 handler (kernel/isr_exint1.c, its only includer, after its command codes):
 * DEBUG builds serve poke, hold and the C5 tests in kernel/int1_dbg.h, LAB builds check C5 20-23
 * in kernel/int1_lab.h; the other builds get constant-false stubs, so the handler has no #if in
 * its body and the release image is unchanged (gate ifbody, tools/rules_check.md).
 */
#ifndef SILMA_KERNEL_INT1_H
#define SILMA_KERNEL_INT1_H

#include <stdbool.h>
#include <stdint.h>

#include "audio_cfg.h"        /* BOARD_AUDIO_OUT */
#include "lib/extras_image.h" /* SILMA_EXTRAS */
#include "lib/study_image.h"  /* SILMA_STUDY */

#if SILMA_LAB
#include "kernel/int1_lab.h"
#define INT1_LAB_IMAGE 1 /* a LAB image: C5 49 (colour stage proof) is not in it */
#else
#define INT1_LAB_IMAGE         0
#define int1_lab_test(b, n, g) ((void)(b), (void)(n), (void)(g), false)
#define int1_lab_post(b)       ((void)(b), false)
#define int1_lab_armed()       false
#endif

#if SILMA_DP
#include "kernel/int1_dp.h"
#else
#define int1_dp_test(b) ((void)(b), false)
#define int1_dp_post(b) ((void)(b), false)
#endif

/* C5 49 (colour stage proof): the images with the bench studies */
#define INT1_COLOUR_IMAGE SILMA_STUDY
/*
 * C5 48 (audio registers, spec/audio/README.md S8): DEBUG images of a board with an audio output,
 * but LAB (no room)
 */
#define INT1_AUDIO_IMAGE (!INT1_LAB_IMAGE && BOARD_AUDIO_OUT)
/* C5 48 05 02 (line-in): a board without an audio output says nothing about its inputs */
#if BOARD_AUDIO_OUT
#define INT1_LINE_IN BOARD_AUDIO_LINE_IN
#else
#define INT1_LINE_IN 0
#endif
/* C5 45 (LED menu rows, spec/led_menu.md): DEBUG images but LAB and DP (no room) */
#define INT1_LED_IMAGE (!INT1_LAB_IMAGE && !SILMA_DP)
/* C5 46 (infrared decoder, spec/ir/README.md): the images with the bench's extra parts */
#define INT1_IR_IMAGE SILMA_EXTRAS
/* C5 47 (HDMI CEC driver, spec/cec/README.md): as C5 46 */
#define INT1_CEC_IMAGE SILMA_EXTRAS
/* C5 41 (8051 core test, spec/core_test.md): the images with the bench studies */
#define INT1_CORE_IMAGE SILMA_STUDY

/*
 * the eFuse dump C5 4C (BL-159): DEBUG builds; LAB builds not (their main area is full), DP builds
 * not (their XDATA is full: the 18-byte result window does not fit)
 */
#if SILMA_EXTRAS
#include "kernel/int1_efuse.h"
#else
#define int1_efuse_test(b) ((void)(b), false)
#define int1_efuse_post(b) ((void)(b), false)
#endif

#if SILMA_BL_PWM && SILMA_BL_HW
#include "board_pins.h" /* BOARD_BL_PWM_DIVS */
#include "kernel/dbg_cmd.h"

#ifdef BOARD_BL_PWM_DIVS
/**
 * int1_bl_tune_test() - check the commands for the frequency and the shortest pulse
 * @b: the command code
 *
 * C5 14 hi lo and C5 15 on 00, on a board with a lower frequency at the dark end. Uses the
 * arguments the handler collected (d_n, d_arg). Context: INT1 handler only; plain C99 inline as
 * int1_dbg_cmd(). Return: true when the command can be posted.
 */
inline bool int1_bl_tune_test(uint8_t b)
{
	uint16_t hz;

	if (b == DBG_CMD_PNL_BL_PULSE)
		return d_n == DBG_CMD_PNL_BL_PULSE_NARGS && d_arg[1] != 0u && d_arg[2] == 0u;
	if (b != DBG_CMD_PNL_BL_FREQ || d_n != DBG_CMD_PNL_BL_FREQ_NARGS)
		return false;
	hz = U16(d_arg[1], d_arg[2]);
	return hz >= DBG_BL_HW_FREQ_MIN_HZ && hz <= DBG_BL_HW_FREQ_MAX_HZ;
}
#else
#define int1_bl_tune_test(b) ((void)(b), false)
#endif

/**
 * int1_bl_pwm_test() - check the commands of a backlight dimmed by a PWM of the chip
 * @b: the command code
 *
 * C5 13 d, and those of int1_bl_tune_test() on a board that has them. Uses the arguments the
 * handler collected (d_n, d_arg). Context: INT1 handler only; plain C99 inline as int1_dbg_cmd().
 * Return: true when the command can be posted.
 */
inline bool int1_bl_pwm_test(uint8_t b)
{
	if (int1_bl_tune_test(b))
		return true;
	return b == DBG_CMD_PNL_BL_DUTY && d_n == DBG_CMD_PNL_BL_DUTY_NARGS &&
	       d_arg[1] >= DBG_BL_DUTY_MIN && d_arg[1] <= DBG_BL_DUTY_FULL;
}
#elif SILMA_BL_PWM
#include "kernel/dbg_cmd.h"

/**
 * int1_bl_pwm_test() - check a backlight PWM command against its ranges (spec/edp/debug_panel.md)
 * @b: the command code
 *
 * C5 13 d, C5 14 hi lo, C5 15 on off, C5 4D m; uses the arguments the handler collected (d_n,
 * d_arg). Whether frequency and pulse limits fit together is the panel service's check. Context:
 * INT1 handler only; plain C99 inline as int1_dbg_cmd(). Return: true when the command can be
 * posted.
 */
inline bool int1_bl_pwm_test(uint8_t b)
{
	uint16_t hz;

	if (b == DBG_CMD_PNL_BL_DUTY)
		return d_n == DBG_CMD_PNL_BL_DUTY_NARGS && d_arg[1] >= DBG_BL_DUTY_MIN &&
		       d_arg[1] <= DBG_BL_DUTY_FULL;
	if (b == DBG_CMD_PNL_BL_FREQ) {
		hz = U16(d_arg[1], d_arg[2]);
		return d_n == DBG_CMD_PNL_BL_FREQ_NARGS && hz >= DBG_BL_FREQ_MIN_HZ &&
		       hz <= DBG_BL_FREQ_MAX_HZ;
	}
	if (b == DBG_CMD_PNL_BL_SYNC)
		return !SILMA_DP && d_n == DBG_CMD_PNL_BL_SYNC_NARGS &&
		       d_arg[1] <= DBG_BL_SYNC_LOCK;
	return b == DBG_CMD_PNL_BL_PULSE && d_n == DBG_CMD_PNL_BL_PULSE_NARGS &&
	       d_arg[1] >= DBG_BL_PULSE_MIN_US && d_arg[2] >= DBG_BL_PULSE_MIN_US;
}
#else
#define int1_bl_pwm_test(b) ((void)(b), false)
#endif

#if SILMA_DEBUG
#include "kernel/int1_dbg.h"
#elif defined(SILMA_LEARN)
#include "kernel/int1_learn.h"
#else
#define int1_dbg_cmd(g) ((void)(g), false)
#endif

#endif /* SILMA_KERNEL_INT1_H */
