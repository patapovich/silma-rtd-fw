// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* SAR ADC verbs (ip/sar_adc/sar_adc.h). */
#include "chip_cfg.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/sar_adc/sar_adc.h"

#if CHIP_SARADC_WINDOW
/**
 * windows_empty() - a threshold window that no result is in, on every line
 *
 * One result inside the window of its line ends the auto mode for all four lines. Empty = high 0
 * and low 1F, the lowest and the highest of the 32 results: a result would have to be 1F or more
 * and 0 or less at once. That holds for every one of them, a line at rest (F8 = 1F) and a key at 00
 * included, and it holds whether an end itself counts as inside or not: the looks at the two chips
 * do not agree on that (OF-IRQ-ADC). The factory firmware of the RTD2556T board sets the same
 * window.
 *
 * Context: main, before the converter runs.
 */
static void windows_empty(void)
{
	reg_wr(MCU_SARADC_LINE0_HIGH_REG, MCU_SARADC_LINE0_HIGH_HIGH_NONE);
	reg_wr(MCU_SARADC_LINE0_LOW_REG, MCU_SARADC_LINE0_LOW_LOW_NONE);
	reg_wr(MCU_SARADC_LINE1_HIGH_REG, MCU_SARADC_LINE1_HIGH_HIGH_NONE);
	reg_wr(MCU_SARADC_LINE1_LOW_REG, MCU_SARADC_LINE1_LOW_LOW_NONE);
	reg_wr(MCU_SARADC_LINE2_HIGH_REG, MCU_SARADC_LINE2_HIGH_HIGH_NONE);
	reg_wr(MCU_SARADC_LINE2_LOW_REG, MCU_SARADC_LINE2_LOW_LOW_NONE);
	reg_wr(MCU_SARADC_LINE3_HIGH_REG, MCU_SARADC_LINE3_HIGH_HIGH_NONE);
	reg_wr(MCU_SARADC_LINE3_LOW_REG, MCU_SARADC_LINE3_LOW_LOW_NONE);
}
#else
#define windows_empty() ((void)0)
#endif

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
	windows_empty();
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
