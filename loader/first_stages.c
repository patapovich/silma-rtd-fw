// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The colour stages between the line buffer and the display CRC (spec/first.md "The colour
 * stages"): this image uses none of them, and their switches come up in any state, another one from
 * start to start. They are kept as found in a record, then all set to what the
 * register database gives after a reset, with every stage off, before a picture is shown.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "loader/first_core.h"
#include "loader/first_input.h"

/* record number after that of loader/first_show.c */
#define CS_T_FOUND 0x55u /* the switches as this start found them, in the order below */
#define CS_N       18u

#define CS_X_WINDOW 0x0Cu /* entry with the switch of the window */

static uint8_t XDATA cs_rec[CS_N];

void first_stages_start(void)
{
	cs_rec[0] = reg_rd(COLOR_YCC_CTRL_REG);
	cs_rec[1] = reg_rd(COLOR_DLTI_CTRL_REG);
	cs_rec[2] = reg_rd(COLOR_RINGING_CTRL_REG);
	cs_rec[3] = reg_rd(COLOR_SHP_CTRL0_REG);
	cs_rec[4] = reg_rd(COLOR_CSC_CTRL_REG);
	cs_rec[5] = reg_rd(COLOR_LSR_CTRL_REG);
	cs_rec[6] = reg_rd(COLOR_DCC_CTRL_REG);
	cs_rec[7] = reg_rd(COLOR_SCM_CTRL_REG);
	cs_rec[8] = reg_rd(COLOR_ICM_CTRL_REG);
	cs_rec[9] = reg_rd(COLOR_IAPS_CTRL_REG);
	cs_rec[10] = reg_rd(COLOR_IG_CTRL_REG);
	cs_rec[11] = reg_rd(COLOR_G3D_CTRL_REG);
	cs_rec[12] = reg_rd(COLOR_RGBG_CTRL_REG);
	cs_rec[13] = reg_rd(COLOR_PROC_CTRL_REG);
	cs_rec[14] = reg_rd(COLOR_GAMMA_CTRL_REG);
	cs_rec[15] = reg_rd(COLOR_UNIFORM_CTRL_REG);
	cs_rec[16] = reg_rd(COLOR_DPG_R_CTRL_REG);
	reg_wr(COLOR_WINDOW_IDX_REG, CS_X_WINDOW);
	cs_rec[17] = reg_rd(COLOR_WINDOW_DATA_REG);
	(void)first_input_rec(CS_T_FOUND, cs_rec, CS_N);
}

void first_stages_off(void)
{
	reg_wr(COLOR_YCC_CTRL_REG, COLOR_YCC_CTRL_BYTE_OFF);
	reg_wr(COLOR_DLTI_CTRL_REG, COLOR_DLTI_CTRL_BYTE_OFF);
	reg_wr(COLOR_RINGING_CTRL_REG, COLOR_RINGING_CTRL_BYTE_OFF);
	reg_wr(COLOR_SHP_CTRL0_REG, COLOR_SHP_CTRL0_BYTE_OFF);
	reg_wr(COLOR_CSC_CTRL_REG, COLOR_CSC_CTRL_BYTE_OFF);
	reg_wr(COLOR_LSR_CTRL_REG, COLOR_LSR_CTRL_BYTE_OFF); /* seen on: the green wrong */
	reg_wr(COLOR_DCC_CTRL_REG, COLOR_DCC_CTRL_BYTE_OFF);
	reg_wr(COLOR_SCM_CTRL_REG, COLOR_SCM_CTRL_BYTE_OFF);
	reg_wr(COLOR_ICM_CTRL_REG, COLOR_ICM_CTRL_BYTE_OFF);
	reg_wr(COLOR_IAPS_CTRL_REG, COLOR_IAPS_CTRL_BYTE_OFF);
	reg_wr(COLOR_IG_CTRL_REG, COLOR_IG_CTRL_BYTE_OFF);
	reg_wr(COLOR_G3D_CTRL_REG, COLOR_G3D_CTRL_BYTE_OFF);
	reg_wr(COLOR_RGBG_CTRL_REG, COLOR_RGBG_CTRL_BYTE_OFF);
	reg_wr(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_BYTE_OFF);
	reg_wr(COLOR_GAMMA_CTRL_REG, COLOR_GAMMA_CTRL_BYTE_OFF);
	reg_wr(COLOR_UNIFORM_CTRL_REG, COLOR_UNIFORM_CTRL_BYTE_OFF);
	reg_wr(COLOR_DPG_R_CTRL_REG, COLOR_DPG_R_CTRL_BYTE_OFF);
	reg_wr(COLOR_WINDOW_IDX_REG, CS_X_WINDOW);
	reg_wr(COLOR_WINDOW_DATA_REG, COLOR_WINDOW_DATA_DATA_OFF);
}
