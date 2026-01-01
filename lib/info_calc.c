// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* Values of the OSD info page and the signal card, see lib/info_calc.h. Pure. */
#include "lib/info_calc.h"

/*
 * unit steps of the fixed-point results (spec/osd/STYLE.md "Info values"), unit facts with no
 * source tag; HUNDREDTHS and TENTHS are also the steps of the 8-bit limits of those results
 */
#define HZ_PER_KHZ 1000UL
#define HUNDREDTHS 100UL
#define TENTHS     10UL
#define U16_LIMIT  0xFFFFUL
#define U32_LIMIT  0xFFFFFFFFUL

/*
 * Scratch of the 32-bit steps, one operation per statement on these fields: an expression that
 * keeps a 32-bit part across a library divide, or works through a pointer, gets a spill place in
 * internal RAM, and the image's internal RAM is full (docs/M0.md IRAM map). Holds nothing
 * between calls.
 */
static struct {
	uint32_t a;  /* the value being worked on; div_round() result */
	uint32_t b;  /* the divisor */
	uint32_t h;  /* half the divisor; the overflow limit of a step */
	uint32_t p;  /* copy of the first argument (pixel clock or delay clocks) */
	uint32_t q;  /* copy of the last argument (V total or pixel clock) */
	uint16_t t;  /* copy of the H total argument */
	uint16_t ms; /* delay_calc(): the delay in hundredths of a millisecond */
	uint16_t ln; /* delay_calc(): the delay in lines */
} XDATA ic;

/* ic.a = ic.a / ic.b rounded half up; ic.b > 0 and ic.a + ic.b / 2 fits */
static void div_round(void)
{
	ic.h = ic.b >> 1;
	ic.a += ic.h;
	ic.a /= ic.b;
}

/* ic.h /= @m: a step of an overflow limit (ic.h = 32-bit maximum less the added part first) */
static void limit(uint8_t m)
{
	ic.h /= m;
}

/* the 16-bit field of a result, 0 when it does not fit */
static uint16_t fit16(void)
{
	return ic.a > U16_LIMIT ? 0u : (uint16_t)ic.a;
}

uint16_t info_refresh_x100(uint32_t pixel_khz, uint16_t h_total, uint16_t v_total) BANKED
{
	if (pixel_khz == 0u || h_total == 0u || v_total == 0u)
		return 0u;
	ic.p = pixel_khz;
	ic.t = h_total;
	ic.q = v_total;
	/* the kHz to Hz step as 10 x 100 (8-bit factors): floor(floor(x / 10) / 100) */
	ic.h = U32_LIMIT - ic.t;
	limit((uint8_t)TENTHS);
	limit((uint8_t)HUNDREDTHS);
	if (ic.p > ic.h)
		return 0u;
	ic.a = ic.p;
	ic.a *= HZ_PER_KHZ;
	ic.b = ic.t;
	div_round(); /* line frequency in Hz */
	ic.h = U32_LIMIT - ic.q;
	limit((uint8_t)HUNDREDTHS);
	if (ic.a > ic.h)
		return 0u;
	ic.a *= HUNDREDTHS;
	ic.b = ic.q;
	div_round();
	return fit16();
}

uint16_t info_line_khz_x10(uint32_t pixel_khz, uint16_t h_total) BANKED
{
	if (pixel_khz == 0u || h_total == 0u)
		return 0u;
	ic.p = pixel_khz;
	ic.t = h_total;
	ic.h = U32_LIMIT - ic.t;
	limit((uint8_t)TENTHS);
	if (ic.p > ic.h)
		return 0u;
	ic.a = ic.p;
	ic.a *= TENTHS;
	ic.b = ic.t;
	div_round();
	return fit16();
}

uint16_t info_clock_mhz_x10(uint32_t pixel_khz) BANKED
{
	ic.a = pixel_khz;
	ic.b = INFO_KHZ_PER_MHZ_X10;
	ic.h = ic.b >> 1;
	ic.h = U32_LIMIT - ic.h;
	if (ic.a > ic.h)
		return 0u;
	div_round();
	return fit16();
}

/* the scaler delay of ic.p clocks into ic.ms / ic.ln (ic.t = H total, ic.q = pixel clock) */
static uint8_t delay_calc(void)
{
	ic.ms = 0u;
	ic.ln = 0u;
	if (ic.t == 0u || ic.q == 0u)
		return E_ARG;
	ic.h = U32_LIMIT - ic.q;
	limit((uint8_t)HUNDREDTHS);
	if (ic.p > ic.h)
		return E_ARG;
	ic.a = ic.p;
	ic.b = ic.t;
	div_round();
	if (ic.a > U16_LIMIT)
		return E_ARG;
	ic.ln = (uint16_t)ic.a;
	/* clocks / kHz = milliseconds */
	ic.a = ic.p;
	ic.a *= HUNDREDTHS;
	ic.b = ic.q;
	div_round();
	if (ic.a > U16_LIMIT) {
		ic.ln = 0u;
		return E_ARG;
	}
	ic.ms = (uint16_t)ic.a;
	return E_OK;
}

uint8_t info_scaler_delay(struct info_delay XDATA *d) BANKED
{
	uint8_t err;

	ic.p = d->clocks;
	ic.t = d->h_total;
	ic.q = d->pixel_khz;
	err = delay_calc();
	d->ms_x100 = ic.ms;
	d->lines = ic.ln;
	return err;
}

void info_dash(uint8_t slots, uint8_t XDATA *out) BANKED
{
	uint8_t i;

	if (slots == 0u || slots > INFO_SLOTS_MAX)
		return;
	for (i = 0u; i + 1u < slots; i++)
		out[i] = INFO_DIGIT_BLANK;
	out[slots - 1u] = INFO_DIGIT_DASH;
}

uint8_t info_digits(uint16_t value, uint8_t slots, uint8_t zero_pad, uint8_t XDATA *out) BANKED
{
	uint8_t i = slots;
	uint8_t d;

	if (slots == 0u || slots > INFO_SLOTS_MAX)
		return E_ARG;
	do {
		d = (uint8_t)(value % TENTHS);
		value /= TENTHS;
		i--;
		out[i] = d;
	} while (i > 0u && value != 0u);
	if (value != 0u) {
		info_dash(slots, out);
		return E_ARG;
	}
	while (i > 0u)
		out[--i] = zero_pad ? 0u : INFO_DIGIT_BLANK;
	return E_OK;
}
