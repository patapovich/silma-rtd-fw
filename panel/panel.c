// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Accessors of the generated panel profile (panel_profile.c). */
#include "panel/panel.h"
#include "panel/panel_expr.h"

/**
 * panel_dclk_khz() - free-run display clock of the profile
 *
 * Decodes the big-endian gen_panel bytes freerun_khz.0-2 (spec/edp/panel_profile.tsv, b2 b1 b0 of
 * dclk_freerun_khz). Called twice per boot, so no cached copy.
 * Context: any.
 * Return: panel.freerun_khz as one number, in kHz.
 */
uint32_t panel_dclk_khz(void)
{
	uint32_t khz = 0u;
	uint8_t i;

	for (i = 0u; i < PANEL_DCLK_BYTES; i++)
		khz = (khz << (uint8_t)PANEL_BYTE_BITS) | panel.freerun_khz[i];
	return khz;
}
