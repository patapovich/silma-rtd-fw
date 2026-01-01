// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Live values of the OSD info pages (svc/svc_osd_live.h): the OSD service's refresh pass asks for
 * the value parts and then one composed row per EV_OSD_STEP and writes the rows through ip/osd
 * itself. Code bank 6 with the panel facts it reads (spec/build/modules.tsv); main context only.
 */
#include <stddef.h> /* NULL */

#include "ip/osd/osd_tiles.h"
#include "lib/info_calc.h"
#include "lib/mode_policy.h"
#include "lib/panel_facts.h"
#include "lib/records.h"
#include "lib/video_timing.h"
#include "lib/work_arena.h" /* WORK_ARENA_DP_ABS */
#include "svc/svc.h"
#include "svc/svc_hdmi_glitch.h" /* svc_hdmi_varies() */
#include "svc/svc_osd_live.h"

/*
 * DEBUG images without LAB, and the images with the USB-C input and the updater: the state is in
 * the fixed XDATA (kernel/kshared.h); target only
 */
#define LV_FIXED (SILMA_TARGET && !SILMA_LAB && (SILMA_DEBUG || WORK_ARENA_DP_ABS))
#if LV_FIXED
#include "kernel/kshared.h" /* X_OSD_LIVE */
#endif

/* a last-written code no digit code equals: the next refresh writes every cell */
#define OSD_CODE_NONE OSD_PG_DIGIT_CODES

/* osd_lv.cd: the choice rows composed in the pass so far */
#define OSD_CD_PAGE  1u /* the page's choice row (polarity, panel id, card delay) */
#define OSD_CD_INPUT 2u /* and the row after it: the input (DP build), VRR (details page) */
#define OSD_CD_SCAN  3u /* the last one of the details page: Scan */
/* the refused card has its range row's digits, then that row's label (refused_row) */
#define OSD_CD_RANGE 1u
#define OSD_CD_LABEL 2u
/*
 * digit cells of one end of the range: an integer uses them all, a rate has two decimals, so the
 * dot follows the cell before the last two [spec/osd/menu.tsv refused / Accepts, 3|2]
 */
#define OSD_RANGE_CELLS (OSD_PG_SLOTS_REFUSED_ACCEPTS_0 + OSD_PG_SLOTS_REFUSED_ACCEPTS_1)
#define OSD_RANGE_HALF  (INFO_X10 / 2u) /* a rate end is rounded half up */
STATIC_ASSERT(OSD_RANGE_CELLS <= INFO_SLOTS_MAX, "one digit run holds an end of the range");
STATIC_ASSERT(OSD_PG_SLOTS_REFUSED_ACCEPTS_2 + OSD_PG_SLOTS_REFUSED_ACCEPTS_3 == OSD_RANGE_CELLS,
	      "both ends of the range have the same cells");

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

/* the slots of the "About" page */
enum osd_sys_slot {
	OSD_LIVE_LINK,
	OSD_LIVE_EDP,
	OSD_LIVE_BACKLIGHT,
};

STATIC_ASSERT(OSD_LIVE_DELAY < OSD_PG_DIGIT_ROWS, "every live row has a block of last codes");
STATIC_ASSERT(OSD_LIVE_BACKLIGHT < OSD_PG_DIGIT_ROWS, "every live row has a block of last codes");
/* svc/svc_input.c has the same for the images with the DP receiver */
#if HDMI2_IMAGE && BOARD_HDMI2 /* not in a host test with the pages of another board */
STATIC_ASSERT(OSD_PG_INPUT_HDMI == SVC_NAMED_HDMI && OSD_PG_INPUT_MINI_HDMI == SVC_NAMED_HDMI2,
	      "the input names of the OSD are the codes of svc_input_named()");
