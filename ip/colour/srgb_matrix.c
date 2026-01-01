// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The matrix of the colour preset sRGB (ip/colour/srgb.h), a file of its own for its code bank. The
 * load order is that of ip/colour/colour.c.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/colour/colour_pipe.h"
#include "ip/colour/colour_presets.h"
#include "ip/colour/srgb.h"

#if COLOUR_SRGB_IMAGE

static const uint8_t CODE srgb_matrix[COLOUR_PRESET_SRGB_BYTES] = COLOUR_PRESET_SRGB_MATRIX;

/*
 * the matrix: values, scale, apply flag, taken at a frame boundary before the enable of
 * a later blank. The gain stage has its bits in the same control byte.
 * false = the port does not answer.
 */
bool colour_srgb_matrix(void) BANKED
{
	uint8_t i;

	reg_clr(COLOR_PROC_CTRL_REG,
		COLOR_PROC_CTRL_SRGB_ENABLE_MASK | COLOR_PROC_CTRL_SRGB_WR_READY_MASK);
	reg_set(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_PORT_RESET_MASK);
	i = COLOUR_MATRIX_RESET_READS;
	while (reg_ftest(COLOR_PROC_CTRL_SRGB_PORT_RESET) != 0u) {
		if (--i == 0u)
			return false;
	}
	reg_upd(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_COEF_WR_ENABLE_MASK,
		COLOR_PROC_CTRL_SRGB_COEF_WR_ENABLE_AUTO);
	i = 0u;
	do {
		reg_wr(COLOR_MATRIX_DATA_REG, srgb_matrix[i]);
	} while (++i != sizeof(srgb_matrix));
	reg_upd(P00_68_SRGB_PRECI_REG, P00_68_SRGB_PRECI_MASK, COLOUR_PRESET_SRGB_SCALE);
	reg_set(COLOR_PROC_CTRL_REG, COLOR_PROC_CTRL_SRGB_WR_READY_APPLY);
	return true;
}

#endif /* COLOUR_SRGB_IMAGE */
