// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Live values of the OSD info pages (svc/svc_osd_live.h): the OSD service's refresh pass asks for
 * the value parts and then one composed row per EV_OSD_STEP and writes the rows through ip/osd
 * itself. Code bank 2 (BANK2_SRCS) with lib/info_calc and the panel facts it reads, moved out of
 * bank 1 with the OSD service's live rows (bank 1 kept under 1.5 KB free otherwise); main
 * context only.
 */
#include <stddef.h> /* NULL */

#include "ip/osd/osd_tiles.h"
#include "lib/info_calc.h"
#include "lib/panel_facts.h"
#include "lib/records.h"
#include "lib/video_timing.h"
#include "svc/svc.h"
#include "svc/svc_osd_live.h"

/* a last-written code no digit code equals: the next refresh writes every cell */
#define OSD_CODE_NONE OSD_PG_DIGIT_CODES

/* osd_lv.cd: the choice rows composed in the pass so far */
#define OSD_CD_PAGE  1u /* the page's choice row (polarity, panel id, card delay) */
#define OSD_CD_INPUT 2u /* and the input row after it (details page, signal card of a DP build) */

/*
 * one digit run of a live page: the generated row / span / cell count / strip names of
 * tools/gen_osd_page.py live_names
 */
struct osd_live_run {
	uint8_t page; /* OSD_PG_PAGE_* */
	uint8_t row;  /* OSD_PG_ROW_*: the runs of one row are next to each other */
	uint8_t span; /* OSD_PG_SPAN_*: cells of the row's value */
	uint8_t blk;  /* enum osd_live_slot */
	uint8_t slots;
	uint8_t src;    /* enum osd_src, | OSD_SRC_PAD, | OSD_SRC_DOT */
	uint8_t strip;  /* OSD_PG_STRIP_*: first code of the text strip after the run */
	uint8_t nstrip; /* OSD_PG_NSTRIP_*: its cells */
};

enum osd_known {
	OSD_KN_NO,
	OSD_KN_YES,
	OSD_KN_OFF,
};

/*
 * slot of a live row in the OSD service's last codes (one OSD_PG_DIGIT_CELLS block each), per page:
 * build() clears them, so the pages share the blocks
 */
enum osd_live_slot {
	OSD_LIVE_RES,
	OSD_LIVE_REFRESH,
	OSD_LIVE_CLOCK,
	OSD_LIVE_HFREQ,
	OSD_LIVE_TOTALS,
	OSD_LIVE_DELAY,
};

/* the slots of the "Panel & system" page */
enum osd_sys_slot {
	OSD_LIVE_LINK,
	OSD_LIVE_EDP,
	OSD_LIVE_BACKLIGHT,
};

STATIC_ASSERT(OSD_LIVE_DELAY < OSD_PG_DIGIT_ROWS, "every live row has a block of last codes");
STATIC_ASSERT(OSD_LIVE_BACKLIGHT < OSD_PG_DIGIT_ROWS, "every live row has a block of last codes");

/* the value source of a digit run; OSD_SRC_PAD: the run keeps its leading zeros (a fraction) */
enum osd_src {
	OSD_SRC_H_ACTIVE,
	OSD_SRC_V_ACTIVE,
	OSD_SRC_HZ,
	OSD_SRC_HZ_FRAC,
	OSD_SRC_MHZ,
	OSD_SRC_MHZ_FRAC,
	OSD_SRC_KHZ,
	OSD_SRC_KHZ_FRAC,
	OSD_SRC_H_TOTAL,
	OSD_SRC_V_TOTAL,
	OSD_SRC_BRIGHT,
	OSD_SRC_RATE, /* the panel facts: known without an input (svc_panel_facts) */
	OSD_SRC_RATE_FRAC,
	OSD_SRC_LANES,
	OSD_SRC_EDP,
	OSD_SRC_EDP_FRAC,
	OSD_SRC_MS,
	OSD_SRC_MS_FRAC,
	OSD_SRC_LINES,
	OSD_SRC_CARD_MS, /* the card's delay runs: blank cells while the card's delay setting is Off
			  */
	OSD_SRC_CARD_MS_FRAC,
	OSD_SRC_CARD_LINES,
};

