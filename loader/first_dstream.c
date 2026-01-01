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
 * display clock = 14.31818 MHz x (M + 2) / 4 / 2^div x (1 - offset / 32768), link symbol
 * clock 270 MHz, Nvid 32768: Mvid = (M + 2) x (32768 - offset) x 7 / 528 / 2^div
 */
#define DS_NUM 7u
#define DS_DEN 528u
/* 32 symbols x 24 bits a pixel / (4 lanes x 8 bits), in eighths, of Mvid / 32768 */
#define DS_TU_NUM  3u
#define DS_TU_BITS 9u

void first_dstream_make(void)
{
	uint16_t den = DS_DEN << first_dplan.div;
	uint32_t v = (uint32_t)(DPLAN_OFFSET_ONE - first_dplan.offset) * DS_NUM;

	v = (v * (first_dplan.m + 2u) + den / 2u) / den;
	first_stream.mvid = (uint16_t)v;
	v = (v * DS_TU_NUM + (1u << (DS_TU_BITS - 1u))) >> DS_TU_BITS;
	first_stream.tu = (uint16_t)v;
	first_stream.h_total = first_dplan.dh;
	first_stream.v_total = first_dplan.dv;
	first_stream.v_start = DPLAN_V_START + first_dplan.shift;
}
