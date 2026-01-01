// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display PLL analog codes (ip/dpll/dpll_fit.h; kernel-doc at the prototype). The factors are the
 * chip table rows dpll_icp_* / dpll_ipi_lim* (generated into
 * chip/rl6492/chip_dpll_fit.h); the panel profile derives its free-run codes from the same names,
 * so both stay one source. read D2 26 / D3 7B at N = 28.
 */
#include "ip/dpll/dpll_fit.h"
#include "chip/chip.h"
#include "chip_dpll_fit.h"
#include "panel/panel_expr.h"

/* chip.dpll_icp: the fit of N before the rounding step, factors in the spec's order */
#define DPLL_ICP_SCALED(n)                                                         \
	((n) * (CHIP_DPLL_ICP_MUL_A * CHIP_DPLL_ICP_MUL_B * CHIP_DPLL_ICP_MUL_C) / \
	 CHIP_DPLL_ICP_DIV_A / CHIP_DPLL_ICP_DIV_B)
/* chip.dpll_icp: rounded to steps of CHIP_DPLL_ICP_STEP, minus the offset row */
#define DPLL_ICP_CODE(n) (PANEL_RDIV(DPLL_ICP_SCALED(n), CHIP_DPLL_ICP_STEP) - CHIP_DPLL_ICP_OFFSET)

static struct {
	uint32_t vco_khz; /* VCO = DCLK x 2^(post + 1), kHz */
	uint32_t vco_int; /* integer part of VCO / crystal */
} fit;

void dpll_fit_codes(uint32_t khz, uint8_t post, uint8_t XDATA *icp, uint8_t XDATA *ipi) BANKED
{
	fit.vco_khz = khz << (post + 1u);
	fit.vco_int = fit.vco_khz / CHIP_XTAL_KHZ;
	*icp = (uint8_t)DPLL_ICP_CODE(fit.vco_int);
	*ipi = (uint8_t)((fit.vco_khz < CHIP_DPLL_IPI_LIM3_KHZ) +
			 (fit.vco_khz < CHIP_DPLL_IPI_LIM2_KHZ) +
			 (fit.vco_khz < CHIP_DPLL_IPI_LIM1_KHZ));
}