#define OSD_SRC_PAD 0x80u /* flag bit above every OSD_SRC_**/
/* a "." follows the run: digit+dot cell at its end [spec/osd/menu.tsv] */
#define OSD_SRC_DOT   0x40u
#define OSD_SRC_FLAGS (OSD_SRC_PAD | OSD_SRC_DOT)
STATIC_ASSERT(OSD_SRC_CARD_LINES < OSD_SRC_DOT, "the flags are above every source");

/* every live digit run, in row order per page (spec/osd/menu.tsv vkind live) */
static const struct osd_live_run osd_live[] = {
	{ OSD_PG_PAGE_DETAILS, OSD_PG_ROW_DETAILS_RESOLUTION, OSD_PG_SPAN_DETAILS_RESOLUTION,
	  OSD_LIVE_RES, OSD_PG_SLOTS_DETAILS_RESOLUTION_0, OSD_SRC_H_ACTIVE,
	  OSD_PG_STRIP_DETAILS_RESOLUTION_0, OSD_PG_NSTRIP_DETAILS_RESOLUTION_0 },
	{ OSD_PG_PAGE_DETAILS, OSD_PG_ROW_DETAILS_RESOLUTION, OSD_PG_SPAN_DETAILS_RESOLUTION,
	  OSD_LIVE_RES, OSD_PG_SLOTS_DETAILS_RESOLUTION_1, OSD_SRC_V_ACTIVE,
	  OSD_PG_STRIP_DETAILS_RESOLUTION_1, OSD_PG_NSTRIP_DETAILS_RESOLUTION_1 },
	{ OSD_PG_PAGE_DETAILS, OSD_PG_ROW_DETAILS_REFRESH, OSD_PG_SPAN_DETAILS_REFRESH,
	  OSD_LIVE_REFRESH, OSD_PG_SLOTS_DETAILS_REFRESH_0, OSD_SRC_HZ | OSD_SRC_DOT,
	  OSD_PG_STRIP_DETAILS_REFRESH_0, OSD_PG_NSTRIP_DETAILS_REFRESH_0 },
	{ OSD_PG_PAGE_DETAILS, OSD_PG_ROW_DETAILS_REFRESH, OSD_PG_SPAN_DETAILS_REFRESH,
	  OSD_LIVE_REFRESH, OSD_PG_SLOTS_DETAILS_REFRESH_1, OSD_SRC_HZ_FRAC | OSD_SRC_PAD,
	  OSD_PG_STRIP_DETAILS_REFRESH_1, OSD_PG_NSTRIP_DETAILS_REFRESH_1 },
	{ OSD_PG_PAGE_DETAILS, OSD_PG_ROW_DETAILS_PIXEL_CLOCK, OSD_PG_SPAN_DETAILS_PIXEL_CLOCK,
	  OSD_LIVE_CLOCK, OSD_PG_SLOTS_DETAILS_PIXEL_CLOCK_0, OSD_SRC_MHZ | OSD_SRC_DOT,
	  OSD_PG_STRIP_DETAILS_PIXEL_CLOCK_0, OSD_PG_NSTRIP_DETAILS_PIXEL_CLOCK_0 },
	{ OSD_PG_PAGE_DETAILS, OSD_PG_ROW_DETAILS_PIXEL_CLOCK, OSD_PG_SPAN_DETAILS_PIXEL_CLOCK,
	  OSD_LIVE_CLOCK, OSD_PG_SLOTS_DETAILS_PIXEL_CLOCK_1, OSD_SRC_MHZ_FRAC,
	  OSD_PG_STRIP_DETAILS_PIXEL_CLOCK_1, OSD_PG_NSTRIP_DETAILS_PIXEL_CLOCK_1 },
	{ OSD_PG_PAGE_DETAILS, OSD_PG_ROW_DETAILS_H_FREQUENCY, OSD_PG_SPAN_DETAILS_H_FREQUENCY,
	  OSD_LIVE_HFREQ, OSD_PG_SLOTS_DETAILS_H_FREQUENCY_0, OSD_SRC_KHZ | OSD_SRC_DOT,
	  OSD_PG_STRIP_DETAILS_H_FREQUENCY_0, OSD_PG_NSTRIP_DETAILS_H_FREQUENCY_0 },
	{ OSD_PG_PAGE_DETAILS, OSD_PG_ROW_DETAILS_H_FREQUENCY, OSD_PG_SPAN_DETAILS_H_FREQUENCY,
	  OSD_LIVE_HFREQ, OSD_PG_SLOTS_DETAILS_H_FREQUENCY_1, OSD_SRC_KHZ_FRAC,
	  OSD_PG_STRIP_DETAILS_H_FREQUENCY_1, OSD_PG_NSTRIP_DETAILS_H_FREQUENCY_1 },
	{ OSD_PG_PAGE_DETAILS, OSD_PG_ROW_DETAILS_H_V_TOTAL, OSD_PG_SPAN_DETAILS_H_V_TOTAL,
	  OSD_LIVE_TOTALS, OSD_PG_SLOTS_DETAILS_H_V_TOTAL_0, OSD_SRC_H_TOTAL,
	  OSD_PG_STRIP_DETAILS_H_V_TOTAL_0, OSD_PG_NSTRIP_DETAILS_H_V_TOTAL_0 },
	{ OSD_PG_PAGE_DETAILS, OSD_PG_ROW_DETAILS_H_V_TOTAL, OSD_PG_SPAN_DETAILS_H_V_TOTAL,
	  OSD_LIVE_TOTALS, OSD_PG_SLOTS_DETAILS_H_V_TOTAL_1, OSD_SRC_V_TOTAL,
	  OSD_PG_STRIP_DETAILS_H_V_TOTAL_1, OSD_PG_NSTRIP_DETAILS_H_V_TOTAL_1 },
	{ OSD_PG_PAGE_DETAILS, OSD_PG_ROW_DETAILS_SCALER_DELAY, OSD_PG_SPAN_DETAILS_SCALER_DELAY,
	  OSD_LIVE_DELAY, OSD_PG_SLOTS_DETAILS_SCALER_DELAY_0, OSD_SRC_MS | OSD_SRC_DOT,
	  OSD_PG_STRIP_DETAILS_SCALER_DELAY_0, OSD_PG_NSTRIP_DETAILS_SCALER_DELAY_0 },
	{ OSD_PG_PAGE_DETAILS, OSD_PG_ROW_DETAILS_SCALER_DELAY, OSD_PG_SPAN_DETAILS_SCALER_DELAY,
	  OSD_LIVE_DELAY, OSD_PG_SLOTS_DETAILS_SCALER_DELAY_1, OSD_SRC_MS_FRAC | OSD_SRC_PAD,
	  OSD_PG_STRIP_DETAILS_SCALER_DELAY_1, OSD_PG_NSTRIP_DETAILS_SCALER_DELAY_1 },
	{ OSD_PG_PAGE_DETAILS, OSD_PG_ROW_DETAILS_SCALER_DELAY, OSD_PG_SPAN_DETAILS_SCALER_DELAY,
	  OSD_LIVE_DELAY, OSD_PG_SLOTS_DETAILS_SCALER_DELAY_2, OSD_SRC_LINES,
	  OSD_PG_STRIP_DETAILS_SCALER_DELAY_2, OSD_PG_NSTRIP_DETAILS_SCALER_DELAY_2 },
	{ OSD_PG_PAGE_SIGNAL, OSD_PG_ROW_SIGNAL_HDMI, OSD_PG_SPAN_SIGNAL_HDMI, OSD_LIVE_RES,
	  OSD_PG_SLOTS_SIGNAL_HDMI_0, OSD_SRC_H_ACTIVE, OSD_PG_STRIP_SIGNAL_HDMI_0,
	  OSD_PG_NSTRIP_SIGNAL_HDMI_0 },
	{ OSD_PG_PAGE_SIGNAL, OSD_PG_ROW_SIGNAL_HDMI, OSD_PG_SPAN_SIGNAL_HDMI, OSD_LIVE_RES,
	  OSD_PG_SLOTS_SIGNAL_HDMI_1, OSD_SRC_V_ACTIVE, OSD_PG_STRIP_SIGNAL_HDMI_1,
	  OSD_PG_NSTRIP_SIGNAL_HDMI_1 },
	{ OSD_PG_PAGE_SIGNAL, OSD_PG_ROW_SIGNAL_HDMI, OSD_PG_SPAN_SIGNAL_HDMI, OSD_LIVE_RES,
	  OSD_PG_SLOTS_SIGNAL_HDMI_2, OSD_SRC_HZ | OSD_SRC_DOT, OSD_PG_STRIP_SIGNAL_HDMI_2,
	  OSD_PG_NSTRIP_SIGNAL_HDMI_2 },
	{ OSD_PG_PAGE_SIGNAL, OSD_PG_ROW_SIGNAL_HDMI, OSD_PG_SPAN_SIGNAL_HDMI, OSD_LIVE_RES,
	  OSD_PG_SLOTS_SIGNAL_HDMI_3, OSD_SRC_HZ_FRAC | OSD_SRC_PAD, OSD_PG_STRIP_SIGNAL_HDMI_3,
	  OSD_PG_NSTRIP_SIGNAL_HDMI_3 },
	{ OSD_PG_PAGE_SIGNAL, OSD_PG_ROW_SIGNAL_SCALER_DELAY, OSD_PG_SPAN_SIGNAL_SCALER_DELAY,
	  OSD_LIVE_DELAY, OSD_PG_SLOTS_SIGNAL_SCALER_DELAY_0, OSD_SRC_CARD_MS | OSD_SRC_DOT,
	  OSD_PG_STRIP_SIGNAL_SCALER_DELAY_0, OSD_PG_NSTRIP_SIGNAL_SCALER_DELAY_0 },
	{ OSD_PG_PAGE_SIGNAL, OSD_PG_ROW_SIGNAL_SCALER_DELAY, OSD_PG_SPAN_SIGNAL_SCALER_DELAY,
	  OSD_LIVE_DELAY, OSD_PG_SLOTS_SIGNAL_SCALER_DELAY_1, OSD_SRC_CARD_MS_FRAC | OSD_SRC_PAD,
	  OSD_PG_STRIP_SIGNAL_SCALER_DELAY_1, OSD_PG_NSTRIP_SIGNAL_SCALER_DELAY_1 },
	{ OSD_PG_PAGE_SIGNAL, OSD_PG_ROW_SIGNAL_SCALER_DELAY, OSD_PG_SPAN_SIGNAL_SCALER_DELAY,
	  OSD_LIVE_DELAY, OSD_PG_SLOTS_SIGNAL_SCALER_DELAY_2, OSD_SRC_CARD_LINES,
	  OSD_PG_STRIP_SIGNAL_SCALER_DELAY_2, OSD_PG_NSTRIP_SIGNAL_SCALER_DELAY_2 },
	{ OSD_PG_PAGE_SYSTEM, OSD_PG_ROW_SYSTEM_LINK, OSD_PG_SPAN_SYSTEM_LINK, OSD_LIVE_LINK,
	  OSD_PG_SLOTS_SYSTEM_LINK_0, OSD_SRC_RATE | OSD_SRC_DOT, OSD_PG_STRIP_SYSTEM_LINK_0,
	  OSD_PG_NSTRIP_SYSTEM_LINK_0 },
	{ OSD_PG_PAGE_SYSTEM, OSD_PG_ROW_SYSTEM_LINK, OSD_PG_SPAN_SYSTEM_LINK, OSD_LIVE_LINK,
	  OSD_PG_SLOTS_SYSTEM_LINK_1, OSD_SRC_RATE_FRAC | OSD_SRC_PAD, OSD_PG_STRIP_SYSTEM_LINK_1,
	  OSD_PG_NSTRIP_SYSTEM_LINK_1 },
	{ OSD_PG_PAGE_SYSTEM, OSD_PG_ROW_SYSTEM_LINK, OSD_PG_SPAN_SYSTEM_LINK, OSD_LIVE_LINK,
	  OSD_PG_SLOTS_SYSTEM_LINK_2, OSD_SRC_LANES, OSD_PG_STRIP_SYSTEM_LINK_2,
	  OSD_PG_NSTRIP_SYSTEM_LINK_2 },
	{ OSD_PG_PAGE_SYSTEM, OSD_PG_ROW_SYSTEM_EDP, OSD_PG_SPAN_SYSTEM_EDP, OSD_LIVE_EDP,
	  OSD_PG_SLOTS_SYSTEM_EDP_0, OSD_SRC_EDP | OSD_SRC_DOT, OSD_PG_STRIP_SYSTEM_EDP_0,
	  OSD_PG_NSTRIP_SYSTEM_EDP_0 },
	{ OSD_PG_PAGE_SYSTEM, OSD_PG_ROW_SYSTEM_EDP, OSD_PG_SPAN_SYSTEM_EDP, OSD_LIVE_EDP,
	  OSD_PG_SLOTS_SYSTEM_EDP_1, OSD_SRC_EDP_FRAC, OSD_PG_STRIP_SYSTEM_EDP_1,
	  OSD_PG_NSTRIP_SYSTEM_EDP_1 },
	{ OSD_PG_PAGE_SYSTEM, OSD_PG_ROW_SYSTEM_BACKLIGHT, OSD_PG_SPAN_SYSTEM_BACKLIGHT,
	  OSD_LIVE_BACKLIGHT, OSD_PG_SLOTS_SYSTEM_BACKLIGHT_0, OSD_SRC_BRIGHT,
	  OSD_PG_STRIP_SYSTEM_BACKLIGHT_0, OSD_PG_NSTRIP_SYSTEM_BACKLIGHT_0 },
};

