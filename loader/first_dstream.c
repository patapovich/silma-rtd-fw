// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The stream of loader/first_stream.h for the plan of loader/first_dplan.h: M / N, the fill of a
 * transfer unit and the totals. Pure; tests/host/test_first_dplan.c compares it with
 * lib/disp_plan.c.
 */
#include "loader/first_dplan.h"
#include "loader/first_stream.h"

/*
 * display clock = crystal x (M + 2) / 4 / 2^div x (1 - offset / 32768), crystal
 * 315 / 22 MHz, link symbol clock 270 MHz, Nvid 32768 (Mvid / Nvid = the two clocks):
 * Mvid = (M + 2) x (32768 - offset) x 7 / 528 / 2^div, the fraction cut by 45
 */
#define DS_M_MORE 2u
#define DS_HALF   2u /* rounded to the nearest */
#define DS_CUT    45u
#define DS_NUM    (315u / DS_CUT)
#define DS_DEN    (22u * 4u * 270u / DS_CUT)
/*
 * 32 symbols x 24 bits a pixel / (4 lanes x 8 bits), in eighths, of Mvid / 32768 =
 * 2^5 x 3 / 2^2 x 2^3 / 2^15 = 3 / 2^9
 */
#define DS_TU_NUM  3u
#define DS_TU_BITS 9u

void first_dstream_make(void)
{
	uint16_t den = DS_DEN << first_dplan.div;
	uint32_t v = (uint32_t)(DPLAN_OFFSET_ONE - first_dplan.offset) * DS_NUM;

	v = (v * (first_dplan.m + DS_M_MORE) + den / DS_HALF) / den;
	first_stream.mvid = (uint16_t)v;
	v = (v * DS_TU_NUM + (1u << (DS_TU_BITS - 1u))) >> DS_TU_BITS;
	first_stream.tu = (uint16_t)v;
	first_stream.h_total = first_dplan.dh;
	first_stream.v_total = first_dplan.dv;
	first_stream.v_start = DPLAN_V_START + first_dplan.shift;
}
