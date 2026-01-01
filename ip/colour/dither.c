// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * D-domain dither verbs (ip/colour/dither.h, design:dither). P00.6A selects what the data port
 * P00.69 writes: a table (bits 7:6) whose pointer steps on with each byte, or with access 00 the
 * port register that P00.6B indexes. The order is the one the factory firmware reference build uses
 *: each table with the access back to 00 after it, the port registers
 * with the temporal bit already set, the frame counter reset last, then dither + temporal on
 * (the value the bench reads under reference build).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/dither.h"
#include "ip/colour/dither_tables.h"

/* one port register (access 00): its index, then its value */
#define DITHER_PORT_WR(R, v) \
	(reg_wr(COLOR_DDITHER_IDX_REG, R##_INDEX), reg_wr(COLOR_DDITHER_DATA_REG, (v)))

/*
 * The three tables one after the other in this function, not through a helper: its arguments took
 * XDATA that DEBUG DP images do not have
 */
void colour_dither(bool on) BANKED
{
	uint8_t i;

	if (!on) {
		reg_wr_byte(COLOR_DDITHER, COLOR_DDITHER_BYTE_OFF);
		return;
	}
	reg_wr_byte(COLOR_DDITHER, COLOR_DDITHER_BYTE_TABLE_DITHER);
	for (i = 0u; i < DITHER_DITHER_BYTES; i++)
		reg_wr(COLOR_DDITHER_DATA_REG, dither_dither[i]);
	reg_wr_byte(COLOR_DDITHER, COLOR_DDITHER_BYTE_OFF);
	reg_wr_byte(COLOR_DDITHER, COLOR_DDITHER_BYTE_TABLE_SEQ);
	for (i = 0u; i < DITHER_SEQ_BYTES; i++)
		reg_wr(COLOR_DDITHER_DATA_REG, dither_seq[i]);
	reg_wr_byte(COLOR_DDITHER, COLOR_DDITHER_BYTE_OFF);
	reg_wr_byte(COLOR_DDITHER, COLOR_DDITHER_BYTE_TABLE_TEMPORAL);
	for (i = 0u; i < DITHER_TEMPORAL_BYTES; i++)
		reg_wr(COLOR_DDITHER_DATA_REG, dither_temporal[i]);
	reg_wr_byte(COLOR_DDITHER, COLOR_DDITHER_BYTE_OFF);
	/* port registers: super pixel 4 x 8, one frame per step, no series / 6-bit / invert */
	reg_wr_byte(COLOR_DDITHER, COLOR_DDITHER_BYTE_PORT);
	DITHER_PORT_WR(COLOR_DDITHER_SET0, COLOR_DDITHER_SET0_BYTE_SP4X8);
	DITHER_PORT_WR(COLOR_DDITHER_SET2, COLOR_DDITHER_SET2_BYTE_OFF);
	DITHER_PORT_WR(COLOR_DDITHER_SET3, COLOR_DDITHER_SET3_BYTE_OFF);
	DITHER_PORT_WR(COLOR_DDITHER_SETD, COLOR_DDITHER_SETD_BYTE_OFF);
	/* the frame counter starts again */
	DITHER_PORT_WR(COLOR_DDITHER_SET1, COLOR_DDITHER_SET1_BYTE_FRAME_RESET);
	reg_wr_byte(COLOR_DDITHER, COLOR_DDITHER_BYTE_ON);
}