#define OSD_LIVE_RUNS ((uint8_t)ARRAY_LEN(osd_live))

/* L12: the one state of the live values; delay and v first (E3.2 harness reads them by offset) */
static struct {
	struct info_delay delay; /* scaler delay of the refresh */
	struct {
		bool known;   /* svc_in holds a measured timing (svc_in.known, non-zero divisors) */
		bool dk;      /* delay known */
		uint16_t r;   /* refresh, hundredths of a hertz */
		uint16_t lk;  /* line frequency, tenths of a kHz */
		uint16_t mhz; /* pixel clock, tenths of a MHz */
	} v;
	uint8_t page;            /* OSD_PG_PAGE_* of the pass */
	uint8_t card_dly;        /* the card's delay setting of the pass */
	uint16_t bright;         /* the Backlight value of the pass */
	uint8_t li;              /* the pass's next osd_live index */
	uint8_t cd;              /* the page's choice row is composed */
	uint8_t kn;              /* src_value(): OSD_KN_* of the value it returned */
	uint16_t val;            /* run_fill(): the run's value */
	uint8_t rs;              /* run_fill(): the run's cell count, then its shown digits */
	uint8_t rsrc;            /* run_fill(): the run's source (enum osd_src) */
	struct osd_live_row out; /* the composed row */
	uint8_t last[OSD_PG_DIGIT_ROWS * OSD_PG_DIGIT_CELLS]; /* codes written, per live row */
} XDATA osd_lv;

