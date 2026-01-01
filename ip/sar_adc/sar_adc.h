/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * SAR ADC of the MCU (four low-speed lines, spec/chip/rl6492/regs.tsv MCU_SARADC_*): auto mode on,
 * read one line's result. Owner: svc/svc_keys.c (the AD key ladder).
 */
#ifndef SILMA_IP_SAR_ADC_SAR_ADC_H
#define SILMA_IP_SAR_ADC_SAR_ADC_H

#include "port/compiler.h"

/* the lines of the block, MCU_SARADC_LINE0..3 (four result registers) */
enum sar_adc_line {
	SAR_ADC_LINE0,
	SAR_ADC_LINE1,
	SAR_ADC_LINE2,
	SAR_ADC_LINE3,
	SAR_ADC_LINES,
};

void sar_adc_start(void);
uint8_t sar_adc_read(uint8_t line);

#endif /* SILMA_IP_SAR_ADC_SAR_ADC_H */