#endif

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
	{ OSD_PG_PAGE_SIGNAL, OSD_PG_ROW_SIGNAL_REFRESH, OSD_PG_SPAN_SIGNAL_REFRESH,
	  OSD_LIVE_REFRESH, OSD_PG_SLOTS_SIGNAL_REFRESH_0, OSD_SRC_HZ | OSD_SRC_DOT,
	  OSD_PG_STRIP_SIGNAL_REFRESH_0, OSD_PG_NSTRIP_SIGNAL_REFRESH_0 },
	{ OSD_PG_PAGE_SIGNAL, OSD_PG_ROW_SIGNAL_REFRESH, OSD_PG_SPAN_SIGNAL_REFRESH,
	  OSD_LIVE_REFRESH, OSD_PG_SLOTS_SIGNAL_REFRESH_1, OSD_SRC_HZ_FRAC | OSD_SRC_PAD,
	  OSD_PG_STRIP_SIGNAL_REFRESH_1, OSD_PG_NSTRIP_SIGNAL_REFRESH_1 },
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
	/* the refused card; its range row is composed by refused_row() */
	{ OSD_PG_PAGE_REFUSED, OSD_PG_ROW_REFUSED_RESOLUTION, OSD_PG_SPAN_REFUSED_RESOLUTION,
	  OSD_LIVE_RES, OSD_PG_SLOTS_REFUSED_RESOLUTION_0, OSD_SRC_H_ACTIVE,
	  OSD_PG_STRIP_REFUSED_RESOLUTION_0, OSD_PG_NSTRIP_REFUSED_RESOLUTION_0 },
	{ OSD_PG_PAGE_REFUSED, OSD_PG_ROW_REFUSED_RESOLUTION, OSD_PG_SPAN_REFUSED_RESOLUTION,
	  OSD_LIVE_RES, OSD_PG_SLOTS_REFUSED_RESOLUTION_1, OSD_SRC_V_ACTIVE,
	  OSD_PG_STRIP_REFUSED_RESOLUTION_1, OSD_PG_NSTRIP_REFUSED_RESOLUTION_1 },
	{ OSD_PG_PAGE_REFUSED, OSD_PG_ROW_REFUSED_REFRESH, OSD_PG_SPAN_REFUSED_REFRESH,
	  OSD_LIVE_REFRESH, OSD_PG_SLOTS_REFUSED_REFRESH_0, OSD_SRC_HZ | OSD_SRC_DOT,
	  OSD_PG_STRIP_REFUSED_REFRESH_0, OSD_PG_NSTRIP_REFUSED_REFRESH_0 },
	{ OSD_PG_PAGE_REFUSED, OSD_PG_ROW_REFUSED_REFRESH, OSD_PG_SPAN_REFUSED_REFRESH,
	  OSD_LIVE_REFRESH, OSD_PG_SLOTS_REFUSED_REFRESH_1, OSD_SRC_HZ_FRAC | OSD_SRC_PAD,
	  OSD_PG_STRIP_REFUSED_REFRESH_1, OSD_PG_NSTRIP_REFUSED_REFRESH_1 },
};

#define OSD_LIVE_RUNS ((uint8_t)ARRAY_LEN(osd_live))

#if LV_FIXED
/* no room for the state in the linker area */
#define LV_AT __at(X_OSD_LIVE)
#else
#define LV_AT
#endif

/* L12: the one state of the live values; delay and v first (E3.2 harness reads them by offset) */
static struct {
	struct info_delay delay; /* scaler delay of the refresh */
	struct {
		bool known;   /* svc_in holds a measured timing (svc_in.known, non-zero divisors) */
		bool dk;      /* delay known */
		uint16_t r;   /* refresh, hundredths of a hertz */
		uint16_t lk;  /* line frequency, tenths of a kHz; refused card: range_ends() */
		uint16_t mhz; /* pixel clock, tenths of a MHz; refused card: range_ends() */
	} v;
	uint8_t page;     /* OSD_PG_PAGE_* of the pass */
	uint8_t card_dly; /* the card's delay setting of the pass */
	uint16_t bright;  /* the Backlight value of the pass; refused card: range_ends() */
	uint8_t li;       /* the pass's next osd_live index */
	uint8_t cd;       /* OSD_CD_*: the last choice step composed, 0 = none */
	uint8_t kn;       /* src_value(): OSD_KN_* of the value it returned */
	uint16_t val;     /* run_fill(): the run's value */
	/*
	 * run_fill(): the run's cell count, then its shown digits, then its strip's cells;
	 * row_align(): the row's span
	 */
	uint8_t rs;
	uint8_t rsrc; /* run_fill(): the run's source (enum osd_src), then its strip's next code */
	struct osd_live_row out;                              /* the composed row */
	uint8_t last[OSD_PG_DIGIT_ROWS * OSD_PG_DIGIT_CELLS]; /* codes written, per live row */
} XDATA LV_AT osd_lv;
#if LV_FIXED
STATIC_ASSERT(sizeof(osd_lv) <= OSD_LIVE_LEN, "kernel/kshared.h keeps the room");
#endif