/*
 * The input values of the refresh into osd_lv.v in three live pass parts, each with its 32-bit
 * divisions (lib/info_calc); v.known / v.dk false: the rows show dashes. Part one: the refresh.
 */
static void info_values(void)
{
	osd_lv.v.known = false;
	osd_lv.v.dk = false;
	if (!svc_in.known || svc_in.t.pixel_khz == 0u || svc_in.t.h_total == 0u ||
	    svc_in.t.v_total == 0u)
		return;
	osd_lv.v.known = true;
	osd_lv.v.r = info_refresh_x100(svc_in.t.pixel_khz, svc_in.t.h_total, svc_in.t.v_total);
}

/* part two: line frequency and pixel clock */
static void info_rates(void)
{
	if (!osd_lv.v.known)
		return;
	osd_lv.v.lk = info_line_khz_x10(svc_in.t.pixel_khz, svc_in.t.h_total);
	osd_lv.v.mhz = info_clock_mhz_x10(svc_in.t.pixel_khz);
}

/* part three: the scaler delay of the written frame-sync delay */
static void delay_values(void)
{
	if (!osd_lv.v.known)
		return;
	osd_lv.delay.clocks = svc_disp_sync_clocks();
	osd_lv.delay.h_total = svc_in.t.h_total;
	osd_lv.delay.pixel_khz = svc_in.t.pixel_khz;
	if (info_scaler_delay(&osd_lv.delay) == E_OK)
		osd_lv.v.dk = true;
}

