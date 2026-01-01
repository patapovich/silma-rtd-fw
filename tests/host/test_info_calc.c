// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/info_calc: refresh rate, line rate and scaler delay against a double reference
 * over a mode table (CTA-861 / DMT totals and pixel clocks, the bench mode N30) and every sync
 * delay from 0 to 4095 lines of each mode (more than the delay registers hold, so every delay any
 * panel profile's plan can program is inside the sweep).
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "lib/info_calc.h"
#include "tests/host/expect.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define EXPECT_EQ(a, b)                                                            \
	EXPECT((unsigned long)(a) == (unsigned long)(b), "%s = %lu, want %lu", #a, \
	       (unsigned long)(a), (unsigned long)(b))

struct mode {
	const char *name;
	unsigned long pixel_khz;
	unsigned int h_total;
	unsigned int v_total;
	unsigned int refresh_x100; /* expected, by hand from the standard's numbers */
	unsigned int line_khz_x10;
};

/* the scaler delay of @clocks with the inputs in the struct, as svc_osd fills it */
static uint8_t delay4(uint32_t clocks, uint16_t h_total, uint32_t pixel_khz, struct info_delay *d)
{
	d->clocks = clocks;
	d->h_total = h_total;
	d->pixel_khz = pixel_khz;
	return info_scaler_delay(d);
}

static const struct mode modes[] = {
	{ "640x480 59.94", 25175UL, 800u, 525u, 5994u, 315u },
	{ "1024x768 60", 65000UL, 1344u, 806u, 6000u, 484u },
	{ "1280x720 60", 74250UL, 1650u, 750u, 6000u, 450u },
	{ "1920x1080 60", 148500UL, 2200u, 1125u, 6000u, 675u },
	{ "1920x1080 59.94", 148352UL, 2200u, 1125u, 5994u, 674u },
	{ "1920x1080 50", 148500UL, 2640u, 1125u, 5000u, 563u },
	{ "3840x2160 30", 297000UL, 4400u, 2250u, 3000u, 675u },
	/* bench mode N30 at its 100 kHz band rate (98.6328 MHz -> 98.6; svc_hdmi publishes 98613)
	 */
	{ "2048x1536 30 N30", 98600UL, 2208u, 1489u, 2999u, 447u },
};

static unsigned long ref_round(double x)
{
	return (unsigned long)floor(x + 0.5);
}

static void test_rates(void)
{
	unsigned int n;

	for (n = 0; n < ARRAY_SIZE(modes); n++) {
		const struct mode *m = &modes[n];

		EXPECT(info_refresh_x100(m->pixel_khz, m->h_total, m->v_total) == m->refresh_x100,
		       "%s refresh %u", m->name,
		       info_refresh_x100(m->pixel_khz, m->h_total, m->v_total));
		EXPECT(info_line_khz_x10(m->pixel_khz, m->h_total) == m->line_khz_x10,
		       "%s line rate %u", m->name, info_line_khz_x10(m->pixel_khz, m->h_total));
	}
	EXPECT_EQ(info_refresh_x100(0u, 2200u, 1125u), 0u);
	EXPECT_EQ(info_refresh_x100(148500UL, 0u, 1125u), 0u);
	EXPECT_EQ(info_refresh_x100(148500UL, 2200u, 0u), 0u);
	EXPECT_EQ(info_refresh_x100(0xFFFFFFFFUL, 1u, 1u), 0u); /* overflow guard */
	EXPECT_EQ(info_refresh_x100(1000UL, 1u, 1u), 0u);       /* 1 MHz frames: above 655.35 Hz */
	EXPECT_EQ(info_line_khz_x10(0u, 2200u), 0u);
	EXPECT_EQ(info_line_khz_x10(148500UL, 0u), 0u);
}

/*
 * the pixel clock row: rounded half up to 100 kHz (spec/osd/info_fields.tsv pixel_clock), the
 * published clocks of both receivers, the edges, then a sweep against the integer reference
 */
static void test_clock(void)
{
	unsigned long khz;

	EXPECT_EQ(info_clock_mhz_x10(148497UL), 1485u); /* DP 1080p60 from Mvid / Nvid (emu2) */
	EXPECT_EQ(info_clock_mhz_x10(148500UL), 1485u);
	EXPECT_EQ(info_clock_mhz_x10(148450UL), 1485u); /* half up */
	EXPECT_EQ(info_clock_mhz_x10(148449UL), 1484u);
	EXPECT_EQ(info_clock_mhz_x10(98640UL), 986u);   /* HDMI emulator count 3654 */
	EXPECT_EQ(info_clock_mhz_x10(98613UL), 986u);   /* HDMI bench count 3653 (N30) */
	EXPECT_EQ(info_clock_mhz_x10(197186UL), 1972u); /* HDMI N60 bench count 7306 */
	EXPECT_EQ(info_clock_mhz_x10(25175UL), 252u);
	EXPECT_EQ(info_clock_mhz_x10(0UL), 0u);
	EXPECT_EQ(info_clock_mhz_x10(49UL), 0u);
	EXPECT_EQ(info_clock_mhz_x10(50UL), 1u);
	EXPECT_EQ(info_clock_mhz_x10(6553549UL), 65535u); /* top of the field */
	EXPECT_EQ(info_clock_mhz_x10(6553550UL), 0u);     /* above it */
	EXPECT_EQ(info_clock_mhz_x10(0xFFFFFFCDUL), 0u);  /* the largest input the step adds to */
	EXPECT_EQ(info_clock_mhz_x10(0xFFFFFFFFUL), 0u);  /* overflow guard */
	for (khz = 0UL; khz <= 2000000UL; khz += 7UL)
		EXPECT(info_clock_mhz_x10(khz) == (khz + 50UL) / 100UL, "%lu kHz -> %u", khz,
		       info_clock_mhz_x10(khz));
}

/* every delay of every mode against the double reference, then the bench anchor */
static void test_delay(void)
{
	struct info_delay d;
	unsigned int n;

	for (n = 0; n < ARRAY_SIZE(modes); n++) {
		const struct mode *m = &modes[n];
		unsigned long c, top = 4095UL * m->h_total;

		for (c = 0; c <= top; c += 7u) {
			unsigned long ms = ref_round((double)c * 100.0 / (double)m->pixel_khz);
			unsigned long ln = ref_round((double)c / (double)m->h_total);
			uint8_t err = delay4(c, (uint16_t)m->h_total, m->pixel_khz, &d);

			if (ms > 0xFFFFUL || ln > 0xFFFFUL) {
				if (err != E_ARG || d.ms_x100 != 0u) {
					EXPECT(0, "%s %lu clocks: E_ARG and zeroed", m->name, c);
					break;
				}
				continue;
			}
			if (err != E_OK || d.ms_x100 != ms || d.lines != ln) {
				EXPECT(0, "%s %lu clocks: %u.%02u ms %u lines, want %lu %lu",
				       m->name, c, d.ms_x100 / 100u, d.ms_x100 % 100u, d.lines, ms,
				       ln);
				break;
			}
		}
	}
	/*
	 * N30 reference plan: disp_sync_delay() = 5249 clocks (tests/host/test_disp_plan.c) at H
	 * total 2208 and the published 98.6 MHz: 0.05 ms, 2 lines
	 */
	EXPECT_EQ(delay4(5249UL, 2208u, 98600UL, &d), E_OK);
	EXPECT_EQ(d.ms_x100, 5u);
	EXPECT_EQ(d.lines, 2u);
	/* the format example of spec/osd/STYLE.md: 10 lines of 1080p60 = 0.15 ms */
	EXPECT_EQ(delay4(22000UL, 2200u, 148500UL, &d), E_OK);
	EXPECT_EQ(d.ms_x100, 15u);
	EXPECT_EQ(d.lines, 10u);
	EXPECT_EQ(delay4(100UL, 0u, 148500UL, &d), E_ARG);
	EXPECT_EQ(delay4(100UL, 2200u, 0UL, &d), E_ARG);
	EXPECT_EQ(delay4(0xFFFFFFFFUL, 2200u, 148500UL, &d), E_ARG);
	EXPECT_EQ(d.lines, 0u);
}

#define BLK INFO_DIGIT_BLANK
#define DSH INFO_DIGIT_DASH

/* digit runs of the page: right-aligned, blanks or zeros before, a dash for a value too long */
static void test_digits(void)
{
	static const struct {
		uint16_t v;
		uint8_t slots;
		bool pad;
		uint8_t r;
		uint8_t d[INFO_SLOTS_MAX];
	} c[] = {
		{ 2048u, 4u, false, E_OK, { 2, 0, 4, 8 } },
		{ 30u, 3u, false, E_OK, { BLK, 3, 0 } },
		{ 0u, 1u, false, E_OK, { 0 } },
		{ 0u, 3u, false, E_OK, { BLK, BLK, 0 } },
		{ 5u, 2u, true, E_OK, { 0, 5 } },
		{ 0u, 2u, true, E_OK, { 0, 0 } },
		{ 65535u, 5u, false, E_OK, { 6, 5, 5, 3, 5 } },
		{ 1000u, 3u, false, E_ARG, { BLK, BLK, DSH } },
		{ 1u, 0u, false, E_ARG, { 0 } },
		{ 1u, 6u, false, E_ARG, { 0 } },
	};
	uint8_t out[INFO_SLOTS_MAX + 1u];
	size_t i;
	uint8_t k;

	for (i = 0; i < ARRAY_SIZE(c); i++) {
		memset(out, 0xEE, sizeof(out));
		EXPECT(info_digits(c[i].v, c[i].slots, c[i].pad, out) == c[i].r, "case %zu result",
		       i);
		for (k = 0u; k < c[i].slots && c[i].slots <= INFO_SLOTS_MAX; k++)
			EXPECT(out[k] == c[i].d[k], "case %zu cell %u: %u", i, k, out[k]);
		EXPECT(out[c[i].slots <= INFO_SLOTS_MAX ? c[i].slots : 0u] == 0xEE ||
			       c[i].slots > INFO_SLOTS_MAX,
		       "case %zu writes past the run", i);
	}
	memset(out, 0xEE, sizeof(out));
	info_dash(3u, out);
	EXPECT(out[0] == INFO_DIGIT_BLANK && out[1] == INFO_DIGIT_BLANK &&
		       out[2] == INFO_DIGIT_DASH && out[3] == 0xEE,
	       "dash run");
}

int main(void)
{
	test_rates();
	test_clock();
	test_delay();
	test_digits();
	return expect_summary("test_info_calc");
}
