/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef IP_DPLL_DPLL_FIT_H
#define IP_DPLL_DPLL_FIT_H

#include <stdint.h>
#include "port/compiler.h"

/**
 * dpll_fit_codes() - charge pump and PI current codes of a DPLL setting
 * @khz: display clock in kHz (lib/disp_plan disp_dpll_nf() gave a plan for it)
 * @post: post divider exponent of that plan
 * @icp: charge pump current code: the chip fit of N (chip/rl6492/chip_dpll_fit.h CHIP_DPLL_ICP_*)
 * @ipi: PI current code: how many VCO limits CHIP_DPLL_IPI_LIM*_KHZ lie above the VCO
 *
 * spec/edp/display_timing.md "Analog settings", spec/seq/dpll_plan.tsv steps 7-8 (panel
 * free-run clock 205 344 kHz and the N30 plans 102.34 / 108.83 MHz: icp 3, ipi 1). Pure
 * arithmetic, no register: the block owns the formula, the panel table owns the factors.
 * Context: main only (module scratch struct); code bank 6 (BANKED, docs/banking.md), never from an
 * ISR.
 */
void dpll_fit_codes(uint32_t khz, uint8_t post, uint8_t XDATA *icp, uint8_t XDATA *ipi) BANKED;

#endif