/*
 * a panel fact source (OSD_SRC_RATE .. OSD_SRC_EDP_FRAC) of svc_panel_facts(): dashes while the
 * link is down or the fact is not read yet
 */
static uint16_t fact_value(uint8_t src)
{
	const struct panel_facts XDATA *f = svc_panel_facts();
	uint16_t v;

	if (src == OSD_SRC_LANES)
		v = (f->have & PANEL_HAVE_LINK) ? f->lanes : 0u;
	else if (src >= OSD_SRC_EDP)
		v = panel_facts_edp_x10(f);
	else
		v = panel_facts_rate_x100(f);
	if (v == 0u) {
		osd_lv.kn = OSD_KN_NO;
		return 0u;
	}
	if (src == OSD_SRC_RATE)
		return v / INFO_X100;
	if (src == OSD_SRC_RATE_FRAC)
		return v % INFO_X100;
	if (src == OSD_SRC_EDP)
		return v / INFO_X10;
	if (src == OSD_SRC_EDP_FRAC)
		return v % INFO_X10;
	return v;
}

/* the value of source @src (enum osd_src); osd_lv.kn tells whether it is shown */
static uint16_t src_value(uint8_t src)
{
	osd_lv.kn = osd_lv.v.known ? OSD_KN_YES : OSD_KN_NO;
	if (src >= OSD_SRC_CARD_MS) {
		if (!osd_lv.card_dly)
			osd_lv.kn = OSD_KN_OFF;
		src = (uint8_t)(src - (OSD_SRC_CARD_MS - OSD_SRC_MS));
	}
	if (src >= OSD_SRC_MS && osd_lv.kn == OSD_KN_YES && !osd_lv.v.dk)
		osd_lv.kn = OSD_KN_NO;
	switch (src) {
	case OSD_SRC_H_ACTIVE:
		return svc_in.t.h_active;
	case OSD_SRC_V_ACTIVE:
		return svc_in.t.v_active;
	case OSD_SRC_HZ:
		return osd_lv.v.r / INFO_X100;
	case OSD_SRC_HZ_FRAC:
		return osd_lv.v.r % INFO_X100;
	case OSD_SRC_MHZ:
		return osd_lv.v.mhz / INFO_X10;
	case OSD_SRC_MHZ_FRAC:
		return osd_lv.v.mhz % INFO_X10;
	case OSD_SRC_KHZ:
		return osd_lv.v.lk / INFO_X10;
	case OSD_SRC_KHZ_FRAC:
		return osd_lv.v.lk % INFO_X10;
	case OSD_SRC_H_TOTAL:
		return svc_in.t.h_total;
	case OSD_SRC_V_TOTAL:
		return svc_in.t.v_total;
	case OSD_SRC_MS:
		return osd_lv.delay.ms_x100 / INFO_X100;
	case OSD_SRC_MS_FRAC:
		return osd_lv.delay.ms_x100 % INFO_X100;
	case OSD_SRC_LINES:
		return osd_lv.delay.lines;
	default:
		break;
	}
	osd_lv.kn = OSD_KN_YES; /* the "Panel & system" rows: known without an input */
	if (src != OSD_SRC_BRIGHT)
		return fact_value(src);
	return osd_lv.bright;
}

