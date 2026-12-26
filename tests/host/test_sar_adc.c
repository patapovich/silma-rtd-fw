// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of ip/sar_adc/sar_adc.c on a model of the key converter, once for each chip: a result
 * inside the threshold window of its line, both ends counted in, stops the auto mode, as the EXIT
 * key (sample 00) did on the RTD2556T board with the window of the reset, 00 to 00
 *. Where the chip configuration asks for it, sar_adc_start has to leave a
 * window that no result is in, on all four lines and whatever stood there before, and has to do it
 * before the converter runs. On the other chip it writes the control register only.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "port/compiler.h"
#include "tests/host/expect.h"

#define ADC_CTRL  0xFF08u /* start bit 7, auto mode bit 5; B0 = it runs */
#define ADC_LINE0 0xFF09u /* the results of the four lines */
#define ADC_HIGH0 0xFF0Fu /* high and low threshold of line 0, then of the other lines */
#define ADC_LAST  0xFF16u
#define LINES     4u
#define CODES     32u /* results are 5 bits, in bits 7:3 */
#define CTRL_IDLE 0x10u
#define CTRL_RUN  0xB0u

/* register fake: the next access, or flush(), takes a changed slot as a write */
static uint8_t chip[ADC_LAST - ADC_CTRL + 1u];
static uint8_t slot;
static uint16_t slot_a;
static bool slot_live;
static unsigned int late, others; /* thresholds written while it runs; other registers */

static void flush(void)
{
	if (slot_live && slot != chip[slot_a - ADC_CTRL]) {
		if (slot_a >= ADC_HIGH0 && chip[0] == CTRL_RUN)
			late++;
		if (slot_a != ADC_CTRL && slot_a < ADC_HIGH0)
			others++;
		chip[slot_a - ADC_CTRL] = slot;
	}
	slot_live = false;
}

static uint8_t *fake_reg(uint16_t a)
{
	flush();
	EXPECT(a >= ADC_CTRL && a <= ADC_LAST, "register %04X", a);
	slot_a = a;
	slot = chip[a - ADC_CTRL];
	slot_live = true;
	return &slot;
}

#define REG8(a) (*fake_reg((uint16_t)(a)))
#include "ip/sar_adc/sar_adc.c"

/* a start with @fill in every threshold; the results at rest */
static void start(uint8_t fill)
{
	memset(chip, fill, sizeof(chip));
	chip[0] = CTRL_IDLE;
	memset(&chip[ADC_LINE0 - ADC_CTRL], 0xF8, LINES);
	late = 0u;
	others = 0u;
	sar_adc_start();
	flush();
}

/* one result of a line: does the converter go on? */
static bool goes_on(unsigned int line, unsigned int code)
{
	unsigned int high = chip[ADC_HIGH0 - ADC_CTRL + 2u * line] >> 3;
	unsigned int low = chip[ADC_HIGH0 - ADC_CTRL + 2u * line + 1u] >> 3;

	return !(low <= code && code <= high);
}

int main(void)
{
	static const uint8_t fills[] = { 0x00u, 0xF8u, 0xFFu, 0x48u };
	unsigned int line, code, i;

	/* the model alone: the window of the reset holds the code 0 and nothing else */
	memset(chip, 0, sizeof(chip));
	for (code = 0u; code < CODES; code++)
		EXPECT(goes_on(0u, code) == (code != 0u), "reset window, code %u", code);

	for (i = 0u; i < sizeof(fills); i++) {
		start(fills[i]);
		EXPECT(chip[0] == CTRL_RUN, "control %02X", chip[0]);
		EXPECT(late == 0u && others == 0u, "%u late, %u other writes", late, others);
		for (line = 0u; line < LINES; line++) {
#if CHIP_SARADC_WINDOW
			for (code = 0u; code < CODES; code++)
				EXPECT(goes_on(line, code), "fill %02X: line %u stops at code %u",
				       fills[i], line, code);
#else
			EXPECT(chip[ADC_HIGH0 - ADC_CTRL + 2u * line] == fills[i] &&
				       chip[ADC_HIGH0 - ADC_CTRL + 2u * line + 1u] == fills[i],
			       "fill %02X: a threshold of line %u written", fills[i], line);
#endif
		}
	}

	for (line = 0u; line < LINES; line++) {
		chip[ADC_LINE0 - ADC_CTRL + line] = (uint8_t)(0x40u + 8u * line);
		EXPECT(sar_adc_read((uint8_t)line) == 0x40u + 8u * line, "result of line %u", line);
	}
	EXPECT(sar_adc_read(LINES) == 0u, "%s", "a line past the block");
	return expect_summary("test_sar_adc");
}
