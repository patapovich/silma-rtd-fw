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

/* one table through the data port: select it, its bytes in order, access back to the port */
static void dither_load(uint8_t sel, const uint8_t CODE *tab, uint8_t n)
{
	uint8_t i;

	reg_wr(COLOR_DDITHER_REG, sel);
	for (i = 0u; i < n; i++)
		reg_wr(COLOR_DDITHER_DATA_REG, tab[i]);
	reg_wr_byte(COLOR_DDITHER, COLOR_DDITHER_BYTE_OFF);
}

/* one port register (access 00): its index, then its value */
#define DITHER_PORT_WR(R, v) \
	(reg_wr(COLOR_DDITHER_IDX_REG, R##_INDEX), reg_wr(COLOR_DDITHER_DATA_REG, (v)))

void colour_dither(bool on) BANKED
{
	if (!on) {
		reg_wr_byte(COLOR_DDITHER, COLOR_DDITHER_BYTE_OFF);
		return;
	}
	dither_load(COLOR_DDITHER_BYTE_TABLE_DITHER, dither_dither, DITHER_DITHER_BYTES);
	dither_load(COLOR_DDITHER_BYTE_TABLE_SEQ, dither_seq, DITHER_SEQ_BYTES);
	dither_load(COLOR_DDITHER_BYTE_TABLE_TEMPORAL, dither_temporal, DITHER_TEMPORAL_BYTES);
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