/*
 * the cells of live run @i (osd_live) after the row's codes so far; the run's fields are copied to
 * osd_lv first so no value lives across the calls (the image's internal RAM is full, DSEG)
 */
static void run_fill(uint8_t i)
{
	uint8_t k;

	osd_lv.rs = osd_live[i].slots;
	osd_lv.rsrc = osd_live[i].src;
	osd_lv.val = src_value(osd_lv.rsrc & (uint8_t)~OSD_SRC_FLAGS);
	/* a row off (the card's delay row) shows no run and no strip: the span stays blank */
	if (osd_lv.kn == OSD_KN_OFF ||
	    (uint8_t)(osd_lv.rs + osd_live[i].nstrip + osd_lv.out.n) > OSD_PG_DIGIT_CELLS)
		return;
	if (osd_lv.kn == OSD_KN_NO)
		info_dash(osd_lv.rs, &osd_lv.out.codes[osd_lv.out.n]);
	else
		(void)info_digits(osd_lv.val, osd_lv.rs, osd_lv.rsrc & OSD_SRC_PAD,
				  &osd_lv.out.codes[osd_lv.out.n]);
	/* the run without its leading blanks: the value is right-aligned as a whole */
	while (osd_lv.rs > 1u && osd_lv.out.codes[osd_lv.out.n] == INFO_DIGIT_BLANK) {
		for (k = 1u; k < osd_lv.rs; k++)
			osd_lv.out.codes[osd_lv.out.n + k - 1u] =
				osd_lv.out.codes[osd_lv.out.n + k];
		osd_lv.rs--;
	}
	osd_lv.out.n = (uint8_t)(osd_lv.out.n + osd_lv.rs);
	if (osd_lv.rsrc & OSD_SRC_DOT)
		osd_lv.out.codes[osd_lv.out.n - 1u] += OSD_PG_DIGIT_DOT;
	for (k = 0u; k < osd_live[i].nstrip; k++)
		osd_lv.out.codes[osd_lv.out.n++] = (uint8_t)(osd_live[i].strip + k);
}

