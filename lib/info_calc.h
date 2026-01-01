/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Values of the OSD info page and the signal card (spec/osd/info_fields.tsv, number formats in
 * spec/osd/STYLE.md "Info values"): refresh rate, line rate and the scaler delay, computed from
 * the timing the receiver publishes and the sync delay the display service programs. Pure; the
 * results are fixed-point integers for the digit cells of the page, never text.
 */
#ifndef SILMA_LIB_INFO_CALC_H
#define SILMA_LIB_INFO_CALC_H

#include "port/compiler.h"
#include "lib/records.h" /* E_* */

/**
 * struct info_delay - the scaler delay as the info page shows it
 * @ms_x100: delay in hundredths of a millisecond, rounded half up (0.11 ms = 11)
 * @lines: delay in whole input lines, rounded half up
 */
struct info_delay {
	uint32_t clocks;    /* in: the frame-sync delay in input clocks */
	uint32_t pixel_khz; /* in: input pixel clock in kHz */
	uint16_t h_total;   /* in: input pixels per line */
	uint16_t ms_x100;
	uint16_t lines;
};

/**
 * info_refresh_x100() - refresh rate of an input in hundredths of a hertz
 * @pixel_khz: pixel clock in kHz (struct video_timing pixel_khz; 0 = not known)
 * @h_total: pixels per line
 * @v_total: lines per frame
 *
 * refresh = pixel clock / (H total x V total), through the line rate in whole hertz
 * (the rounding of the line rate moves the result by less than 0.005 Hz for every line rate
 * above 10 kHz). Context: any (pure).
 *
 * Return: the refresh rate x 100, rounded half up; 0 when an input is 0 or the rate is above
 * 655.35 Hz.
 */
uint16_t info_refresh_x100(uint32_t pixel_khz, uint16_t h_total, uint16_t v_total) BANKED;

/**
 * info_line_khz_x10() - line rate (H frequency) of an input in tenths of a kilohertz
 * @pixel_khz: pixel clock in kHz (0 = not known)
 * @h_total: pixels per line
 *
 * line rate = pixel clock / H total. Context: any (pure).
 *
 * Return: the line rate x 10, rounded half up; 0 when an input is 0.
 */
uint16_t info_line_khz_x10(uint32_t pixel_khz, uint16_t h_total) BANKED;

/**
 * info_clock_mhz_x10() - pixel clock of an input in tenths of a megahertz
 * @pixel_khz: pixel clock in kHz (0 = not known)
 *
 * (spec/osd/info_fields.tsv pixel_clock): both receivers publish the clock in whole kHz
 * (HDMI: the middle of the TMDS count interval, DP: from Mvid / Nvid), so the row rounds it to
 * the nearest 100 kHz instead of cutting it (a 148.5 MHz source published as 148497 kHz shows
 * 148.5, not 148.4). Context: any (pure).
 *
 * Return: the pixel clock x 10, rounded half up; 0 when @pixel_khz is 0 or the result is above
 * 6553.5 MHz.
 */
uint16_t info_clock_mhz_x10(uint32_t pixel_khz) BANKED;

/**
 * info_scaler_delay() - the scaler delay of the running plan
 * @d: in: clocks = input V sync to display V sync delay in input clocks, as the display service
 *     programmed it (lib/disp_plan disp_sync_delay(), written by scaler_sync_delay()); h_total =
 *     input pixels per line (the line length the delay is split by); pixel_khz = input pixel
 *     clock in kHz. Out: the delay in milliseconds (ms_x100) and in lines (lines). One argument:
 *     the arguments of a banked call past the first cost internal RAM in this image.
 *
 * (spec/osd/info_fields.tsv scaler_delay): time = clocks / pixel clock, lines = clocks /
 * H total. scaler_sync_delay() writes the whole delay (lines, 16-clock steps and single clocks),
 * so the programmed delay is @clocks itself. The panel's own response time is not part of it
 * (spec/osd/STYLE.md "Info values": the name is "Scaler delay", never "input lag").
 * Context: any (pure).
 *
 * Return: E_OK; E_ARG (the outputs zeroed) when h_total or pixel_khz is 0 or the delay does not fit
 * the fields (more than 655.35 ms or 65535 lines).
 */
uint8_t info_scaler_delay(struct info_delay XDATA *d) BANKED;

/*
 * Digit cell codes of info_digits() / info_dash(): 0..9 = that digit; the page generator gives
 * every live digit cell of a page a cell for each code (spec/osd/menu.tsv vkind live)
 */
#define INFO_X100            100u /* a value in hundredths: whole part / 100, fraction % 100 */
#define INFO_X10             10u  /* a value in tenths: whole part / 10, fraction % 10 */
#define INFO_KHZ_PER_MHZ_X10 100u /* kHz per tenth of a MHz (pixel clock row) */
#define INFO_DIGIT_BLANK     10u  /* a clear cell of one digit width */
#define INFO_DIGIT_DASH      11u /* "-": the value is not known (spec/osd/STYLE.md "Info values") */
#define INFO_SLOTS_MAX       5u  /* most digit cells of one run (a 16-bit value) */

/**
 * info_digits() - the digit cells of one live digit run, right-aligned
 * @value: the number of the run (an integer part, or a fraction part with @zero_pad)
 * @slots: digit cells of the run (menu.tsv digits column), 1..INFO_SLOTS_MAX
 * @zero_pad: fill the leading cells with 0 (the digits after a point: 5 -> "05")
 * @out: @slots codes, left to right
 * Without @zero_pad the leading cells are INFO_DIGIT_BLANK and 0 shows as one "0".
 * Context: any (pure).
 * Return: E_OK; E_ARG when @slots is out of range or @value needs more cells than @slots (then
 * the run shows INFO_DIGIT_DASH right-aligned, never a cut number).
 */
uint8_t info_digits(uint16_t value, uint8_t slots, uint8_t zero_pad, uint8_t XDATA *out) BANKED;

/**
 * info_dash() - the cells of a run whose value is not known: blanks and one dash at the right
 * @slots: digit cells of the run, 1..INFO_SLOTS_MAX (0 or more writes nothing)
 * @out: @slots codes
 * Context: any (pure).
 */
void info_dash(uint8_t slots, uint8_t XDATA *out) BANKED;

#endif /* SILMA_LIB_INFO_CALC_H */
