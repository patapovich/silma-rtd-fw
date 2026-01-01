// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* SAR ADC verbs (ip/sar_adc/sar_adc.h). */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/sar_adc/sar_adc.h"

/**
 * sar_adc_start() - start the converter in auto mode
 *
 * The reset state converts nothing: the results keep their reset value F8.
 * Sets auto mode and the start bit as the vendor build leaves them (FF08 = B0);
 * the block then converts all lines again and again (auto mode). The other fields
 * keep their reset values.
 *
 * Context: main.
 */
void sar_adc_start(void)
{
	reg_upd(MCU_SARADC_CTRL_REG, MCU_SARADC_CTRL_STRT_MASK | MCU_SARADC_CTRL_AUTO_MODE_MASK,
		MCU_SARADC_CTRL_STRT_ON | MCU_SARADC_CTRL_AUTO_MODE_ON);
}

/**
 * sar_adc_read() - the last result of one line
 * @line: 0..SAR_ADC_LINES - 1
 *
 * Context: main.
 * Return: the 8-bit result: bits 7:3 the 5-bit value, bits 2:0 read 0; 0 for a
 * line past the block.
 */
uint8_t sar_adc_read(uint8_t line)
{
	/* compares, not a switch: SDCC makes a jump table of a switch, an indirect jump in bank 1
	 */
	if (line == SAR_ADC_LINE0)
		return reg_rd(MCU_SARADC_LINE0_REG);
	if (line == SAR_ADC_LINE1)
		return reg_rd(MCU_SARADC_LINE1_REG);
	if (line == SAR_ADC_LINE2)
		return reg_rd(MCU_SARADC_LINE2_REG);
	if (line == SAR_ADC_LINE3)
		return reg_rd(MCU_SARADC_LINE3_REG);
	return 0u;
}