/*
 * the composed row right-aligned in its span of @span cells (osd_lv.out.n codes so far): blanks on
 * the left [tools/osd_design.py span_keys, USER Amendment 13 "30.00 Hz" as one word]. No
 * row is longer than its span: tools/gen_osd_page.py live_fit fails the build when the widest
 * runs and strips of a row do not fit.
 */
static void row_align(uint8_t span)
{
	uint8_t k;

	osd_lv.rs = (uint8_t)(span - osd_lv.out.n);
	for (k = osd_lv.out.n; k > 0u; k--)
		osd_lv.out.codes[k - 1u + osd_lv.rs] = osd_lv.out.codes[k - 1u];
	for (k = 0u; k < osd_lv.rs; k++)
		osd_lv.out.codes[k] = INFO_DIGIT_BLANK;
	osd_lv.out.n = span;
}

/*
 * value of the Signal page's polarity row: a choice by the source's two sign bits, or the dash
 * (svc_in.src_polarity: on HDMI the measured timing has the DE-made syncs, both positive)
 */
static uint8_t pol_value(void)
{
	uint8_t v = 0u;

	if (!osd_lv.v.known)
		return OSD_PG_POL_DASH;
	if (!(svc_in.src_polarity & VIDEO_HSYNC_POSITIVE))
		v |= OSD_PG_POL_H_NEG;
	if (!(svc_in.src_polarity & VIDEO_VSYNC_POSITIVE))
		v |= OSD_PG_POL_V_NEG;
	return v;
}

/*
 * the choice rows of the live page, after its digit rows: the polarity row (Signal page), the
 * panel id row ("Panel & system") or the card's delay row (signal card); NULL once composed. In a
 * DP build the Signal page has a second one, the input row after the polarity row.
 */
