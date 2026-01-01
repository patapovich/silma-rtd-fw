// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Converter of the analog input (seq/vga_adc.tsv): its clock, power and working point, and
 * the pulse behind H sync in which the clamp sets black. P00.C6 is the register of the never-write
 * rule M1A.ADCBG: only the two functions here write its input bits, and never the bandgap.
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/vga/vga.h"

/*
 * belief: the pulse in pairs of clocks behind the trailing edge of H,
 * by the back porch of the mode in pairs: a long porch takes a fixed place, a short one ends before
 * the picture. The unit is not certain (OF-VGA-CLAMP): in single clocks the pulse ends earlier,
 * never in the picture
 */
#define CLOCKS_A_PAIR 2u
#define PORCH_LONG    18u
#define PORCH_SHORT   9u
#define PORCH_NONE    3u
#define CLAMP_START   0x04u
#define CLAMP_END     0x10u
#define CLAMP_FIRST   1u /* a short porch: from the first pair on */
#define CLAMP_BEFORE  2u /* else the end that much before the picture */
#define CLAMP_LEN     6u
#define CLAMP_NONE    0x0Au /* the end without a back porch */

#define CLAMP_WR(R, v)                                                        \
	((void)REG_CONST_CHECK(R##_PORT_ADDR != VGA_CLAMP_G_START_PORT_ADDR), \
	 reg_fwr(VGA_SYNC_PORT_ADDR_ADDR, R##_INDEX), reg_wr(R##_PORT_ADDR, v))

static uint8_t XDATA clamp_end;

/**
 * vga_adc_on() - the converter on: clock, power, working point
 *
 * The bandgap is on already (svc/svc_vga.c). No wait between them.
 * Context: main.
 */
void vga_adc_on(void)
{
	vga_seq(VGA_SEQ_ADC_CLOCK);
	reg_upd(VGA_ADC_POWER_REG,
		VGA_ADC_POWER_LDO_MASK | VGA_ADC_POWER_CLK_MASK | VGA_ADC_POWER_RED_MASK |
			VGA_ADC_POWER_GREEN_MASK | VGA_ADC_POWER_BLUE_MASK |
			VGA_ADC_POWER_GREEN_SYNC_MASK,
		VGA_ADC_POWER_LDO_MASK | VGA_ADC_POWER_CLK_MASK | VGA_ADC_POWER_RED_MASK |
			VGA_ADC_POWER_GREEN_MASK | VGA_ADC_POWER_BLUE_MASK);
	vga_seq(VGA_SEQ_ADC_SET);
}

/**
 * vga_adc_off() - the power of the converter off, but for the bandgap
 *
 * After the sampling PLL.
 * Context: main.
 */
void vga_adc_off(void)
{
	reg_upd(VGA_ADC_POWER_REG,
		VGA_ADC_POWER_LDO_MASK | VGA_ADC_POWER_CLK_MASK | VGA_ADC_POWER_RED_MASK |
			VGA_ADC_POWER_GREEN_MASK | VGA_ADC_POWER_BLUE_MASK |
			VGA_ADC_POWER_GREEN_SYNC_MASK,
		REG_FIELDS_OFF);
}

/**
 * vga_adc_clamp() - the clamp pulse for a back porch
 * @porch: back porch in clocks, 0: none
 *
 * Context: main.
 */
void vga_adc_clamp(uint16_t porch)
{
	uint8_t start = CLAMP_START;
	uint8_t end = CLAMP_END;

	porch /= CLOCKS_A_PAIR;
	if (porch < PORCH_NONE) {
		end = CLAMP_NONE;
	} else if (porch < PORCH_SHORT) {
		start = CLAMP_FIRST;
		end = (uint8_t)porch - 1u;
	} else if (porch <= PORCH_LONG) {
		end = (uint8_t)porch - CLAMP_BEFORE;
		start = end - CLAMP_LEN;
	}
	clamp_end = end;
	CLAMP_WR(VGA_CLAMP_G_HIGH, REG_FIELDS_OFF);
	CLAMP_WR(VGA_CLAMP_BR_HIGH, REG_FIELDS_OFF);
	CLAMP_WR(VGA_CLAMP_G_START, start);
	CLAMP_WR(VGA_CLAMP_G_END, end);
	CLAMP_WR(VGA_CLAMP_BR_START, start);
	CLAMP_WR(VGA_CLAMP_BR_END, end);
}

/**
 * vga_adc_levels() - gain and offset of the three colours
 * @v: gain of red, green, blue, offset of red, green, blue; the low bits of both stay 0
 *
 * Context: main.
 */
void vga_adc_levels(const uint8_t XDATA *v)
{
	reg_wr(VGA_GAIN_RED_REG, *v++);
	reg_wr(VGA_GAIN_GREEN_REG, *v++);
	reg_wr(VGA_GAIN_BLUE_REG, *v++);
	reg_wr(VGA_OFFSET_RED_REG, *v++);
	reg_wr(VGA_OFFSET_GREEN_REG, *v++);
	reg_wr(VGA_OFFSET_BLUE_REG, *v++);
}

/**
 * vga_adc_clamp_end() - where the clamp pulse surely has ended
 *
 * Context: main.
 * Return: clocks behind the trailing edge of H sync.
 */
uint8_t vga_adc_clamp_end(void)
{
	return clamp_end * CLOCKS_A_PAIR;
}
