// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The learner: the key converter (spec/learn/README.md "Buttons"). Which lines carry buttons the
 * factory firmware told; a person presses, the host reads the results. Nothing here decides what
 * a value means.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/sar_adc/sar_adc.h"
#include "kernel/kshared.h"
#include "loader/learn.h"

/*
 * spec/chip/rl6492/boot.tsv pins_buttons: line 1 is pin 87, 0 is pin 86 and 3 is pin 89; that line
 * 2 is the pin between them follows from the order and was not tried
 */
#define LINE_FN_REG(line) (SYS_PINFN_KEY_ADC_REG - 1u + (line))

STATIC_ASSERT(LN_LINES == SAR_ADC_LINES, "LN_LINES: the lines of the converter");

uint8_t learn_keys(uint8_t lines)
{
	uint8_t i;
	uint8_t at;

	if (lines == 0u || lines >= (uint8_t)(1u << LN_LINES))
		return LE_ARG;
	for (i = 0u; i < LN_LINES; i++) {
		if ((lines & (uint8_t)(1u << i)) == 0u)
			continue;
		at = learn_place((uint8_t)(LO8(LINE_FN_REG(0u)) + i));
		if (at != LN_NO_PIN) {
			learn_blk[LB_PIN] = at;
			return LE_PIN;
		}
	}
	if (lines & (1u << SAR_ADC_LINE0))
		reg_wr(LINE_FN_REG(SAR_ADC_LINE0), SYS_PINFN_KEY_ADC_FN_SAR_ADC);
	if (lines & (1u << SAR_ADC_LINE1))
		reg_wr(LINE_FN_REG(SAR_ADC_LINE1), SYS_PINFN_KEY_ADC_FN_SAR_ADC);
	if (lines & (1u << SAR_ADC_LINE2))
		reg_wr(LINE_FN_REG(SAR_ADC_LINE2), SYS_PINFN_KEY_ADC_FN_SAR_ADC);
	if (lines & (1u << SAR_ADC_LINE3))
		reg_wr(LINE_FN_REG(SAR_ADC_LINE3), SYS_PINFN_KEY_ADC_FN_SAR_ADC);
	sar_adc_start();
	learn_blk[LB_KEYS] = lines;
	return LE_OK;
}