#if (SILMA_DEBUG || WORK_ARENA_DP_ABS) && !SILMA_LAB
/* nothing at boot clears the fixed XDATA */
static void live_clear(void)
{
	uint8_t XDATA *p = (uint8_t XDATA *)&osd_lv;
	uint8_t i;

	for (i = 0u; i < (uint8_t)sizeof(osd_lv); i++)
		p[i] = 0u;
}
#else
#define live_clear() ((void)0)
#endif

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

/* the label of the range row is the refusal's unit where it has one (range_ends) */
STATIC_ASSERT(OSD_PG_RANGE_TIMING == POLICY_UNIT_NONE, "no unit: the timing");
STATIC_ASSERT(OSD_PG_RANGE_LINE == POLICY_UNIT_HZ, "Hz: the line rate");
STATIC_ASSERT(OSD_PG_RANGE_REFRESH == POLICY_UNIT_MHZ, "mHz: the frame rate");
STATIC_ASSERT(OSD_PG_RANGE_SIZE == POLICY_UNIT_PX, "pixels: the size");
STATIC_ASSERT(POLICY_UNIT_LINES > OSD_PG_RANGE_SIZE, "lines: the size too");

/*
 * a link too slow for the stream (a pixel clock, kHz) is the DP receiver's refusal alone: the card
 * has no label for a clock
 */
#if SILMA_DP
#define RANGE_CLOCK 1u
#else
#define RANGE_CLOCK 0u
#endif

/*
 * part two of the refused card (design:refusal-card): its range row's label (OSD_PG_RANGE_*) in
 * bright, the lowest value the image takes in v.lk, the highest in v.mhz (the card has no row of
 * those three). Pixels and lines as they are, a rate in hundredths of kHz or Hz, rounded half up
 * like the measured refresh
 */
static void range_ends(void)
{
	const struct mode_decision XDATA *d = svc_disp_refusal();

	osd_lv.bright = d->unit;
	if (d->unit > OSD_PG_RANGE_SIZE)
		osd_lv.bright = OSD_PG_RANGE_SIZE;
	if (d->reason == POLICY_REASON_HT_COUNTER || d->reason == POLICY_REASON_VS_COUNTER)
		osd_lv.bright = OSD_PG_RANGE_TOTAL;
	/* the value can lie inside the range: the timing does not fit, no range to name */
	if (d->reason == POLICY_REASON_BAND || (RANGE_CLOCK && d->unit == POLICY_UNIT_KHZ))
		osd_lv.bright = OSD_PG_RANGE_TIMING;
	osd_lv.v.lk = (uint16_t)d->lim_lo;
	osd_lv.v.mhz = (uint16_t)d->lim_hi;
	if (osd_lv.bright > OSD_PG_RANGE_REFRESH)
		return;
	osd_lv.v.lk = (uint16_t)((d->lim_lo + OSD_RANGE_HALF) / INFO_X10);
	osd_lv.v.mhz = (uint16_t)((d->lim_hi + OSD_RANGE_HALF) / INFO_X10);
}