static const struct osd_live_row XDATA *choice_row(void)
{
	if (osd_lv.cd) {
		/*
		 * the input row names the shown input (svc_input_named(): never a dash), on the
		 * signal card its label; the DP stream has both rows, a one-input stream neither:
		 * the branch is constant false there [spec/osd/README.md "Input rows in DP
		 * builds"]
		 */
		if ((OSD_ROW_HAS(OSD_PG_ROW_DETAILS_INPUT) ||
		     OSD_ROW_HAS(OSD_PG_ROW_SIGNAL_INPUT)) &&
		    osd_lv.cd == OSD_CD_PAGE &&
		    (osd_lv.page == OSD_PG_PAGE_DETAILS || osd_lv.page == OSD_PG_PAGE_SIGNAL)) {
			osd_lv.cd = OSD_CD_INPUT;
			osd_lv.out.row = osd_lv.page == OSD_PG_PAGE_DETAILS ?
						 OSD_PG_ROW_DETAILS_INPUT :
						 OSD_PG_ROW_SIGNAL_INPUT;
			osd_lv.out.codes[0] = svc_input_named();
			return &osd_lv.out;
		}
		return NULL;
	}
	osd_lv.cd = 1u;
	osd_lv.out.choice = 1u;
	if (osd_lv.page == OSD_PG_PAGE_DETAILS) {
		/*
		 * the polarity row follows the source's sync signs: one of the fixed choices by
		 * map writes, a dash with no measured timing [spec/osd/info_fields.tsv
		 * polarity]
		 */
		osd_lv.out.row = OSD_PG_ROW_DETAILS_POLARITY;
		osd_lv.out.codes[0] = pol_value();
	} else if (osd_lv.page == OSD_PG_PAGE_SYSTEM) {
		/*
		 * the panel id row: the panel against the board profile, "not read yet" until the
		 * panel service reads the EDID (BL-098) [spec/osd/info_fields.tsv
		 * panel_check]
		 */
		osd_lv.out.row = OSD_PG_ROW_SYSTEM_PANEL_ID;
		osd_lv.out.codes[0] =
			panel_facts_check(svc_panel_facts(), OSD_PG_PANEL_W, OSD_PG_PANEL_H);
	} else {
		/* the card's delay row: cells follow the setting (digits: run_fill) */
		osd_lv.out.row = OSD_PG_ROW_SIGNAL_SCALER_DELAY;
		osd_lv.out.codes[0] = osd_lv.card_dly ? OSD_PG_ROW_ON : OSD_PG_ROW_OFF;
	}
	return &osd_lv.out;
}

/* the composed row against the codes last written: no codes (n = 0) when none differs */
static void last_diff(void)
{
	uint8_t XDATA *last = &osd_lv.last[osd_lv.out.blk * OSD_PG_DIGIT_CELLS];
	uint8_t k;
	uint8_t diff = 0u;

	for (k = 0u; k < osd_lv.out.n; k++) {
		diff |= (uint8_t)(last[k] ^ osd_lv.out.codes[k]);
		last[k] = osd_lv.out.codes[k];
	}
	if (diff == 0u)
		osd_lv.out.n = 0u;
}

/*
 * One live row of the shown page from the published input timing (svc_in), lib/info_calc and the
 * written frame-sync delay (svc_disp_sync_clocks): the runs of the row from osd_lv.li (spec/osd/
 * STYLE.md "Info values"). No measured timing: every input run shows dashes.
 */
const struct osd_live_row XDATA *svc_osd_live_row(void) BANKED
{
	while (osd_lv.li < OSD_LIVE_RUNS && osd_live[osd_lv.li].page != osd_lv.page)
		osd_lv.li++;
	if (osd_lv.li >= OSD_LIVE_RUNS)
		return choice_row();
	osd_lv.out.choice = 0u;
	osd_lv.out.n = 0u;
	osd_lv.out.row = osd_live[osd_lv.li].row;
	osd_lv.out.blk = osd_live[osd_lv.li].blk;
	do {
		run_fill(osd_lv.li);
		osd_lv.li++;
	} while (osd_lv.li < OSD_LIVE_RUNS && osd_live[osd_lv.li].page == osd_lv.page &&
		 osd_live[osd_lv.li].row == osd_live[osd_lv.li - 1u].row);
	row_align(osd_live[osd_lv.li - 1u].span);
	last_diff();
	return &osd_lv.out;
}

void svc_osd_live_reset(void) BANKED
{
	uint8_t i;

	for (i = 0u; i < sizeof(osd_lv.last); i++)
		osd_lv.last[i] = OSD_CODE_NONE;
}

void svc_osd_live_begin(uint8_t page, uint8_t card_dly, uint16_t bright) BANKED
{
	osd_lv.page = page;
	osd_lv.card_dly = card_dly;
	osd_lv.bright = bright;
	osd_lv.li = 0u;
	osd_lv.cd = 0u;
}

void svc_osd_live_part(uint8_t part) BANKED
{
	if (part == OSD_LV_VALUES)
		info_values();
	else if (part == OSD_LV_RATES)
		info_rates();
	else
		delay_values();
}