/* part two: line frequency and pixel clock */
static void info_rates(void)
{
	if (osd_lv.page == OSD_PG_PAGE_REFUSED) {
		range_ends();
		return;
	}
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

/*
 * the source sends fields: svc_in.t holds the lines of one, the rows show the picture's and mark
 * the number [spec/osd/info_fields.tsv resolution, scan]
 */
static uint8_t interlaced(void)
{
	/* if / return, not a logical return (SDCC: a bit variable of its own, all 128 are taken) */
	if (!osd_lv.v.known || svc_in.field == SVC_FIELD_NONE)
		return 0u;
	return 1u;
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
		if (interlaced())
			return svc_in.t.v_active * SVC_FIELDS_OF_PICTURE;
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
	osd_lv.kn = OSD_KN_YES; /* the "About" rows: known without an input */
	if (src != OSD_SRC_BRIGHT)
		return fact_value(src);
	return osd_lv.bright;
}

/*
 * the digits at the row's end (osd_lv.rs cells) without their leading blanks: the value is
 * right-aligned as a whole
 */
static void run_trim(void)
{
	uint8_t k;

	while (osd_lv.rs > 1u && osd_lv.out.codes[osd_lv.out.n] == INFO_DIGIT_BLANK) {
		for (k = 1u; k < osd_lv.rs; k++)
			osd_lv.out.codes[osd_lv.out.n + k - 1u] =
				osd_lv.out.codes[osd_lv.out.n + k];
		osd_lv.rs--;
	}
	osd_lv.out.n = (uint8_t)(osd_lv.out.n + osd_lv.rs);
}

/* the osd_lv.rs cells of the text strip whose first code is osd_lv.rsrc, at the row's end */
static void strip_put(void)
{
	for (; osd_lv.rs != 0u; osd_lv.rs--)
		osd_lv.out.codes[osd_lv.out.n++] = osd_lv.rsrc++;
}

/*
 * the cells of live run @i (osd_live) after the row's codes so far; the run's fields are copied to
 * osd_lv first so no value lives across the calls (the image's internal RAM is full, DSEG)
 */
static void run_fill(uint8_t i)
{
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
	run_trim();
	if (osd_lv.rsrc & OSD_SRC_DOT)
		osd_lv.out.codes[osd_lv.out.n - 1u] += OSD_PG_DIGIT_DOT;
	if (osd_lv.rsrc == OSD_SRC_V_ACTIVE && interlaced())
		osd_lv.out.codes[osd_lv.out.n - 1u] += OSD_PG_DIGIT_MARK;
	osd_lv.rs = osd_live[i].nstrip;
	osd_lv.rsrc = osd_live[i].strip;
	strip_put();
}

/*
 * the composed row right-aligned in its span of osd_lv.rs cells (osd_lv.out.n codes so far): blanks
 * on the left [tools/osd_design.py span_keys, USER Amendment 13 "30.00 Hz" as one word]. No
 * row is longer than its span: tools/gen_osd_page.py live_fit fails the build when the widest
 * runs and strips of a row do not fit.
 */
static void row_align(void)
{
	uint8_t k;

	osd_lv.rs = (uint8_t)(osd_lv.rs - osd_lv.out.n);
	for (k = osd_lv.out.n; k > 0u; k--)
		osd_lv.out.codes[k - 1u + osd_lv.rs] = osd_lv.out.codes[k - 1u];
	for (k = 0u; k < osd_lv.rs; k++)
		osd_lv.out.codes[k] = INFO_DIGIT_BLANK;
	osd_lv.out.n = (uint8_t)(osd_lv.out.n + osd_lv.rs);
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
 * value of the Signal page's VRR row: On while the source varies its refresh rate, else Off; a dash
 * with no measured timing [spec/osd/info_fields.tsv vrr]
 */
static uint8_t vrr_value(void)
{
	if (!osd_lv.v.known)
		return OSD_PG_VRR_DASH;
	if (svc_hdmi_varies() != 0u)
		return OSD_PG_VRR_ON;
	return OSD_PG_VRR_OFF;
}

/* value of the Signal page's Scan row [spec/osd/info_fields.tsv scan] */
static uint8_t scan_value(void)
{
	if (!osd_lv.v.known)
		return OSD_PG_SCAN_DASH;
	if (interlaced())
		return OSD_PG_SCAN_INTERLACED;
	return OSD_PG_SCAN_PROGRESSIVE;
}

/*
 * the choice rows of the live page, after its digit rows: the polarity row (Signal page), the
 * panel id row ("About") or the card's delay row (signal card); NULL once composed. In a
 * DP build the Signal page has a second one, the input row after the polarity row, in the
 * images with the row VRR that row; its last one is the row Scan.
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
		if (OSD_ROW_HAS(OSD_PG_ROW_DETAILS_VRR) && osd_lv.cd == OSD_CD_PAGE &&
		    osd_lv.page == OSD_PG_PAGE_DETAILS) {
			osd_lv.cd = OSD_CD_INPUT;
			osd_lv.out.row = OSD_PG_ROW_DETAILS_VRR;
			osd_lv.out.codes[0] = vrr_value();
			return &osd_lv.out;
		}
		if (osd_lv.cd != OSD_CD_SCAN && osd_lv.page == OSD_PG_PAGE_DETAILS) {
			osd_lv.cd = OSD_CD_SCAN;
			osd_lv.out.row = OSD_PG_ROW_DETAILS_SCAN;
			osd_lv.out.codes[0] = scan_value();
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
		 * the panel id row: what the panel service found (spec/edp/panel_id.md); "not read
		 * yet" also for a panel that gives nothing to compare
		 * [spec/osd/info_fields.tsv panel_check]
		 */
		osd_lv.out.row = OSD_PG_ROW_SYSTEM_PANEL_ID;
		osd_lv.out.codes[0] = svc_panel_facts()->check;
	} else {
		/* the card's delay row: cells follow the setting (digits: run_fill) */
		osd_lv.out.row = OSD_PG_ROW_SIGNAL_SCALER_DELAY;
		osd_lv.out.codes[0] = osd_lv.card_dly ? OSD_PG_ROW_ON : OSD_PG_ROW_OFF;
	}
	return &osd_lv.out;
}

/* one end of the range (osd_lv.val) at the row's end; 0 = "0", a rate is never that low */
static void range_end(void)
{
	osd_lv.rs = OSD_RANGE_CELLS;
	(void)info_digits(osd_lv.val, OSD_RANGE_CELLS, 0u, &osd_lv.out.codes[osd_lv.out.n]);
	run_trim();
	if (osd_lv.rs > OSD_PG_SLOTS_REFUSED_ACCEPTS_1 && osd_lv.bright <= OSD_PG_RANGE_REFRESH)
		osd_lv.out.codes[osd_lv.out.n - OSD_PG_SLOTS_REFUSED_ACCEPTS_1 - 1u] +=
			OSD_PG_DIGIT_DOT;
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
 * the range row of the refused card (design:refusal-card), after the measured size and refresh: the
 * lowest and highest value the image takes ("23.00 - 75.00 Hz"; no upper limit: only the unit after
 * the "-"), or one dash with no range to name; then the row's label by what was refused; then NULL
 */
static const struct osd_live_row XDATA *refused_row(void)
{
	if (osd_lv.cd == OSD_CD_LABEL)
		return NULL;
	osd_lv.out.row = OSD_PG_ROW_REFUSED_ACCEPTS;
	if (osd_lv.cd == OSD_CD_RANGE) {
		osd_lv.cd = OSD_CD_LABEL;
		osd_lv.out.choice = 1u;
		osd_lv.out.codes[0] = (uint8_t)osd_lv.bright;
		return &osd_lv.out;
	}
	osd_lv.cd = OSD_CD_RANGE;
	osd_lv.out.choice = 0u;
	osd_lv.out.n = 0u;
	osd_lv.out.blk = OSD_LIVE_HFREQ;
	if (osd_lv.bright == OSD_PG_RANGE_TIMING) {
		osd_lv.out.codes[osd_lv.out.n++] = INFO_DIGIT_DASH;
	} else {
		osd_lv.val = osd_lv.v.lk;
		range_end();
		osd_lv.rs = OSD_PG_NSTRIP_REFUSED_ACCEPTS_1;
		osd_lv.rsrc = OSD_PG_STRIP_REFUSED_ACCEPTS_1;
		strip_put();
		osd_lv.val = osd_lv.v.mhz;
		if (osd_lv.val != 0u)
			range_end();
		/* the unit: kHz or Hz; pixels and lines have none */
		osd_lv.rs = OSD_PG_NSTRIP_REFUSED_ACCEPTS_3;
		osd_lv.rsrc = OSD_PG_STRIP_REFUSED_ACCEPTS_3;
		if (osd_lv.bright == OSD_PG_RANGE_REFRESH) {
			osd_lv.rs = OSD_PG_NSTRIP_REFUSED_ACCEPTS_4;
			osd_lv.rsrc = OSD_PG_STRIP_REFUSED_ACCEPTS_4;
		}
		if (osd_lv.bright <= OSD_PG_RANGE_REFRESH)
			strip_put();
	}
	osd_lv.rs = OSD_PG_SPAN_REFUSED_ACCEPTS;
	row_align();
	last_diff();
	return &osd_lv.out;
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
		return osd_lv.page == OSD_PG_PAGE_REFUSED ? refused_row() : choice_row();
	osd_lv.out.choice = 0u;
	osd_lv.out.n = 0u;
	osd_lv.out.row = osd_live[osd_lv.li].row;
	osd_lv.out.blk = osd_live[osd_lv.li].blk;
	do {
		run_fill(osd_lv.li);
		osd_lv.li++;
	} while (osd_lv.li < OSD_LIVE_RUNS && osd_live[osd_lv.li].page == osd_lv.page &&
		 osd_live[osd_lv.li].row == osd_live[osd_lv.li - 1u].row);
	osd_lv.rs = osd_live[osd_lv.li - 1u].span;
	row_align();
	last_diff();
	return &osd_lv.out;
}

void svc_osd_live_reset(void) BANKED
{
	uint8_t i;

	live_clear();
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
