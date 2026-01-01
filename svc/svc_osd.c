// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * OSD service (spec/osd/): the owner of ip/osd, it decides when. build() puts the block into its
 * off state before the first page. The first EV_OSD_SHOW plays the generated page program of
 * the orientation (palette, corner profiles, rows, map and font, window; L6 steps of one pass
 * each), places it, sets the blend of the panel-colour windows, starts the engine and shows the
 * page after OSD_ENGINE_WAIT_MS; later shows and hides only switch the overlay mix. Only the DEBUG
 * command C5 09 posts EV_OSD_SHOW; svc_disp posts EV_OSD_SIGNAL on a new lock or mode change, and
 * the signal card shows when the setting "Notifications" is On (OSD_CARD_DEFAULT at boot,
 * spec/osd/driver.tsv card_default_release / card_default_debug). Code bank 1 (BANK1_SRCS), main
 * context.
 */
#include <stddef.h> /* NULL */

#include "ip/osd/osd.h"
#include "ip/osd/osd_line.h"
#include "ip/osd/osd_tables.h"
#include "ip/osd/osd_tiles.h"
#include "ip/scaler/scaler.h"
#include "kernel/k.h"
#include "lib/info_calc.h"
#include "lib/key_timing.h"
#include "lib/records.h"
#include "lib/settings_values.h" /* SV_* ids only: the store is svc_set (bank 6) */
#include "svc/svc.h"
#include "svc/svc_osd_live.h"
#include "svc/svc_start.h"

/* the info pages' live values are written again every OSD_INFO_REFRESH_MS while one is shown */
#define OSD_INFO_REFRESH_MS 500u /* ~2 Hz, USER Amendment 10 */
/* the signal card stays this long after a new lock or mode */
#define OSD_CARD_HIDE_MS 3000u /* ~3 s, USER Amendment 10 */
/*
 * a card that stays (no signal, refused) looks this often whether it still tells the truth, and
 * comes again this long after a menu or another card went from over the black
 */
#define OSD_CARD_LOOK_MS OSD_INFO_REFRESH_MS

/* osd_svc.cards */
#define OSD_CARD_ON      1u /* setting "Notifications": OSD_CARD_DEFAULT at the start */
#define OSD_CARD_DLY     2u /* setting "Notifications" On + delay: the card's delay row */
#define OSD_CARD_NOSIG   4u /* no picture: the no signal card belongs on the screen */
#define OSD_CARD_REFUSED 8u /* a refused mode: the refused card does */
#define OSD_CARD_STAYS   (OSD_CARD_NOSIG | OSD_CARD_REFUSED)

enum osd_phase {
	OSD_PH_COLD, /* SRAM not written yet */
	OSD_PH_FONT, /* page written, font upload in steps */
	OSD_PH_WAIT, /* loaded: OSD_ENGINE_WAIT_MS after the engine's start, a tick when it ran */
	/*
	 * 90 / 270: a font library turn runs, read every OSD_FONT_TURN_POLL_MS, or waits for the
	 * frame edge after the engine's start (OSD_TB_EDGE, OSD_TB_BUILT)
	 */
	OSD_PH_TURN,
	OSD_PH_READY, /* built: shown or hidden by the overlay mix only */
	OSD_PH_EDIT,  /* built, a value-edit state change plays in steps */
};

/*
 * the live refresh pass of a shown live page (READY), one part per EV_OSD_STEP so every handler
 * call stays under page_step_us of spec/osd/driver.tsv (L6): the input values, then one live row
 * per step, then the choice rows
 */
enum osd_live_part {
	OSD_LP_IDLE,   /* no pass running */
	OSD_LP_VALUES, /* svc_osd_live_part(OSD_LV_VALUES) */
	OSD_LP_RATES,  /* OSD_LV_RATES */
	OSD_LP_DELAY,  /* OSD_LV_DELAY */
	OSD_LP_ROWS,   /* the next row of svc_osd_live_row(): digit rows, then the choice row */
};

/* L12: the one state of the service */
static struct {
	uint8_t phase;  /* enum osd_phase */
	bool want;      /* the last request: shown */
	uint8_t orient; /* panel orientation 0..3 = 0, 90, 180, 270 degrees (only the OSD turns) */
	/*
	 * E_OK or the error of the last request (E_ARG: orientation not proven, or a page program
	 * section the player refused, osd_page_err); read from its
	 * XDATA address by the emulator proof of the debug commands, no firmware reader yet
	 */
	uint8_t err;
	uint8_t page;      /* OSD_PG_PAGE_* of the page set (info by default; picture as a demo) */
	uint8_t menu_page; /* the page of svc_osd_page(); the signal card takes page for its time */
	uint8_t blend; /* blend level of the panel-colour windows (svc_osd_blend()), 0 = opaque */
	uint8_t place; /* OSD position preset of the menu pages, OSD_PG_PLACE_DEFAULT */
	bool quick;    /* the quick card is up (svc_osd_quick); in READY TMR_OSD is its auto-hide */
	uint8_t qv;    /* value index of the quick card's range item, OSD_PG_QUICK_MENU at start */
	bool card;     /* the signal card is up; in READY TMR_OSD is its hide time */
	uint8_t cards; /* OSD_CARD_*: the setting "Notifications", and the card that stays */
	uint8_t form;  /* the no signal card's form: choice of its line, OSD_PG_NOSIG_RESET .. */
	uint8_t lp;    /* enum osd_live_part of the running live pass */
	bool compact;  /* a picture item's compact card is up (USER Amendment 15) */
	uint8_t crow;  /* the menu row of that compact card (valid while compact) */
	uint8_t sel;   /* menu row the menu selects (svc_osd_select), OSD_PG_SELECT_NONE = built */
	/* OSD_PH_FONT: the ms the engine takes to start; OSD_PH_TURN: reads of the turn bit */
	uint8_t polls;
	uint8_t again; /* a rebuild came in OSD_PH_TURN: it runs when the turn is over */
	uint8_t tb;    /* enum osd_tb: the turn cycle of a state list at 90 / 270 */
	bool vis;      /* the overlay is on (also during a fade-out) */
	uint8_t fade;  /* enum osd_fade: the running page fade */
	uint8_t fstep; /* its shown step, 0 .. steps - 1; OSD_FADE_STEP_NONE before the first */
	uint8_t fms;   /* DEBUG: step time in ms of the next fades, 0 = OSD_FADE_STEP_MS */
	uint16_t fbeg; /* k_now16() at the fade's start */
	uint16_t ft0;  /* k_now16() at its first write: step s is due at ft0 + s x step time */
	uint16_t fte;  /* k_now16() at the last display enable stop it saw */
	uint16_t rst;  /* k_now16() at the brightness ramp's start or its last step */
	uint16_t fper; /* display frame period in 1/32 ms, from frame_t() at the start; _SEEK */
	/*
	 * fade-through (spec/osd/README.md "Fade-through"): the overlay fades out, the state change
	 * of svc_osd_redraw_edit() plays with the overlay off, the overlay fades in
	 */
	bool xf;      /* a fade-through runs: its fades take the OSD_XFADE_* step times */
	uint8_t xon;  /* the state change waiting for the fade-out (SVC_OSD_EDIT_*), XF_NONE */
	uint8_t xrow; /* its row for osd_page_edit() (with OSD_PG_ROW_COMPACT) */
	uint8_t mv; /* enum osd_move: the cursor move in progress (spec/osd/README.md "Cursor move")
		     */
	uint16_t mt0; /* k_now16() when it began to wait for a display enable stop */
	uint8_t pgx;  /* enum osd_pgx: a page change on a shown page (svc_osd_page) */
	uint8_t cup;  /* enum osd_cup: the card alone is on the screen */
	/*
	 * nonzero: a brightness ramp runs (svc_bl, spec/backlight.md BLD.RAMP) and takes a step at
	 * every display frame edge this service sees; TMR_OSD_FADE runs all that time
	 */
	uint8_t ramp;
	/*
	 * GLIDE_*: a slider's fill end moves to a new value (spec/osd/README.md "Slider glide"), at
	 * every display frame edge this service sees, like the ramp
	 */
	uint8_t glide;
	uint16_t glt; /* k_now16() at its last step, or at its start */
	/* OSD_TAP_*: the pill of a row whose key is down (spec/osd/README.md "Pressed row") */
	uint8_t tap;
	/*
	 * 1 = the page set was thrown away since the last svc_osd_prebuild(): one try per
	 * throw-away, so a build that fails is not tried at every tick
	 */
	uint8_t stale;
	uint8_t ln; /* enum osd_ln: the bottom line of a menu page */
} PDATA osd_svc;

/*
 * the bottom line of a menu page (spec/osd/STYLE.md "Bottom line"): a page comes without it, it
 * comes once the viewer rests on a row, and goes with the cursor
 */
enum osd_ln {
	OSD_LN_OFF,  /* none is asked for */
	OSD_LN_REST, /* TMR_OSD runs: the viewer reads the row */
	OSD_LN_LOAD, /* its tiles are made, one per EV_OSD_STEP (osd_line_step) */
	OSD_LN_COME, /* all there: it shows at the next frame edge */
	OSD_LN_ON,   /* it shows */
};

/*
 * a page change on a shown page (spec/osd/README.md "Page change"), with no fade: the old page goes
 * at a frame edge, its page id kept until then, the new page (menu_page) loads and comes at
 * another edge
 */
enum osd_pgx {
	OSD_PGX_NONE, /* no page change waits */
	OSD_PGX_OUT,  /* the old page waits for its edge: then menu_page builds (page_due) */
	OSD_PGX_IN,   /* the new page builds: it comes whole at a frame edge */
};

/*
 * between two pages with the menu's card the card stays on the screen, empty (osd_page_shut): to
 * the rest of this service the page is hidden then (vis false until the new page may come)
 */
enum osd_cup {
	OSD_CUP_NONE, /* no: the overlay is off, or a whole page shows */
	OSD_CUP_KEEP, /* the card is up and the next rebuild() leaves it there */
	OSD_CUP_UP,   /* the card is up, the new page loads or waits for its values */
	OSD_CUP_SET,  /* the new page is whole: the next frame edge brings it */
};

/*
 * a cursor move on a built page (svc_osd_select in READY): made ready in two steps without an OSD
 * write, written in one go right after a display enable stop
 */
enum osd_move {
	OSD_MV_NONE,  /* no move */
	OSD_MV_LISTS, /* rows made (osd_page_select_prep): the lists are read in the next step */
	OSD_MV_EDGE,  /* all read: written after the next display enable stop (EV_OSD_FADE) */
};

/*
 * a state change list at 90 / 270 (value-edit state, compact card; spec/osd/README.md "Rotation"):
 * its tiles go up upright, so it plays with the font library turned back and the page turns again
 * after it, all with the overlay off (a fade-through, or a hidden page)
 */
enum osd_tb {
	OSD_TB_NONE,  /* no turn cycle: 0 / 180, or the library turned as built */
	OSD_TB_BACK,  /* the turn back runs (phase TURN): its end starts the list */
	OSD_TB_LIST,  /* the library is upright: the list plays (phase EDIT) */
	OSD_TB_EDGE,  /* the list played: the turn again waits for a frame edge (turn_wait) */
	OSD_TB_FWD,   /* the turn again runs (phase TURN): its end ends the state change */
	OSD_TB_BUILT, /* a page was built: its turn waits for a frame edge */
};

/* osd_svc.tap */
#define OSD_TAP_DOWN 1u /* the look asked for: pressed */
#define OSD_TAP_DUE  2u /* it is written at the next frame edge */
#define OSD_TAP_LINE 4u /* the bottom line comes or goes there (line_put) */
#define OSD_TAP_LIT  8u /* the bottom line is on the page */
/* a write waits for the next frame edge */
#define OSD_TAP_EDGE (OSD_TAP_DUE | OSD_TAP_LINE)

/*
 * ms from the engine's start to the next step when it ran before: a page or a card shown at the
 * next frame edge was whole
 */
#define OSD_ENGINE_AGAIN_MS 1u

/*
 * the bottom line comes when the viewer rests on a row this long: a walk through the rows never
 * waits for it and shows none (spec/osd/STYLE.md "Bottom line")
 */
#define OSD_LINE_REST_MS  250u
#define OSD_LINE_AGAIN_MS 20u /* a fade, a glide or a move still runs: looked at again */

#define XF_NONE UINT8_MAX /* osd_svc.xon with no state change waiting */
/* osd_svc.xon while the shown page goes to another place (svc_osd_place) */
#define XF_PLACE (XF_NONE - 1u)

/* 90 / 270: the page set turns the font library */
#define TURNED() (osd_svc.orient & OSD_ORIENT_QUARTER)
STATIC_ASSERT((OSD_ORIENT_90 & OSD_ORIENT_QUARTER) && (OSD_ORIENT_270 & OSD_ORIENT_QUARTER) &&
		      !(OSD_ORIENT_0 & OSD_ORIENT_QUARTER) &&
		      !(OSD_ORIENT_180 & OSD_ORIENT_QUARTER),
	      "the quarter bit marks 90 and 270 only");

#define OSD_FADE_STEP_NONE UINT8_MAX /* osd_svc.fstep before the first write */
#define OSD_US_PER_MS      1000u     /* (unit conversion): microseconds in one millisecond */
/* (unit conversion): one second in us, times INFO_X100 (the rates are in 1/100 Hz) */
#define OSD_US_X100_PER_S ((uint32_t)OSD_US_PER_MS * OSD_US_PER_MS * INFO_X100)
/* a handler's hard time limit (docs/design_notes.md), the bound of the edge wait */
#define OSD_HANDLER_MAX_MS 5u
STATIC_ASSERT(OSD_FADE_EDGE_WAIT_MS < OSD_HANDLER_MAX_MS, "the edge wait fits one handler call");
/*
 * the longest busy wait of a cursor move that searches its display enable stop, one ms
 * under the others' (fade_edge_wait_ms): the write of the move follows in the same handler call, so
 * the wait plus select_put_us stays under the handler limit (spec/osd/driver.tsv select_edge_us). A
 * predicted edge comes 1.5 ms after its ms at most, 3.5 ms after the start of its pass, so its wait
 * may be as long as the others'
 */
#define OSD_MOVE_SEEK_WAIT_MS (OSD_FADE_EDGE_WAIT_MS - 1u)
/*
 * (rounding): a predicted edge comes less than this after its ms: the last edge's time is
 * rounded down, the sum of the frames to the nearest ms (1.5 ms together)
 */
#define OSD_EDGE_LATE_MS 2u
STATIC_ASSERT(OSD_FADE_EDGE_WAIT_MS - (OSD_FADE_EDGE_GUARD_MS - 1u) >= OSD_EDGE_LATE_MS,
	      "a wait covers both roundings of its predicted edge");
/*
 * a cursor move that saw no edge for this long is written at once (no display frames, so
 * nobody sees it): six frames at 30 Hz. In fade_seek_max_ms, three of them, the gaps between
 * the waits can hide every edge [N30: 1 of 16 moves was written
 * in the middle of a frame]
 */
#define OSD_MOVE_SEEK_MAX_MS (2u * OSD_FADE_SEEK_MAX_MS)
/*
 * a brightness ramp that saw no edge for this long steps without one (no display frames).
 * The most time one step counts (BL_STEP_MS_MAX of svc_bl.c), and more than two frames at 30 Hz
 * (67 ms): one missed edge is no reason [with 50 ms one step of 114
 * came 6 ms before the next edge]
 */
#define OSD_RAMP_HOLD_MS 75u
/*
 * the unit of the frame period osd_svc.fper and of the next-edge sum of edge_timer:
 * 1/32 ms (ms convert by shifts); the period rounded to it, at most 16 us a frame off (0.8 ms
 * over 50 frames, inside fade_edge_guard_ms and the wait after it)
 */
#define OSD_FADE_T_SHIFT  5u
#define OSD_FADE_T_PER_MS (1u << OSD_FADE_T_SHIFT)
/* bit of osd_svc.fper above every period: the next wait searches, no edge is predicted */
#define OSD_FPER_SEEK 0x8000u
/*
 * the bit below it: the predicted edge that is waited for now is the one after a missed one
 */
#define OSD_FPER_AGAIN 0x4000u
/* (unit conversion): one second in that unit, times INFO_X100 (rates in 1/100 Hz) */
#define OSD_T_X100_PER_S ((uint32_t)OSD_FADE_T_PER_MS * OSD_US_PER_MS * INFO_X100)
/* the lowest rate taken, a period in us that fits 16 bits (15.26 Hz); lower = free run */
#define OSD_FADE_HZ_X100_MIN ((uint16_t)(OSD_US_X100_PER_S / UINT16_MAX + 1u))
/* (rounding): a divisor's half is added before the division, to round to nearest */
#define OSD_ROUND_HALF 2u
/* the free-run period fade_freerun_us in that unit, rounded */
#define OSD_FADE_FREERUN_T                                               \
	((uint16_t)(((uint32_t)OSD_FADE_FREERUN_US * OSD_FADE_T_PER_MS + \
		     OSD_US_PER_MS / OSD_ROUND_HALF) /                   \
		    OSD_US_PER_MS))
STATIC_ASSERT(((uint32_t)(OSD_FADE_PREDICT_MS + OSD_FADE_EDGE_GUARD_MS + 1u) << OSD_FADE_T_SHIFT) +
			      OSD_T_X100_PER_S / OSD_FADE_HZ_X100_MIN <
		      UINT16_MAX,
	      "the next-edge sum fits 16 bits");
STATIC_ASSERT(OSD_FADE_KEEP_MS + OSD_FADE_SEEK_MAX_MS <= OSD_FADE_PREDICT_MS,
	      "a missed look at an edge is tried again before the last one is too old");

/* page fades (USER Amendment 17): the whole OSD, text too, mixes with the video at a ramped level
 */
enum osd_fade {
	OSD_FADE_NONE,
	OSD_FADE_IN,  /* from the video to the page, then the card blend */
	OSD_FADE_OUT, /* from the page to the video, then the overlay off */
};

static const uint8_t CODE fade_in_w[OSD_FADE_IN_STEPS] = OSD_FADE_IN_W;
static const uint8_t CODE fade_out_w[OSD_FADE_OUT_STEPS] = OSD_FADE_OUT_W;

/* the live pages are the last page ids (osd_design.py): live = id >= OSD_PG_PAGE_DETAILS */
STATIC_ASSERT(OSD_PG_PAGE_DETAILS > OSD_PG_PAGE_QUICK, "the live pages are the last pages");
STATIC_ASSERT(OSD_PG_PAGE_SIGNAL > OSD_PG_PAGE_DETAILS, "the live pages are the last pages");
STATIC_ASSERT(OSD_PG_PAGE_SYSTEM > OSD_PG_PAGE_SIGNAL, "the live pages are the last pages");
STATIC_ASSERT(OSD_PG_PAGE_NOSIG > OSD_PG_PAGE_SYSTEM, "the live pages are the last pages");
/* the no signal and refused cards end the page ids: a card = id >= OSD_PG_PAGE_NOSIG (page_place)
 */
STATIC_ASSERT(OSD_PG_PAGE_REFUSED > OSD_PG_PAGE_NOSIG, "a card page");
STATIC_ASSERT(OSD_PG_PAGE_START1 > OSD_PG_PAGE_REFUSED, "the first start's cards are the last");
STATIC_ASSERT(OSD_PG_PAGE_START2 > OSD_PG_PAGE_START1, "the first start's cards are the last");
STATIC_ASSERT(OSD_PG_PAGE_START3 > OSD_PG_PAGE_START2, "the first start's cards are the last");
STATIC_ASSERT(OSD_LP_DELAY - OSD_LP_VALUES == OSD_LV_DELAY, "the value parts in pass order");

/* the panel colour's blend: the setting's level or opaque (spec/osd/style.tsv blend_opacity) */
static void blend(void)
{
	osd_blend(osd_svc.blend, OSD_BLEND_CARD);
}

/* the level a page ends a fade-in at (its blend), and starts a fade-out from */
static uint8_t fade_end_level(void)
{
	return osd_svc.blend;
}

/*
 * the step time of the running fade: OSD_FADE_STEP_MS, the shorter OSD_XFADE_* times of a
 * fade-through, or the DEBUG bench value
 */
static uint8_t fade_step_ms(void)
{
	if (osd_svc.fms != 0u)
		return osd_svc.fms;
	if (!osd_svc.xf && osd_svc.pgx == OSD_PGX_NONE)
		return OSD_FADE_STEP_MS;
	return osd_svc.fade == OSD_FADE_IN ? OSD_XFADE_IN_STEP_MS : OSD_XFADE_OUT_STEP_MS;
}

/* the number of steps of the running fade */
static uint8_t fade_steps(void)
{
	return osd_svc.fade == OSD_FADE_IN ? OSD_FADE_IN_STEPS : OSD_FADE_OUT_STEPS;
}

static void edge_first(void);
static void edge_keep(void);

/* a ramp, a glide, the pressed look or the bottom line waits for frame edges */
static uint8_t edge_wanted(void)
{
	return osd_svc.ramp | osd_svc.glide | (osd_svc.tap & OSD_TAP_EDGE);
}

/* the page @p stands on the menu's card, at the menu's place */
#define MENU_CARD(p) \
	((p) < OSD_PG_PAGE_NOSIG && (p) != OSD_PG_PAGE_QUICK && (p) != OSD_PG_PAGE_SIGNAL)

/* the page change to menu_page keeps the card on the screen */
static uint8_t card_stays(void)
{
	/* no && in the answer: SDCC would take a bit of the internal RAM for it, all in use */
	if (osd_svc.phase != OSD_PH_READY || osd_svc.compact || !MENU_CARD(osd_svc.page) ||
	    !MENU_CARD(osd_svc.menu_page))
		return 0u;
	return 1u;
}

static uint8_t page_place(void);

/* what the built page behind osd_page_shut() needs before osd_page_unshut(), when it is not ready
 */
static void page_ready(void)
{
	if (osd_page_ready(osd_svc.page) != 0u && osd_page_move(page_place()) != E_OK)
		osd_svc.err = E_ARG;
}

/* the built page behind osd_page_shut() whole, at its place */
static void page_whole(void)
{
	if (!osd_page_is_shut())
		return;
	page_ready();
	osd_page_unshut();
}

/* the overlay off, the empty card of a page change with it */
static void overlay_off(void)
{
	osd_visible(false);
	osd_svc.vis = false;
	osd_svc.cup = OSD_CUP_NONE;
}

/*
 * a running fade goes to its end state at once: at the last step's frame edge, and on a key
 * press or request during a fade (USER Amendment 17: no queued animations; that write is not
 * frame-timed). A fade-in ends shown with the card blend (also when no step was shown yet), a
 * fade-out hidden, or with the card alone where a page with the same card follows.
 */
static void fade_end(void)
{
	if (osd_svc.fade == OSD_FADE_NONE)
		return;
	k_timer_stop(TMR_OSD_FADE);
	if (osd_svc.fade == OSD_FADE_OUT) {
		if (osd_svc.pgx == OSD_PGX_OUT && osd_svc.want && card_stays()) {
			osd_page_shut();
			osd_svc.vis = false;
			osd_svc.cup = OSD_CUP_KEEP;
		} else {
			overlay_off();
		}
	} else {
		osd_visible(true);
		osd_svc.cup = OSD_CUP_NONE;
		osd_svc.xf = false; /* a fade-through ends with its fade-in */
		osd_svc.pgx = OSD_PGX_NONE;
	}
	osd_svc.fade = OSD_FADE_NONE;
	blend();
	/*
	 * a fade-through's state change or page change waits for this fade-out: it plays from the
	 * next step
	 */
	if (osd_svc.xon != XF_NONE || osd_svc.pgx == OSD_PGX_OUT)
		k_post(SVC_OSD, EV_OSD_STEP);
	/*
	 * a cursor move, a brightness ramp or a slider glide looks for its edge from now (the fade
	 * had the timer)
	 */
	if (osd_svc.mv == OSD_MV_EDGE)
		osd_svc.mt0 = k_now16();
	if (osd_svc.mv == OSD_MV_EDGE || edge_wanted() != 0u)
		edge_first();
	else
		edge_keep();
}

/*
 * fade_end() for a key press or a request. A page change's two steps are no fades: each waits for
 * one frame edge, so they keep it, and nobody sees a frame of two pages
 */
static void fade_finish(void)
{
	if (osd_svc.pgx != OSD_PGX_OUT && osd_svc.cup == OSD_CUP_NONE)
		fade_end();
}

/*
 * Frame-timed fade (spec/osd/README.md "Fade timing"): the level register takes effect at once,
 * mid-frame too, so a write during the active region shows one frame mixed from two levels
 * [0-2 such frames per fade]. Every fade write is made right after
 * the display enable stop (P00.05 total_stop_irq, the start of the vertical blank). The service
 * looks for the first edge with one bounded busy wait (OSD_FADE_EDGE_WAIT_MS) a pass, then
 * predicts the next edges from the frame period and busy-waits for each from
 * OSD_FADE_EDGE_GUARD_MS before; a missed edge holds the level and the search starts again. Only
 * a waited-for edge gives the phase: a polled event flag is up to a pass old [
 * 2026-12-16: with 1 ms polls a quarter of the fades found no usable edge in time]. The step
 * shown at an edge is the one
 * the time since the first write has reached, so a 30 Hz input shows every other step and a fade
 * keeps its length.
 */

/*
 * the display frame period in 1/32 ms (OSD_FADE_T_SHIFT): the input's (frame sync), else the
 * free-run assumption
 */
static uint16_t frame_t(void)
{
	uint16_t r = info_refresh_x100(svc_in.t.pixel_khz, svc_in.t.h_total, svc_in.t.v_total);

	/* period = 1 s / rate, rounded */
	if (r < OSD_FADE_HZ_X100_MIN)
		return OSD_FADE_FREERUN_T;
	return (uint16_t)((OSD_T_X100_PER_S + r / OSD_ROUND_HALF) / r);
}

/*
 * look for the next display enable stop: one bounded wait after another, from the next tick on
 * (k_timer_start() adds a tick to its ms: 1 left 2 ms between two waits), so that less than 2 ms
 * between them are not watched and the other services and events still get their passes
 */
static void fade_seek(void)
{
	osd_svc.fper |= OSD_FPER_SEEK;
	k_timer_start(TMR_OSD_FADE, 0u);
}

/*
 * a wait saw no edge. A predicted one is most often missed by a ms (other work of the main loop
 * came before its wait), so the next frame's edge is predicted from the same last one: a frame
 * later, where a search took two or three. A second one missed in
 * a row, or no edge in a window of the search: the search
 */
static void edge_missed(void)
{
	if ((osd_svc.fper & (OSD_FPER_SEEK | OSD_FPER_AGAIN)) != 0u) {
		fade_seek();
		return;
	}
	edge_first();
	osd_svc.fper |= OSD_FPER_AGAIN;
}

/* the level of step s of the running fade, whole OSD, written now */
static void fade_level(uint8_t s)
{
	uint8_t end = fade_end_level();
	uint8_t w = osd_svc.fade == OSD_FADE_IN ? fade_in_w[s] :
						  (uint8_t)(OSD_LEVEL_MAX - fade_out_w[s]);

	/* the video weight w of the span above the page's own level */
	osd_blend((uint8_t)(end + (uint8_t)(((uint16_t)(OSD_LEVEL_MAX - end) * w) >> 8)),
		  OSD_BLEND_WHOLE);
}

/*
 * TMR_OSD_FADE for the first display enable stop at least @need ms after the one at osd_svc.fte,
 * set OSD_FADE_EDGE_GUARD_MS before it (a soft timer fires one tick after its ms, kernel/k.h, so
 * the wait begins a tick later, also for an edge just the guard away): whole frames summed in the
 * unit of osd_svc.fper, a 16-bit sum (SDCC keeps the temporaries of 32-bit arithmetic in IRAM,
 * which is full), rounded to the nearest ms; that edge is after now (@need at least the ms since
 * osd_svc.fte)
 */
static void edge_timer(uint16_t need)
{
	uint16_t at = OSD_FADE_T_PER_MS / OSD_ROUND_HALF; /* the frames summed, and the rounding */
	uint16_t ms; /* that sum in whole ms, then the ms from now to its edge */

	osd_svc.fper &= (uint16_t)~(OSD_FPER_SEEK | OSD_FPER_AGAIN);
	do {
		at += osd_svc.fper;
		ms = at >> OSD_FADE_T_SHIFT;
	} while (ms < need);
	ms = (uint16_t)(osd_svc.fte + ms - k_now16());
	k_timer_start(TMR_OSD_FADE, ms > OSD_FADE_EDGE_GUARD_MS ? ms - OSD_FADE_EDGE_GUARD_MS : 0u);
}

/*
 * At a display enable stop (now, osd_svc.fte): the step the fade has reached, or its end state;
 * then the timer for the edge of the next step, OSD_FADE_EDGE_GUARD_MS before it.
 */
static void fade_frame(void)
{
	uint8_t step = fade_step_ms();
	uint8_t s = 0u;
	uint16_t el = 0u;

	if (osd_svc.fstep == OSD_FADE_STEP_NONE)
		osd_svc.ft0 = osd_svc.fte; /* the first write: the fade's time starts here */
	else
		el = (uint16_t)(osd_svc.fte - osd_svc.ft0);
	/* a page change has no fade: its one step is the end state */
	if (el / step >= fade_steps() || osd_svc.pgx != OSD_PGX_NONE ||
	    osd_svc.cup != OSD_CUP_NONE) {
		fade_end();
		return;
	}
	s = (uint8_t)(el / step);
	if (s != osd_svc.fstep) {
		fade_level(s);
		/* a fade-in's first step turns the overlay on, in the same blank */
		if (osd_svc.fade == OSD_FADE_IN && osd_svc.fstep == OSD_FADE_STEP_NONE)
			osd_visible(true);
		osd_svc.fstep = s;
	}
	/* the first edge at or after the next step's time */
	edge_timer((uint16_t)((uint16_t)(s + 1u) * step - el));
}

/*
 * the timer for the first frame edge of a fade, a cursor move, a brightness ramp or a glide that
 * begins now: predicted from the last edge seen when that is less than OSD_FADE_PREDICT_MS old,
 * else the search; osd_svc.fper is set
 */
static void edge_first(void)
{
	uint16_t since = (uint16_t)(k_now16() - osd_svc.fte); /* ms since the last edge seen */

	if (since < OSD_FADE_PREDICT_MS)
		/* an edge just the guard away serves: the timer's tick is a part of it */
		edge_timer((uint16_t)(since + OSD_FADE_EDGE_GUARD_MS));
	else
		fade_seek();
}

/*
 * nothing moves on a shown page: the timer for one frame edge OSD_FADE_KEEP_MS after the last one
 * seen, so that a key after a long rest still has its first edge predicted. An edge missed there
 * is tried again in the next frame, until the last one seen is too old to predict from (no display
 * frames, or another period: then the next key searches)
 */
static void edge_keep(void)
{
	uint16_t since = (uint16_t)(k_now16() - osd_svc.fte);

	if (osd_svc.vis && since < OSD_FADE_PREDICT_MS)
		edge_timer(since < OSD_FADE_KEEP_MS ? OSD_FADE_KEEP_MS :
						      (uint16_t)(since + OSD_FADE_EDGE_GUARD_MS));
}

/*
 * start a fade (osd_svc.fade set): its first write waits for a display enable stop. When the last
 * one seen is less than OSD_FADE_PREDICT_MS old (a fade-through's fade-out before its
 * fade-in: the same display frames, the state change between plays with the overlay off), the
 * fade predicts its first edge from it and waits from OSD_FADE_EDGE_GUARD_MS before it, as for
 * its later steps; a missed edge, or an older one, searches. The search alone missed the edges of a
 * menu page's fade-in for fade_seek_max_ms, which then showed the page without a fade-in
 * [N30: 1 of 84 fade-throughs].
 */
static void fade_begin(void)
{
	osd_svc.fstep = OSD_FADE_STEP_NONE;
	osd_svc.fbeg = k_now16();
	osd_svc.fper = frame_t();
	edge_first();
}

/* the overlay on by a fade-in (it is off) */
static void fade_in(void)
{
	osd_svc.vis = true;
	osd_svc.fade = OSD_FADE_IN;
	fade_begin();
	if (osd_svc.cup != OSD_CUP_NONE)
		fade_seek(); /* first the values (page_waits), then the edge */
}

/*
 * the overlay on: a fade-in when it was off, nothing more when it is on already; during a
 * fade-through the end of its state change fades in (not the half-played state), and while the
 * old page of a page change waits for its edge the new page comes (not the old one again)
 */
static void appear(void)
{
	if (osd_svc.pgx == OSD_PGX_OUT)
		return;
	fade_finish();
	if (osd_svc.vis || osd_svc.xf)
		return;
	fade_in();
}

/* the overlay off by a fade-out; @now: at once, no fade (a rebuild) */
static void vanish(bool now)
{
	if (now)
		fade_end();
	fade_finish();
	if (now || !osd_svc.vis) {
		if (osd_svc.vis || osd_svc.cup != OSD_CUP_NONE)
			overlay_off();
		return;
	}
	osd_svc.fade = OSD_FADE_OUT;
	fade_begin();
}

/* the bottom line comes or goes now: right after a frame edge, or on a hidden page */
static void line_put(void)
{
	osd_svc.tap &= (uint8_t)~(OSD_TAP_LINE | OSD_TAP_LIT);
	if (osd_svc.ln == OSD_LN_COME) {
		osd_svc.ln = OSD_LN_ON;
		osd_svc.tap |= OSD_TAP_LIT;
	}
	osd_line_put(osd_svc.tap & OSD_TAP_LIT);
}

/*
 * the same at the next frame edge. The frame period is that of the page's fade-in: frame_t() takes
 * 2 ms, too long after a tile or a cursor move in the same handler call; an input that changed its
 * rate since costs a missed edge, which searches (ramp_tick)
 */
static void line_edge(void)
{
	if (!osd_svc.vis) {
		line_put();
		return;
	}
	osd_svc.tap |= OSD_TAP_LINE;
	if ((osd_svc.ramp | osd_svc.glide) != 0u || osd_svc.fade != OSD_FADE_NONE ||
	    osd_svc.mv == OSD_MV_EDGE)
		return; /* the timer runs, or its end starts it */
	if (osd_svc.fper == 0u)
		osd_svc.fper = frame_t(); /* no fade yet */
	edge_first();
}

/* the line that was to come does not; one that shows stays */
static void line_stop(void)
{
	if (osd_svc.ln == OSD_LN_OFF || osd_svc.ln == OSD_LN_ON)
		return;
	k_timer_stop(TMR_OSD);
	if (osd_svc.ln == OSD_LN_COME)
		osd_svc.tap &= (uint8_t)~OSD_TAP_LINE;
	osd_svc.ln = OSD_LN_OFF;
}

/*
 * the viewer rests on a row, or on a choice of it, from now: a line with another text goes, the
 * right one comes in OSD_LINE_REST_MS. TMR_OSD is free on the pages that have a line (live_show)
 */
static void line_rest(void)
{
	if (osd_svc.phase != OSD_PH_READY || osd_svc.page >= OSD_PG_PAGE_DETAILS || osd_svc.quick ||
	    osd_svc.card)
		return;
	if (osd_svc.ln == OSD_LN_ON) {
		if (osd_page_line() == OSD_LINE_SAME)
			return;
		osd_svc.ln = OSD_LN_OFF;
		line_edge();
	}
	line_stop();
	if (!osd_svc.want)
		return; /* the next show asks again (live_show) */
	osd_svc.ln = OSD_LN_REST;
	k_timer_start(TMR_OSD, OSD_LINE_REST_MS);
}

/*
 * the cursor went to another row: its text is another one, so it is not asked here, in the handler
 * that waits for the frame edge
 */
static void line_move(void)
{
	if (osd_svc.ln == OSD_LN_ON) {
		osd_svc.ln = OSD_LN_OFF;
		line_edge();
	}
	line_rest();
}

/* EV_TIMER in OSD_LN_REST: the text is made, once nothing else moves on the page */
static void line_begin(void)
{
	uint8_t t;

	if (osd_svc.fade != OSD_FADE_NONE || osd_svc.cup != OSD_CUP_NONE ||
	    osd_svc.pgx != OSD_PGX_NONE || osd_svc.mv != OSD_MV_NONE ||
	    (osd_svc.glide | (osd_svc.tap & OSD_TAP_LINE)) != 0u) {
		k_timer_start(TMR_OSD, OSD_LINE_AGAIN_MS);
		return;
	}
	t = osd_page_line();
	osd_svc.ln = OSD_LN_OFF;
	if (t == OSD_LINE_NEW) {
		osd_svc.ln = OSD_LN_LOAD;
		k_post(SVC_OSD, EV_OSD_STEP);
	} else if (t == OSD_LINE_SAME) {
		osd_svc.ln = OSD_LN_COME;
		line_edge();
	}
}

/* EV_OSD_STEP in OSD_LN_LOAD: a tile [spec/osd/driver.tsv line_step_us] */
static void line_load(void)
{
	if (osd_line_step() == 0u) {
		k_post(SVC_OSD, EV_OSD_STEP);
		return;
	}
	osd_svc.ln = OSD_LN_COME;
	line_edge();
}

/*
 * the cursor move made ready is written (osd_page_select_put); the next step starts a move to a
 * row selected meanwhile, or goes on with a live pass
 */
static void move_put(void)
{
	osd_page_select_put();
	osd_svc.mv = OSD_MV_NONE;
	k_post(SVC_OSD, EV_OSD_STEP);
	line_move();
	if (osd_svc.fade != OSD_FADE_NONE)
		return;
	if (edge_wanted() != 0u)
		edge_first(); /* the ramp or the glide goes on: the move had the timer */
	else
		edge_keep();
}

/*
 * EV_OSD_FADE with no fade running, a cursor move ready (OSD_MV_EDGE): one bounded wait for the
 * display enable stop, then the write in the blank and the lines above the OSD box (spec/osd/
 * README.md "Cursor move"). Hidden: at once; no edge in OSD_MOVE_SEEK_MAX_MS (no display frames):
 * at once.
 */
static void move_tick(void)
{
	if (osd_svc.vis && (uint16_t)(k_now16() - osd_svc.mt0) < OSD_MOVE_SEEK_MAX_MS) {
		if (!scaler_den_stop_wait((osd_svc.fper & OSD_FPER_SEEK) != 0u ?
						  OSD_MOVE_SEEK_WAIT_MS :
						  OSD_FADE_EDGE_WAIT_MS)) {
			edge_missed(); /* no edge in this window: the next one */
			return;
		}
		osd_svc.fte = k_now16();
	}
	move_put();
}

/*
 * a frame edge: the running brightness ramp takes its step in the next pass, not in this handler.
 * Measured in emu2 (osd3 p6b): the edge wait takes 3.9 ms, the new light 2 ms, 5.9 ms together
 * (handler limit 5 ms, kernel/k.h).
 */
static void ramp_frame(void)
{
	if (osd_svc.ramp != 0u)
		k_post(SVC_OSD, EV_OSD_RAMP);
}

/* osd_svc.glide */
#define GLIDE_NONE  0u
#define GLIDE_FIRST 1u /* looks for its first edge: one step there, the time counts from it */
#define GLIDE_RUN   2u

/* the ease steps of @ms, rounded: the glide keeps its length at every frame rate */
#define OSD_GLIDE_STEPS(ms) ((uint8_t)(((ms) + OSD_PG_GLIDE_MS / OSD_ROUND_HALF) / OSD_PG_GLIDE_MS))

/*
 * the slider glide (spec/osd/README.md "Slider glide") right after a display enable stop (@edge),
 * or in a window without one: the fill ends take one step at the first edge, then the steps of the
 * time since the last edge, one at least, all in the vertical blank. Nobody sees a glide while the
 * overlay or the backlight is off, and without display frames it would not move: all the way at
 * once.
 */
static void glide_frame(uint8_t edge)
{
	uint16_t ms = (uint16_t)(k_now16() - osd_svc.glt);
	uint8_t n = OSD_PAGE_BARS_JUMP;

	if (osd_svc.glide == GLIDE_NONE)
		return;
	if (osd_svc.vis && ms < OSD_FADE_SEEK_MAX_MS && svc_panel_bl_lit()) {
		if (edge == 0u)
			return; /* the next window */
		n = OSD_GLIDE_STEPS(ms);
		if (n == 0u || osd_svc.glide == GLIDE_FIRST)
			n = 1u;
	}
	osd_svc.glt += ms;
	osd_svc.glide = osd_page_bars(n) != 0u ? GLIDE_RUN : GLIDE_NONE;
}

/*
 * EV_OSD_FADE with no fade and no cursor move, a brightness ramp or a slider glide running: one
 * bounded wait for the display enable stop, then the glide's step now and the ramp's in the next
 * pass. Their steps follow the time, not the frame count, so both keep their length over a missed
 * edge. A wait that ends before the edge gives no ramp step: the next window has it. Only after
 * OSD_RAMP_HOLD_MS without a step (no display frames) the ramp steps without an edge.
 * The backlight off: no wait (the display side may be powered down), svc_bl_frame() ends the ramp.
 * The timer runs on; with nothing left to write on a shown page the wait keeps the phase of the
 * frames (edge_keep).
 */
static void ramp_tick(void)
{
	uint8_t edge = 0u;

	if (edge_wanted() == 0u && !osd_svc.vis)
		return;
	if (svc_panel_bl_lit() && scaler_den_stop_wait(OSD_FADE_EDGE_WAIT_MS)) {
		osd_svc.fte = k_now16();
		edge = 1u;
	}
	if ((osd_svc.tap & OSD_TAP_DUE) != 0u && edge != 0u) {
		osd_svc.tap &= (uint8_t)~OSD_TAP_DUE;
		osd_page_press(osd_svc.tap & OSD_TAP_DOWN);
	}
	/* not both after one wait, too long: the glide follows the time at the next edge */
	if ((osd_svc.tap & OSD_TAP_LINE) != 0u && (edge != 0u || !svc_panel_bl_lit()))
		line_put();
	else
		glide_frame(edge);
	if (edge_wanted() == 0u)
		edge_keep();
	else if (edge != 0u)
		edge_timer(1u); /* the next frame's edge */
	else
		edge_missed();
	if (edge != 0u || !svc_panel_bl_lit() ||
	    (uint16_t)(k_now16() - osd_svc.rst) >= OSD_RAMP_HOLD_MS)
		ramp_frame();
}

/*
 * EV_OSD_RAMP: a step of the running brightness ramp (after a frame edge, or at a new goal: its
 * steps follow the time, one more is right), or a ramp began. A running fade or cursor move has the
 * timer already (its end starts it for the ramp).
 */
static void ramp_run(void)
{
	osd_svc.rst = k_now16();
	if (osd_svc.ramp != 0u) {
		osd_svc.ramp = svc_bl_frame();
		return;
	}
	osd_svc.ramp = 1u;
	osd_svc.fper = frame_t(); /* also when a cursor move has the timer: ramp_tick() needs it */
	if (osd_svc.fade == OSD_FADE_NONE && osd_svc.mv != OSD_MV_EDGE)
		edge_first();
}

/*
 * a range item took a new value (its number shows it): its fill end glides there from the next
 * frame edge on, or stands there at once while the overlay is off and while it fades in (no key
 * did that: a key press ends a fade; the menu draws the values of a page it just opened). A glide
 * that runs goes on to the new value; a fade, a cursor move or a ramp has the timer already.
 */
static void glide_go(void)
{
	if (!osd_svc.vis || osd_svc.fade == OSD_FADE_IN) {
		(void)osd_page_bars(OSD_PAGE_BARS_JUMP);
		osd_svc.glide = GLIDE_NONE;
		return;
	}
	if (osd_svc.glide != GLIDE_NONE || osd_page_bars(0u) == 0u)
		return;
	osd_svc.glide = GLIDE_FIRST;
	osd_svc.glt = k_now16();
	if (osd_svc.ramp != 0u || osd_svc.fade != OSD_FADE_NONE || osd_svc.mv == OSD_MV_EDGE)
		return;
	osd_svc.fper = frame_t();
	edge_first();
}

/*
 * the new page of a page change comes with its values, its row and its first live pass: 1 = one of
 * them is not written yet, looked at again in the next tick, or all are and the timer runs to the
 * next edge. At most OSD_FADE_SEEK_MAX_MS, then the page comes as it is (fade_tick)
 */
static uint8_t page_waits(void)
{
	if (osd_svc.cup == OSD_CUP_NONE)
		return 0u;
	if (osd_svc.mv == OSD_MV_EDGE)
		move_put(); /* the page is not on the screen: the row needs no edge */
	if (osd_svc.mv != OSD_MV_NONE) {
		fade_seek();
	} else if (osd_svc.cup == OSD_CUP_SET) {
		page_ready(); /* a value came since: again, the edge may be the next one */
		return 0u;
	} else if (osd_svc.lp != OSD_LP_IDLE || svc_menu_draws() != 0u) {
		fade_seek();
	} else {
		page_ready(); /* the long part here: this call waits for no edge */
		osd_svc.cup = OSD_CUP_SET;
		edge_first();
	}
	return 1u;
}

/*
 * no first edge in OSD_FADE_SEEK_MAX_MS, or no end OSD_FADE_SEEK_MAX_MS after the fade's length: no
 * display frames (or another frame period)
 */
static uint8_t fade_late(void)
{
	if (osd_svc.fstep == OSD_FADE_STEP_NONE) {
		if ((uint16_t)(k_now16() - osd_svc.fbeg) >= OSD_FADE_SEEK_MAX_MS)
			return 1u;
	} else if ((uint16_t)(k_now16() - osd_svc.ft0) >=
		   (uint16_t)((uint16_t)fade_steps() * fade_step_ms() + OSD_FADE_SEEK_MAX_MS)) {
		return 1u;
	}
	return 0u;
}

/* EV_OSD_FADE: a bounded busy wait for a frame edge, searched for or predicted */
static void fade_tick(void)
{
	if (osd_svc.fade == OSD_FADE_NONE) {
		/* a step posted before fade_finish() stopped the timer, or a cursor move's edge */
		if (osd_svc.mv == OSD_MV_EDGE)
			move_tick();
		else
			ramp_tick();
		return;
	}
	if (fade_late() != 0u) {
		page_whole();
		fade_end();
		return;
	}
	if (osd_svc.fade == OSD_FADE_IN && page_waits())
		return;
	/* the new page is written in the same handler call (spec/osd/driver.tsv unshut_us) */
	if (!scaler_den_stop_wait(OSD_FADE_EDGE_WAIT_MS)) {
		edge_missed(); /* no edge in this window: the level stays, the next one */
		return;
	}
	osd_svc.fte = k_now16();
	/*
	 * no glide step here: the wait, the level and the bars do not fit one handler call. A
	 * fade-in has none (glide_go), under a fade-out it stands still and ends once hidden
	 */
	if (osd_svc.cup == OSD_CUP_SET)
		page_whole();
	fade_frame();
	ramp_frame();
}

/*
 * the preset of the built page: the quick card and a compact card (USER Amendment 15) keep the
 * quick-card preset
 */
static uint8_t page_place(void)
{
	if (osd_svc.page == OSD_PG_PAGE_START1 || osd_svc.page == OSD_PG_PAGE_START2)
		return OSD_PG_PLACE_CENTRE;
	if (osd_svc.compact || osd_svc.page == OSD_PG_PAGE_QUICK ||
	    osd_svc.page == OSD_PG_PAGE_SIGNAL || osd_svc.page >= OSD_PG_PAGE_NOSIG)
		return OSD_PG_PLACE_QUICK;
	return osd_svc.place;
}

/*
 * the quick card at its value, shown; the auto-hide time starts again (phase READY only); one
 * value change of the card row, under 1.4 ms per handler call (L6) [spec/osd/driver.tsv
 * quick_show_us]
 */
static void quick_show(void)
{
	/* qv is the index on the value grid; the player takes the value in the item's unit */
	uint8_t v = (uint8_t)(OSD_PG_QUICK_FIRST + osd_svc.qv * OSD_PG_QUICK_STEP);

	osd_svc.err = osd_page_value(OSD_PG_QUICK_ROW, v);
	glide_go();
	appear();
	k_timer_start(TMR_OSD, KEY_QUICK_HIDE_MS);
}

/* the quick card goes (a menu request or a hide): its auto-hide timer runs only in READY */
static void quick_end(void)
{
	if (osd_svc.quick && osd_svc.phase == OSD_PH_READY)
		k_timer_stop(TMR_OSD);
	osd_svc.quick = false;
}

/*
 * a card's height follows its last row (USER Amendment 13): the scaler delay with the setting on,
 * the line about the input with one of two inputs chosen; by the row's edit record (window writes
 * and the cells of a line, then the place of that height in osd_page_move() once the list played;
 * no tile upload) [gen_osd_page.py card_short]. 1 when a state change plays (phase EDIT);
 * a live pass goes on after it. No parameters (XDATA), no bool in between (IRAM bits)
 */
static uint8_t card_height(void)
{
	uint8_t row = OSD_PG_ROW_NOSIG_HINT;
	uint8_t err;

	if (osd_svc.page == OSD_PG_PAGE_SIGNAL) {
		row = OSD_PG_ROW_SIGNAL_SCALER_DELAY;
		if ((osd_svc.cards & OSD_CARD_DLY) != 0u)
			err = osd_page_edit(row, false);
		else
			err = osd_page_edit(row, true);
	} else if (osd_svc.form != OSD_PG_NOSIG_AUTO && osd_svc.form != OSD_PG_NOSIG_RESET) {
		err = osd_page_edit(row, false);
	} else {
		err = osd_page_edit(row, true);
	}
	if (err != E_OK) {
		osd_svc.err = E_ARG;
		return 0u;
	}
	osd_svc.phase = OSD_PH_EDIT;
	k_post(SVC_OSD, EV_OSD_STEP);
	return 1u;
}

/*
 * the form of the no signal card (its line's choice): the settings reset, or the name of the input
 * select; with one input of two chosen the card has a last line too, which comes and goes with the
 * card's height (card_height). 1 when the card's height list plays (phase EDIT); on
 * a hidden page its end shows the card (xf), so no frame has the other height
 */
static uint8_t nosig_form(void)
{
	if (osd_page_value(OSD_PG_ROW_NOSIG_HDMI, osd_svc.form) != E_OK)
		osd_svc.err = E_ARG;
	if (!OSD_ROW_HAS(OSD_PG_ROW_NOSIG_HINT))
		return 0u;
	return card_height();
}

/* the no signal card's form with no picture: the input select */
static uint8_t nosig_input(void)
{
	uint8_t sel = svc_input_asked();

	/* cppcheck-suppress knownConditionTrueFalse ; an image with one input asks for no other */
	return sel == SVC_INPUT_AUTO ? OSD_PG_NOSIG_AUTO : (uint8_t)(sel - SVC_INPUT_HDMI);
}

/* the card on the screen is one that stays, not the signal card or the settings reset */
static uint8_t card_long(void)
{
	return osd_svc.page == OSD_PG_PAGE_REFUSED || (osd_svc.page == OSD_PG_PAGE_NOSIG &&
						       osd_svc.form != OSD_PG_NOSIG_RESET) ?
		       1u :
		       0u;
}

/*
 * READY and shown: the live page's timer (refresh, or the card's hide time) and a new live pass;
 * the pass runs in EV_OSD_STEP parts (live_step), the 32-bit divisions of the input values and each
 * row's digit lookups in their own handler calls [spec/osd/driver.tsv live_step_us]
 */
static void live_show(void)
{
	/* no live value; the first start's cards end by svc/svc_start.c, not by the timer */
	if (osd_svc.page < OSD_PG_PAGE_DETAILS || osd_svc.page > OSD_PG_PAGE_REFUSED) {
		line_rest();
		return;
	}
	k_timer_start(TMR_OSD,
		      osd_svc.card && card_long() == 0u ? OSD_CARD_HIDE_MS : OSD_INFO_REFRESH_MS);
	if (osd_svc.page == OSD_PG_PAGE_NOSIG)
		return; /* fixed texts (nosig_form) */
	if (OSD_ROW_HAS(OSD_PG_ROW_REFUSED_HDMI) && osd_svc.page == OSD_PG_PAGE_REFUSED)
		(void)osd_page_value(OSD_PG_ROW_REFUSED_HDMI, svc_input_named());
	svc_osd_live_begin(osd_svc.page, osd_svc.cards & OSD_CARD_DLY,
			   (uint16_t)(OSD_PG_QUICK_FIRST + osd_svc.qv * OSD_PG_QUICK_STEP));
	osd_svc.lp = OSD_LP_VALUES;
	k_post(SVC_OSD, EV_OSD_STEP);
}

/* one part of the running live pass; the next part is posted until the pass ends */
static void live_step(void)
{
	const struct osd_live_row XDATA *r;
	uint8_t err = E_OK;

	if (osd_svc.lp <= OSD_LP_DELAY && osd_svc.lp >= OSD_LP_VALUES) {
		svc_osd_live_part((uint8_t)(osd_svc.lp - OSD_LP_VALUES));
		osd_svc.lp++;
	} else if (osd_svc.lp == OSD_LP_ROWS) {
		/* a row comes back with no codes when its digits did not change */
		r = svc_osd_live_row();
		if (!r) {
			osd_svc.lp = OSD_LP_IDLE;
			return;
		}
		if (r->choice) {
			err = osd_page_value(r->row, r->codes[0]);
			if (err == E_OK && osd_svc.page == OSD_PG_PAGE_SIGNAL &&
			    r->row == OSD_PG_ROW_SIGNAL_SCALER_DELAY && card_height() != 0u)
				return;
		} else if (r->n != 0u) {
			err = osd_page_digits(r->row, r->codes);
		}
		if (err != E_OK)
			osd_svc.err = E_ARG;
	} else {
		return;
	}
	k_post(SVC_OSD, EV_OSD_STEP);
}

/* READY: the wanted page shown, its timer and live pass started */
static void page_show(void)
{
	if (osd_svc.page == OSD_PG_PAGE_NOSIG && nosig_form() != 0u && !osd_svc.vis) {
		live_show();
		osd_svc.xf = true; /* the height list's end shows the card (change_end) */
		return;
	}
	appear();
	live_show();
}

static void rebuild(void);
static void edit_taken(void);
static void page_set(uint8_t p);
static void page_change(void);
static void page_due(void);

/*
 * the menu's row is not the row the page shows (a page with a select table): a page program or a
 * state change list draws the built selection, svc_osd_select() asks for another row. A byte, not a
 * bool: no IRAM bit
 */
static uint8_t move_due(void)
{
	return (uint8_t)(osd_svc.sel != OSD_PG_SELECT_NONE &&
			 osd_page_selected() != OSD_PG_SELECT_NONE &&
			 osd_page_selected() != osd_svc.sel);
}

/*
 * a cursor move to the menu's row (spec/osd/README.md "Cursor move"): its rows made ready now, its
 * lists in the next step (osd_page_select_prep / _lists, no OSD write), the write after a display
 * enable stop (move_tick), or in the step after the lists while the overlay is off. One move at a
 * time: a row selected meanwhile follows when it ends. 1 when a move started. E_ORDER of the
 * player (a value-edit state or compact card, which shows the built row) waits for the state's
 * end; E_ARG (no select record) forgets the row
 */
static uint8_t move_start(void)
{
	uint8_t err;

	/* the old page of a page change's fade-out takes no move: the new page's build does */
	if (osd_svc.mv != OSD_MV_NONE || osd_svc.pgx == OSD_PGX_OUT || !move_due())
		return 0u;
	/* only a refusal is recorded: a move in the background keeps an earlier error */
	err = osd_page_select_prep(osd_svc.sel);
	if (err != E_OK) {
		if (err != E_ORDER) {
			osd_svc.err = err;
			osd_svc.sel = OSD_PG_SELECT_NONE;
		}
		return 0u;
	}
	line_stop(); /* the tile buffer holds the move from now on */
	osd_svc.mv = OSD_MV_LISTS;
	k_post(SVC_OSD, EV_OSD_STEP);
	return 1u;
}

/*
 * EV_OSD_STEP of a cursor move (OSD_MV_LISTS): its lists read, then the write: after a display
 * enable stop while the overlay is on (the fade timer), else in the next step
 */
static void move_lists(void)
{
	uint8_t err = osd_page_select_lists();

	if (err != E_OK) {
		osd_svc.err = err;
		osd_svc.mv = OSD_MV_NONE;
		k_post(SVC_OSD, EV_OSD_STEP); /* a live pass goes on */
		return;
	}
	osd_svc.mv = OSD_MV_EDGE;
	osd_svc.mt0 = k_now16();
	if (!osd_svc.vis) {
		k_post(SVC_OSD, EV_OSD_STEP);
	} else if (osd_svc.fade == OSD_FADE_NONE) {
		/* a running fade has the timer: its end looks for the edge (fade_finish) */
		osd_svc.fper = frame_t();
		edge_first();
	}
}

/*
 * a show while a cursor move is not written yet (the overlay is off): the move ends now, so the
 * fade-in shows the menu's row, not the old one (EV_OSD_SHOW comes before the move's steps)
 */
static void move_finish(void)
{
	if (osd_svc.vis)
		return;
	if (osd_svc.mv == OSD_MV_LISTS) {
		move_lists();
		if (osd_svc.mv == OSD_MV_NONE)
			return;
	}
	if (osd_svc.mv == OSD_MV_EDGE)
		move_put();
}

/*
 * EV_OSD_STEP in READY or WAIT: a cursor move first (the live pass waits for its end, move_put
 * posts the step), then a fade-through's fade-in that waited for the move (change_step), then the
 * live pass (READY)
 */
static void move_step(void)
{
	if (osd_svc.mv == OSD_MV_LISTS) {
		move_lists();
		return;
	}
	if (osd_svc.mv == OSD_MV_EDGE) {
		if (!osd_svc.vis)
			move_put(); /* the overlay is off: no edge to wait for */
		return;
	}
	if (move_start() || osd_svc.phase != OSD_PH_READY)
		return;
	if (osd_svc.xf && !osd_svc.vis && osd_svc.fade == OSD_FADE_NONE) {
		if (osd_svc.want)
			fade_in();
		else
			osd_svc.xf = false;
	}
	if (osd_svc.ln == OSD_LN_LOAD)
		line_load();
	else
		live_step();
}

/*
 * a font library turn, engine on and overlay off: back upright (osd_svc.tb, which the caller set,
 * is OSD_TB_BACK) or to the orientation's direction; the TURN timer reads its end
 */
static void turn_start(void)
{
	osd_font_turn(osd_svc.tb == OSD_TB_BACK ? 1u : 0u);
	osd_svc.polls = 0u;
	osd_svc.again = 0u;
	osd_svc.phase = OSD_PH_TURN;
	k_timer_start(TMR_OSD, OSD_FONT_TURN_POLL_MS);
}

/* reads of the frame flag before the turn starts without one (no display frames) */
#define OSD_TURN_EDGE_POLLS (OSD_FADE_SEEK_MAX_MS / OSD_FONT_TURN_POLL_MS)

/*
 * The engine was stopped and runs again: a font library turn started before the next frame edge
 * leaves glyphs wrong, so the turn waits for the display V sync. osd_svc.tb:
 * OSD_TB_EDGE after a state list, OSD_TB_BUILT after a build
 */
static void turn_wait(void)
{
	(void)scaler_frame_seen(); /* the frames before the engine's start do not count */
	osd_svc.polls = 0u;
	osd_svc.again = 0u;
	osd_svc.phase = OSD_PH_TURN;
	k_timer_start(TMR_OSD, OSD_FONT_TURN_POLL_MS);
}

/* the page program of the orientation; its upload runs in steps (EV_OSD_STEP) */
static void build(void)
{
	osd_svc.compact = false;  /* a new page opens in its list state */
	osd_svc.mv = OSD_MV_NONE; /* osd_page_open() drops a cursor move made ready */
	osd_svc.tb = OSD_TB_NONE; /* a turn cycle cut short by a failed turn ends here */
	osd_svc.tap = 0u;
	osd_svc.ln = OSD_LN_OFF;    /* the cells of its line draw nothing yet */
	osd_svc.glide = GLIDE_NONE; /* the new page opens with its fill ends at their values */
	svc_osd_live_reset();
	osd_svc.lp = OSD_LP_IDLE;
	osd_svc.polls = OSD_ENGINE_AGAIN_MS;
	if (!osd_engine_runs()) {
		osd_setup(); /* else the page before did it */
		osd_svc.polls = OSD_ENGINE_WAIT_MS;
	}
	if (osd_svc.cup == OSD_CUP_NONE) {
		osd_engine(false); /* as for a state change: change_step() */
		osd_page_unhide(); /* no card on the screen: this page writes its own */
	}
	osd_svc.err = osd_page_open(osd_svc.page, osd_svc.orient);
	if (osd_svc.err != E_OK)
		return;
	osd_svc.phase = OSD_PH_FONT;
	k_post(SVC_OSD, EV_OSD_STEP);
}

/* a section the player refused (corrupt stream): the build or list goes on, the error stays */
static void page_err(void)
{
	uint8_t err = osd_page_err();

	if (err != E_OK)
		osd_svc.err = err;
}

/*
 * a page load: steps for OSD_PG_LOAD_PASS_MS of a handler call. One step a pass spent half the time
 * of a load between the steps: the other services, the poll of the USB-C input
 *. What the services before it took of the pass past
 * OSD_PG_LOAD_LATE_MS comes off that time: no step but the first begins after the sum of the two
 */
static void font_step(void)
{
	uint8_t t0 = k_pass_from(OSD_PG_LOAD_LATE_MS);

	if (osd_svc.phase != OSD_PH_FONT)
		return;
	while (!osd_page_step()) {
		if ((uint8_t)((uint8_t)k_now16() - t0) >= OSD_PG_LOAD_PASS_MS) {
			k_post(SVC_OSD, EV_OSD_STEP);
			return;
		}
	}
	page_err();
	osd_page_place();
	if (osd_page_move(page_place()) != E_OK)
		osd_svc.err = E_ARG;
	blend();
	osd_svc.phase = OSD_PH_WAIT;
	k_timer_start(TMR_OSD, osd_svc.polls);
	osd_engine(true);
	/* the menu's row: a cursor move during the engine wait, the overlay still off */
	if (move_due())
		k_post(SVC_OSD, EV_OSD_STEP);
}

/*
 * EV_OSD_PARK: the picture is parked black. At an input gap the armed display watchdog turns the
 * overlay enable off in the chip, without a write of this service (spec/osd/README.md "Input
 * gap"): a page that counts as shown gets it back, over the black and the returned picture. Not
 * before the first step of a fade-in: that step turns it on at its level.
 */
static void overlay_again(void)
{
	if (osd_svc.vis && (osd_svc.fade != OSD_FADE_IN || osd_svc.fstep != OSD_FADE_STEP_NONE))
		osd_visible(true);
}

/*
 * EV_OSD_VALUES: the settings store changed from another side (DDC/CI) or was loaded at boot
 * (spec/settings/README.md SL.SOURCE): the card value and the menu's value slots follow it, the
 * slots with their consumers
 */
static void values_take(void)
{
	svc_osd_bright(svc_set_get(SV_BRIGHTNESS)); /* nearest card step, shown at once */
	/* menu slots, orientation, position, blend, signal card, LED rows (svc/svc_menu.c) */
	svc_menu_values();
}

/* the end of a state change in phase EDIT: READY, the page at its place, the menu's row, the
 * fade-in
 */
static void change_end(void)
{
	osd_svc.phase = OSD_PH_READY;
	/* the card of two heights moves by its own height; the same place otherwise */
	if (osd_page_move(page_place()) != E_OK)
		osd_svc.err = E_ARG;
	/*
	 * the list drew the built selection: the menu's row follows as a cursor move in the next
	 * steps, and a fade-through's fade-in waits for it (move_step); else the new state fades in
	 * now, unless the page was hidden meanwhile
	 */
	if (move_due()) {
		k_post(SVC_OSD, EV_OSD_STEP);
		return;
	}
	line_rest();
	if (osd_svc.xf) {
		if (osd_svc.want)
			fade_in();
		else
			osd_svc.xf = false;
	}
	if (osd_svc.lp != OSD_LP_IDLE)
		k_post(SVC_OSD, EV_OSD_STEP); /* the live pass goes on */
}

/*
 * EV_OSD_STEP in phase EDIT: the state change of svc_osd_redraw_edit() (or the signal card's
 * height), bounded steps like the upload (L6). A fade-through starts its list once the fade-out
 * ended (fade_finish posts the step) and fades in at the list's end.
 */
static void change_step(void)
{
	if (osd_svc.xon != XF_NONE) {
		if (osd_svc.fade != OSD_FADE_NONE)
			return; /* the fade-out runs: its end posts the step */
		if (osd_svc.xon == XF_PLACE) {
			/* the position registers only; the end below moves the page */
			osd_svc.xon = XF_NONE;
			change_end();
			return;
		}
		/* the other state's cells of the line are elsewhere: off here, nobody sees it */
		osd_svc.ln = OSD_LN_OFF;
		if ((osd_svc.tap & OSD_TAP_LIT) != 0u)
			line_put();
		if (TURNED() && osd_svc.tb == OSD_TB_NONE) {
			osd_svc.tb = OSD_TB_BACK;
			turn_start();
			return;
		}
		/*
		 * the overlay is off, but a running engine still reads the rows, and a byte written
		 * to the glyph memory meanwhile can be lost (spec/osd/README.md "Lost writes")
		 */
		osd_engine(false);
		osd_svc.err = osd_page_edit(osd_svc.xrow, osd_svc.xon != SVC_OSD_EDIT_OFF);
		if (osd_svc.err == E_OK) {
			edit_taken();
			return;
		}
		/* refused after the fade-out (a list that does not read): READY, the page fades in
		 */
		osd_svc.xon = XF_NONE;
		k_post(SVC_OSD, EV_OSD_STEP);
		return;
	}
	if (!osd_page_step()) {
		k_post(SVC_OSD, EV_OSD_STEP);
		return;
	}
	osd_engine(true);
	page_err();
	/* the list played upright: the page turns again; its end comes back here (no more step) */
	if (osd_svc.tb == OSD_TB_LIST) {
		osd_orientation(osd_svc.orient);
		osd_svc.tb = OSD_TB_EDGE;
		turn_wait();
		return;
	}
	change_end();
}

/* the card @p takes the screen: another card or the quick card goes, a hidden page too */
static void card_put(uint8_t p)
{
	quick_end();
	osd_svc.card = true;
	osd_svc.want = true;
	osd_svc.pgx = OSD_PGX_NONE; /* a page change ended by a hide: the card's page */
	if (osd_svc.page != p)
		page_set(p);
	if (osd_svc.phase == OSD_PH_COLD)
		build();
	else if (osd_svc.phase == OSD_PH_READY)
		page_show();
}

/* nothing is wanted on the screen: the card that stays comes again a while from now */
static void stay_again(void)
{
	if ((osd_svc.cards & OSD_CARD_STAYS) != 0u && !osd_svc.want)
		k_timer_start(TMR_OSD, OSD_CARD_LOOK_MS);
}

/* the shown card goes */
static void card_end(void)
{
	osd_svc.card = false;
	osd_svc.want = false;
	vanish(false);
	stay_again();
}

/*
 * the card that stays still tells the truth: no picture on a lit panel. Else it is over (a picture
 * may come back without EV_OSD_SIGNAL, and on a dark panel the display clock waits for the OSD:
 * svc_osd_at_rest)
 */
static uint8_t stay_true(void)
{
	if (svc_disp_shown() || !svc_panel_bl_lit())
		osd_svc.cards &= (uint8_t)~OSD_CARD_STAYS;
	return osd_svc.cards & OSD_CARD_STAYS;
}

/**
 * card_event() - the cards at the quick card place, never over a shown menu page, each in place of
 * the other; menu_page stays for the next EV_OSD_SHOW
 * @ev: EV_OSD_SIGNAL: a new lock / mode change (svc_disp, not its glitch or tune re-shows), the
 *      signal card, only with the setting On, for OSD_CARD_HIDE_MS.
 *      EV_OSD_NOSIG: the no signal card (svc_hdmi, spec/power/power.md P2a), only with the setting
 *      On and not with the backlight off (nobody sees it: no source at boot).
 *      EV_OSD_RESET (svc_set_reset()): the no signal card in its settings reset form, not with the
 *      backlight off, whatever the setting, for OSD_CARD_HIDE_MS: it answers a key hold or the menu
 *      row (spec/keys/README.md "Settings reset at power-on").
 *      EV_OSD_KEYWAKE (svc_hdmi, spec/power/power.md KW4): the no signal card whatever the setting,
 *      it answers the press that woke the panel.
 *      EV_OSD_UNSUPP (svc_disp, a new lock or mode change the mode policy refused): the refused
 *      card with the setting On; it is posted once the backlight is on (design:refusal-card).
 *
 * The no signal and the refused card stay until a picture or a dark panel, and come again after a
 * menu or another card over them (stay_again).
 *
 * Context: main.
 */
static void card_event(uint8_t ev)
{
	uint8_t p = OSD_PG_PAGE_NOSIG;

	if (ev != EV_OSD_RESET)
		osd_svc.cards &= (uint8_t)~OSD_CARD_STAYS;
	else
		svc_start_arm(SVC_START_ARM); /* the first start's cards come after this one */
	if (ev == EV_OSD_SIGNAL && svc_start_due() != 0u)
		return; /* they come in place of the signal card */
	if (ev != EV_OSD_SIGNAL && !svc_panel_bl_lit())
		return;
	if ((osd_svc.cards & OSD_CARD_ON) == 0u && ev != EV_OSD_RESET && ev != EV_OSD_KEYWAKE) {
		if (ev == EV_OSD_SIGNAL && osd_svc.card && osd_svc.page <= OSD_PG_PAGE_REFUSED)
			card_end(); /* a picture, and its own card is off: the old one goes */
		return;
	}
	osd_svc.form = nosig_input();
	if (ev == EV_OSD_SIGNAL) {
		p = OSD_PG_PAGE_SIGNAL;
	} else if (ev == EV_OSD_UNSUPP) {
		p = OSD_PG_PAGE_REFUSED;
		osd_svc.cards |= OSD_CARD_REFUSED;
	} else if (ev == EV_OSD_RESET) {
		osd_svc.form = OSD_PG_NOSIG_RESET;
	} else {
		osd_svc.cards |= OSD_CARD_NOSIG;
	}
	/* a card of the first start waits for its answer */
	if (osd_svc.card && osd_svc.page > OSD_PG_PAGE_REFUSED)
		return;
	if (!osd_svc.want || osd_svc.card || osd_svc.quick)
		card_put(p);
}

void svc_osd_start(uint8_t p) BANKED
{
	if (p != 0u)
		card_put(p);
	else if (osd_svc.card && osd_svc.page > OSD_PG_PAGE_REFUSED)
		card_end(); /* else the menu or another card has the place */
}

/*
 * An if chain, not a switch: SDCC's short-jump switch table is an indirect jump the bank 1 gate
 * (tools/gates/gate_xbank.py X4) does not take.
 */
void svc_osd_run(uint8_t ev) BANKED
{
	/* the card of a page change went off before the new page came: whole, nobody sees it */
	if (osd_svc.phase == OSD_PH_READY && osd_svc.cup == OSD_CUP_NONE &&
	    osd_svc.mv == OSD_MV_NONE)
		page_whole();
	if (ev == EV_START) {
		/*
		 * No register write here: EV_START runs before display_power's group-A ready check
		 * (emu2 E1a.3 "no group-A access before the ready check"), and its group soft reset
		 * puts every OSD register back to reset (engine and overlay off) anyway; build()
		 * runs the "Off" set (osd_setup) before the first page (spec/osd/driver.tsv
		 * boot_nonreset_writes).
		 */
		osd_svc.phase = OSD_PH_COLD;
		osd_svc.want = false;
		osd_svc.orient = OSD_ORIENT_DEFAULT;
		osd_svc.page = OSD_PG_PAGE_MENU;
		osd_svc.menu_page = OSD_PG_PAGE_MENU;
		osd_svc.err = E_OK;
		osd_svc.blend = OSD_BLEND_LEVEL;
		osd_svc.place = OSD_PG_PLACE_DEFAULT;
		osd_svc.quick = false;
		osd_svc.qv = OSD_PG_QUICK_MENU;
		osd_svc.sel = OSD_PG_SELECT_NONE;
		(void)osd_page_choice(OSD_PG_LOAD_BUILT); /* the menu names another one */
		osd_svc.card = false;
		osd_svc.cards = OSD_CARD_DEFAULT != 0u ? OSD_CARD_ON : 0u;
		osd_svc.lp = OSD_LP_IDLE;
		osd_svc.vis = false;
		osd_svc.fade = OSD_FADE_NONE;
		osd_svc.fms = 0u;
		osd_svc.xf = false;
		osd_svc.xon = XF_NONE;
		osd_svc.mv = OSD_MV_NONE;
		osd_svc.pgx = OSD_PGX_NONE;
		osd_svc.cup = OSD_CUP_NONE;
		osd_svc.ramp = 0u;
		osd_svc.glide = GLIDE_NONE;
		osd_svc.tap = 0u;
		osd_svc.ln = OSD_LN_OFF;
		osd_svc.stale = 1u;
	} else if (ev == EV_OSD_FADE) {
		fade_tick();
	} else if (ev == EV_OSD_RAMP) {
		ramp_run();
	} else if (ev == EV_OSD_SHOW) {
		quick_end();
		osd_svc.card = false;
		osd_svc.want = true;
		/* a card or svc_osd_prebuild() left its page built: the menu page again */
		if (osd_svc.page != osd_svc.menu_page && osd_svc.pgx != OSD_PGX_OUT)
			page_change();
		if (osd_svc.phase == OSD_PH_COLD) {
			build();
		} else if (osd_svc.phase == OSD_PH_READY || osd_svc.phase == OSD_PH_EDIT) {
			move_finish();
			appear();
			if (osd_svc.phase == OSD_PH_READY)
				live_show();
		}
	} else if (ev == EV_OSD_SIGNAL || ev == EV_OSD_NOSIG || ev == EV_OSD_RESET ||
		   ev == EV_OSD_KEYWAKE || ev == EV_OSD_UNSUPP) {
		card_event(ev);
	} else if (ev == EV_OSD_PARK) {
		overlay_again();
	} else if (ev == EV_OSD_VALUES) {
		values_take();
	} else if (ev == EV_OSD_HIDE) {
		quick_end();
		line_stop();
		if (osd_svc.phase == OSD_PH_READY &&
		    (osd_svc.page >= OSD_PG_PAGE_DETAILS || osd_svc.card))
			k_timer_stop(TMR_OSD);
		osd_svc.card = false;
		osd_svc.want = false;
		osd_svc.lp = OSD_LP_IDLE; /* a running live pass ends with the page hidden */
		/* the next show fades in at the page fade times */
		if (osd_svc.pgx == OSD_PGX_IN)
			osd_svc.pgx = OSD_PGX_NONE;
		if (osd_svc.phase == OSD_PH_READY || osd_svc.phase == OSD_PH_EDIT ||
		    osd_svc.cup != OSD_CUP_NONE)
			vanish(false);
		stay_again();
	} else if (ev == EV_OSD_STEP && osd_svc.pgx == OSD_PGX_OUT &&
		   osd_svc.fade == OSD_FADE_NONE) {
		page_due();
	} else if (ev == EV_OSD_STEP && osd_svc.phase == OSD_PH_EDIT) {
		change_step();
	} else if (ev == EV_OSD_STEP &&
		   (osd_svc.phase == OSD_PH_READY || osd_svc.phase == OSD_PH_WAIT)) {
		move_step();
	} else if (ev == EV_OSD_STEP) {
		font_step();
	} else if (ev == EV_TIMER && osd_svc.phase == OSD_PH_WAIT &&
		   (osd_svc.mv != OSD_MV_NONE || move_start())) {
		/*
		 * the cursor move of the engine wait is not written yet: no font turn (no SRAM
		 * write during it) and no overlay before it ends
		 */
		k_timer_start(TMR_OSD, 1u);
	} else if (ev == EV_TIMER && osd_svc.phase == OSD_PH_WAIT && TURNED()) {
		/*
		 * the tiles went up upright: the font library turn needs the engine, on since the
		 * upload's end; the overlay stays off until it is done
		 * (spec/osd/README.md "Rotation")
		 */
		if (osd_svc.cup == OSD_CUP_NONE) {
			osd_svc.tb = OSD_TB_BUILT; /* build() stopped the engine */
			turn_wait();
		} else {
			osd_svc.tb = OSD_TB_NONE;
			turn_start();
		}
	} else if (ev == EV_TIMER && osd_svc.phase == OSD_PH_TURN && !osd_svc.again &&
		   (osd_svc.tb == OSD_TB_EDGE || osd_svc.tb == OSD_TB_BUILT)) {
		/*
		 * the frame edge after the engine's start: the turn, or one look more; a rebuild
		 * that came meanwhile runs at once (below)
		 */
		if (scaler_frame_seen() || ++osd_svc.polls >= OSD_TURN_EDGE_POLLS) {
			osd_svc.tb = osd_svc.tb == OSD_TB_EDGE ? OSD_TB_FWD : OSD_TB_NONE;
			turn_start();
		} else {
			k_timer_start(TMR_OSD, OSD_FONT_TURN_POLL_MS);
		}
	} else if (ev == EV_TIMER && osd_svc.phase == OSD_PH_TURN && osd_font_turn_busy()) {
		/* one read is enough; after the last the page stays hidden
		 */
		if (++osd_svc.polls < OSD_FONT_TURN_POLLS) {
			k_timer_start(TMR_OSD, OSD_FONT_TURN_POLL_MS);
		} else {
			/*
			 * the library is in an unknown state: the next show builds it again; a
			 * fade-through waiting for the turn ends (its fade-in would never come)
			 */
			osd_svc.err = E_RETRY_LIMIT;
			osd_svc.again = 0u;
			osd_svc.xf = false;
			osd_svc.xon = XF_NONE;
			osd_svc.phase = OSD_PH_COLD;
			vanish(true); /* the empty card of a page change */
		}
	} else if (ev == EV_TIMER && osd_svc.phase == OSD_PH_TURN && osd_svc.again) {
		/*
		 * a rebuild came during the turn: it runs now that the library is free (and ends a
		 * state change waiting for the turn)
		 */
		osd_svc.phase = OSD_PH_READY;
		rebuild();
	} else if (ev == EV_TIMER && osd_svc.phase == OSD_PH_TURN && osd_svc.tb != OSD_TB_NONE) {
		/*
		 * a state list's turn cycle: after the turn back the list plays upright, after the
		 * turn again the state change ends (change_step)
		 */
		osd_svc.tb = osd_svc.tb == OSD_TB_BACK ? OSD_TB_LIST : OSD_TB_NONE;
		osd_svc.phase = OSD_PH_EDIT;
		k_post(SVC_OSD, EV_OSD_STEP);
	} else if (ev == EV_TIMER &&
		   (osd_svc.phase == OSD_PH_WAIT || osd_svc.phase == OSD_PH_TURN)) {
		osd_svc.phase = OSD_PH_READY;
		if (osd_svc.quick && osd_svc.want) {
			quick_show();
		} else {
			if (osd_svc.want) {
				page_show();
			} else {
				vanish(true);
				stay_again();
			}
		}
	} else if (ev == EV_TIMER && osd_svc.phase == OSD_PH_READY && osd_svc.quick) {
		/* the quick card's auto-hide time ran out: hidden, SRAM stays */
		osd_svc.quick = false;
		osd_svc.want = false;
		vanish(false);
		stay_again();
	} else if (ev == EV_TIMER && osd_svc.phase == OSD_PH_READY && osd_svc.card) {
		/* the card's time ran out, or what it says is over: hidden, SRAM stays */
		if (card_long() != 0u && stay_true() != 0u) {
			live_show();
			/* the input select may have changed (DDC/CI) */
			if (osd_svc.page == OSD_PG_PAGE_NOSIG && nosig_input() != osd_svc.form) {
				osd_svc.form = nosig_input();
				(void)nosig_form();
			}
			return;
		}
		card_end();
	} else if (ev == EV_TIMER && !osd_svc.want &&
		   (osd_svc.phase == OSD_PH_READY || osd_svc.phase == OSD_PH_COLD)) {
		/* the time of stay_again(): the card over the black again */
		if (stay_true() != 0u) {
			osd_svc.form = nosig_input();
			card_put((osd_svc.cards & OSD_CARD_REFUSED) != 0u ? OSD_PG_PAGE_REFUSED :
									    OSD_PG_PAGE_NOSIG);
		}
	} else if (ev == EV_TIMER && osd_svc.phase == OSD_PH_READY && osd_svc.ln != OSD_LN_OFF) {
		if (osd_svc.ln == OSD_LN_REST)
			line_begin();
	} else if (ev == EV_TIMER && osd_svc.phase == OSD_PH_READY && osd_svc.want) {
		live_show(); /* the live page's refresh pass */
	}
}

/*
 * one step writes at most OSD_PG_STEP_BYTES - 1 + one zero run (OSD_TILE_ZR_RUN bytes): a program
 * of OSD_PG_LEAST_BYTES or more never ends in its first step (the stale-timer argument of
 * rebuild())
 */
STATIC_ASSERT(OSD_PG_STEP_BYTES + OSD_TILE_ZR_RUN <= OSD_PG_LEAST_BYTES,
	      "every page program takes more than one step");

/* a built page set no longer matches: build it again, now if shown, else at the next show */
static void rebuild(void)
{
	osd_svc.stale = 1u;
	if (osd_svc.phase == OSD_PH_COLD)
		return;
	/*
	 * no SRAM write while the hardware rotates the stored glyphs (the overlay is off then):
	 * the TURN timer runs the rebuild when the turn is over
	 */
	if (osd_svc.phase == OSD_PH_TURN) {
		osd_svc.again = 1u;
		return;
	}
	/*
	 * The old build's engine wait ends here: its timer is stopped, so it posts no event later.
	 * An EV_TIMER it posted before this stop is still pending, but the kernel hands out the
	 * lowest event bit first (kernel/sched.c), so it reaches this service before any
	 * EV_OSD_STEP of the new build, while the phase is COLD or FONT, and is ignored; every
	 * page program takes more than one step (static assert below). A pending
	 * EV_OSD_STEP of the old build is the same event bit as the new build's first step.
	 */
	k_timer_stop(TMR_OSD);
	if (osd_svc.cup == OSD_CUP_KEEP)
		osd_svc.cup = OSD_CUP_UP; /* a page change: the card waits for the new page */
	else
		vanish(true);
	osd_svc.xf = false; /* a fade-through's state change ends with the old build */
	osd_svc.xon = XF_NONE;
	osd_svc.mv = OSD_MV_NONE; /* and a cursor move: the next build selects the row */
	osd_svc.phase = OSD_PH_COLD;
	if (osd_svc.want)
		build();
	else
		stay_again();
}

/* the page set is @p: built again (a page change waiting for its fade-out's end is dropped) */
static void page_set(uint8_t p)
{
	osd_svc.pgx = OSD_PGX_NONE;
	osd_svc.page = p;
	rebuild();
	if (osd_svc.phase == OSD_PH_COLD && osd_svc.cup != OSD_CUP_NONE)
		overlay_off(); /* refused: no page comes to the empty card */
}

/*
 * the page set becomes menu_page (svc_osd_page, a menu page over the signal card). Hidden: built
 * at once, also behind the empty card of a page change that still runs. Shown (spec/osd/README.md
 * "Page change"): the old page goes at the next frame edge, its page id kept until then (the live
 * pass and the player still work on the old program), then the new page builds (page_due).
 */
static void page_change(void)
{
	if (osd_svc.cup != OSD_CUP_NONE && MENU_CARD(osd_svc.menu_page)) {
		/* the page that was to come at the next edge does not */
		k_timer_stop(TMR_OSD_FADE);
		osd_svc.fade = OSD_FADE_NONE;
		osd_svc.vis = false;
		osd_svc.cup = OSD_CUP_KEEP;
	}
	/* a running fade ends first: a fade-in's end would clear the page change (fade_end) */
	fade_finish();
	if (!osd_svc.vis) {
		page_set(osd_svc.menu_page);
		if (osd_svc.cup != OSD_CUP_NONE)
			osd_svc.pgx = OSD_PGX_IN;
		return;
	}
	osd_svc.pgx = OSD_PGX_OUT;
	vanish(false);
}

/*
 * EV_OSD_STEP after a page change's fade-out (also one cut short by a key press or a hide): the
 * new page builds with the overlay off (not at all while hidden: the next show builds it) and
 * fades in at the fade-through step times; a change back to the old page during the fade-out
 * fades the old page in again; the menu's row kept meanwhile (or a move not written yet) moves
 * first with the overlay off, and the fade-in waits for it as after a fade-through's list
 * (move_step). A build refused at its start (phase COLD) leaves no fade-through time for a later
 * show.
 */
static void page_due(void)
{
	if (osd_svc.page != osd_svc.menu_page) {
		page_set(osd_svc.menu_page);
	} else {
		osd_svc.pgx = OSD_PGX_NONE;
		if (osd_svc.mv != OSD_MV_NONE || move_start()) {
			osd_svc.xf = true;
			return;
		}
		if (osd_svc.want) {
			appear();
			if (osd_svc.phase == OSD_PH_READY)
				live_show();
		}
	}
	if (osd_svc.want && osd_svc.phase != OSD_PH_COLD)
		osd_svc.pgx = OSD_PGX_IN;
}

bool svc_osd_at_rest(void) BANKED
{
	if (osd_svc.want || osd_svc.vis || osd_svc.fade != OSD_FADE_NONE)
		return false;
	return osd_svc.phase == OSD_PH_COLD || osd_svc.phase == OSD_PH_READY;
}

#if CHIP_SLEEP_DISPLAY
void svc_osd_lost(void) BANKED
{
	osd_svc.phase = OSD_PH_COLD;
	osd_svc.stale = 1u;
}
#endif

void svc_osd_prebuild(uint8_t p) BANKED
{
	/*
	 * spec/osd/README.md "Menu page ready": nothing shown, wanted or fading, no build or turn
	 * running, no card that comes again, and display frames on a lit panel
	 */
	if (osd_svc.stale == 0u || osd_svc.want || osd_svc.vis ||
	    (osd_svc.cards & OSD_CARD_STAYS) != 0u ||
	    (osd_svc.phase != OSD_PH_COLD && osd_svc.phase != OSD_PH_READY) || !svc_panel_bl_lit())
		return;
	/* a page the caller chose stays built: it opens as fast (the DEBUG commands' pages) */
	if (osd_svc.phase == OSD_PH_COLD || osd_svc.page != osd_svc.menu_page) {
		osd_svc.page = p;
		osd_svc.sel = OSD_PG_SELECT_NONE; /* opens with its built row */
		osd_svc.phase = OSD_PH_COLD;      /* a refused build leaves no page to show */
		build();
	}
	osd_svc.stale = 0u;
}

uint8_t svc_osd_page(uint8_t p) BANKED
{
	fade_finish(); /* a key press during a fade: its end state first (Amendment 17) */
	if (p >= OSD_PG_PAGES) {
		osd_svc.err = E_ARG;
		return E_ARG;
	}
	if (p != OSD_PG_PAGE_QUICK)
		quick_end();
	if (p != OSD_PG_PAGE_SIGNAL)
		osd_svc.card = false;
	osd_svc.menu_page = p;
	/* a new page opens with its built row */
	if (osd_svc.pgx == OSD_PGX_OUT) {
		/* a page change's fade-out ended above: its step builds menu_page (page_due) */
		osd_svc.sel = OSD_PG_SELECT_NONE;
	} else if (p != osd_svc.page) {
		osd_svc.sel = OSD_PG_SELECT_NONE;
		page_change();
	}
	osd_svc.err = E_OK;
	return E_OK;
}

uint8_t svc_osd_redraw_value(uint8_t row, uint8_t value) BANKED
{
	/* the old page of a page change takes no menu value (another page's rows) */
	if (osd_svc.phase != OSD_PH_READY || osd_svc.pgx == OSD_PGX_OUT)
		osd_svc.err = E_ORDER;
	else
		osd_svc.err = osd_page_value(row, value);
	if (osd_svc.err == E_OK) {
		glide_go();
		if (osd_svc.ln != OSD_LN_OFF)
			line_rest(); /* another choice, or the same one again */
	}
	return osd_svc.err;
}

void svc_osd_key(void) BANKED
{
	fade_finish(); /* a key press during a fade: its end state first (Amendment 17) */
}

void svc_osd_press(uint8_t on) BANKED
{
	if (on == (osd_svc.tap & OSD_TAP_DOWN))
		return;
	/* a page that comes or goes has no row to press; its next build clears the look */
	if (osd_svc.phase != OSD_PH_READY || !osd_svc.vis || osd_svc.fade != OSD_FADE_NONE)
		return;
	osd_svc.tap = (uint8_t)(osd_svc.tap & ~OSD_TAP_DOWN) | on | OSD_TAP_DUE;
	if ((osd_svc.ramp | osd_svc.glide) != 0u || osd_svc.mv == OSD_MV_EDGE)
		return; /* the timer runs */
	osd_svc.fper = frame_t();
	edge_first();
}

/*
 * the state change of osd_svc.xrow / xon taken by the player: the compact card's row and mode
 * follow it (only then: a list that did not start leaves them as they were), steps follow
 */
static void edit_taken(void)
{
	osd_svc.compact = osd_svc.xon == SVC_OSD_EDIT_COMPACT;
	osd_svc.crow = osd_svc.xrow & (uint8_t)~OSD_PG_ROW_COMPACT;
	osd_svc.xon = XF_NONE;
	k_post(SVC_OSD, EV_OSD_STEP);
}

uint8_t svc_osd_redraw_edit(uint8_t row, uint8_t on) BANKED
{
	/*
	 * value-edit state of a range item: tile uploads into the hint slots + map words + the
	 * pill window, played in bounded steps (EV_OSD_STEP) while the page stays shown
	 */
	/* the compact bit is the service's choice, never the caller's (a debug argument) */
	if (row & OSD_PG_ROW_COMPACT) {
		osd_svc.err = E_ARG;
		return E_ARG;
	}
	/*
	 * while a compact card is up only its own row may end it: osd_page_edit() takes the OFF of
	 * another row as done (E_OK, nothing played), and the card would stay up unnoticed
	 */
	if (osd_svc.phase != OSD_PH_READY || osd_svc.pgx == OSD_PGX_OUT ||
	    osd_svc.cup != OSD_CUP_NONE ||
	    (on == SVC_OSD_EDIT_OFF && osd_svc.compact && row != osd_svc.crow)) {
		osd_svc.err = E_ORDER;
		return E_ORDER;
	}
	/*
	 * OSD_COMPACT: the row's compact card at the quick-card preset; OSD_OFF leaves the state
	 * the row is in [gen_osd_page.py card_compact]
	 */
	if (on == SVC_OSD_EDIT_COMPACT || (on == SVC_OSD_EDIT_OFF && osd_svc.compact))
		row |= OSD_PG_ROW_COMPACT;
	/*
	 * Shown: a fade-through (spec/osd/README.md "Fade-through"; BL-185 item 5): the list
	 * changes the page in steps of up to compact_step_us, whole rows, windows and the place,
	 * far more than one vertical blank, so it plays with the overlay off between a fade-out
	 * and a fade-in, never on a shown page (a torn, half-changed frame). The player only
	 * answers now (osd_page_edit_ask); its first write waits for the fade-out's end. A running
	 * fade (a redraw does not end it) is waited for: E_ORDER, the menu draws again later.
	 */
	if (osd_svc.vis && osd_svc.fade != OSD_FADE_NONE) {
		osd_svc.err = E_ORDER;
		return E_ORDER;
	}
	/*
	 * hidden too: the list plays in the next steps with the engine off (change_step), and a
	 * show meanwhile fades in at its end (xf)
	 */
	osd_svc.err = osd_page_edit_ask(row, on != SVC_OSD_EDIT_OFF);
	if (osd_svc.err == E_OK) {
		line_stop();
		osd_svc.phase = OSD_PH_EDIT;
		osd_svc.xrow = row;
		osd_svc.xon = on;
		osd_svc.xf = true;
		if (osd_svc.vis)
			vanish(false); /* the fade-out's end posts the step */
		else
			k_post(SVC_OSD, EV_OSD_STEP);
	}
	return osd_svc.err;
}

uint8_t svc_osd_select(uint8_t row) BANKED
{
	osd_svc.sel = row;
	/* not built yet, or a state change plays: its end selects the row (move_due) */
	if (osd_svc.phase != OSD_PH_READY)
		return E_OK;
	osd_svc.err = E_OK;
	(void)move_start(); /* a move in progress takes the row when it ends */
	return osd_svc.err;
}

uint8_t svc_osd_orient(uint8_t o) BANKED
{
	fade_finish(); /* a key press during a fade: its end state first (Amendment 17) */
	/*
	 * The orientation of the page set: 0..3 = 0, 90, 180, 270, in every build. 90 / 270 use the
	 * chip's map remap with the font library turn, the state lists in a turn cycle
	 * (spec/osd/README.md "Rotation" [
	 *]); 180 is the generator's turned page
	 * (spec/osd/page_hash.md v2).
	 */
	if (o >= OSD_ORIENT_COUNT) {
		osd_svc.err = E_ARG;
		return E_ARG;
	}
	if (o != osd_svc.orient) {
		osd_svc.orient = o;
		if (osd_svc.cup != OSD_CUP_NONE)
			overlay_off(); /* the card of the page change stands the old way */
		rebuild();
	}
	osd_svc.err = E_OK;
	return E_OK;
}

uint8_t svc_osd_choice(uint8_t choice) BANKED
{
	/*
	 * a state change waiting for its fade-out, or the build it follows, loads the name at its
	 * end: no build now
	 */
	if (osd_page_choice(choice) == 0u || osd_svc.xon != XF_NONE || osd_svc.phase == OSD_PH_COLD)
		return 0u;
	rebuild();
	return 1u;
}

void svc_osd_blend(uint8_t how) BANKED
{
	fade_finish(); /* a key press during a fade: its end state first (Amendment 17) */
	osd_svc.blend = 0u;
	if (how == SVC_OSD_BLEND_HIGH)
		osd_svc.blend = OSD_BLEND_LEVEL;
	else if (how == SVC_OSD_BLEND_LOW)
		osd_svc.blend = OSD_BLEND_LEVEL_LOW;
	/*
	 * not while the hardware turns the font library: osd_blend() writes window words through
	 * the data port; the page's fade-in ends with the new blend
	 */
	if (osd_svc.phase != OSD_PH_COLD && osd_svc.phase != OSD_PH_FONT &&
	    osd_svc.phase != OSD_PH_TURN)
		blend();
}

#if SILMA_DEBUG /* the DEBUG commands (svc/svc_dbg.c) only */
void svc_osd_sram_read(uint16_t word) BANKED
{
	if (osd_svc.phase == OSD_PH_READY) /* a built page, no build or edit in steps */
		osd_sram_read(word);
}

void svc_osd_dbg_poke(uint8_t op, uint8_t a, uint8_t b) BANKED
{
	if (op == SVC_OSD_POKE_FADE_MS)
		osd_svc.fms = a; /* the step time of the next fades (bench), any phase */
	else if (osd_svc.phase == OSD_PH_READY) /* a built page, no build or edit in steps */
		osd_dbg_poke(op, a, b);
}

/*
 * C5 0F and the blend command save the setting as the menu rows do; a plain call, for a BANKED
 * function must not end with a BANKED one (docs/banking.md)
 */
static void dbg_save(uint8_t row, uint8_t v)
{
	(void)svc_set_put(row, v, SV_SRC_KEY);
}

void svc_osd_dbg_place(uint8_t p) BANKED
{
	if (svc_osd_place(p) == E_OK)
		dbg_save(SV_OSD_POSITION, p);
}

void svc_osd_dbg_blend(uint8_t how) BANKED
{
	svc_osd_blend(how);
	dbg_save(SV_OSD_BLEND, how);
}
#endif

uint8_t svc_osd_place(uint8_t p) BANKED
{
	fade_finish(); /* a key press during a fade: its end state first (Amendment 17) */
	if (p >= OSD_PG_PLACES) {
		osd_svc.err = E_ARG;
		return E_ARG;
	}
	osd_svc.err = E_OK;
	line_stop(); /* the place record is read over its letters (ip/osd/osd_line.h) */
	/*
	 * a shown page goes to its new place as a fade-through, so the card is never seen in two
	 * places or cut in one frame (OF-OSD-DBUF is open); a card at its own place stays
	 */
	if (osd_svc.place != p && osd_svc.vis && osd_svc.phase == OSD_PH_READY &&
	    osd_svc.pgx != OSD_PGX_OUT) {
		osd_svc.place = p;
		if (page_place() == p) {
			osd_svc.phase = OSD_PH_EDIT;
			osd_svc.xon = XF_PLACE;
			osd_svc.xf = true;
			vanish(false); /* the fade-out's end posts the step (change_step) */
		}
	}
	osd_svc.place = p;
	if (osd_svc.xon == XF_PLACE)
		return E_OK; /* change_step() moves the page once the fade-out ended */
	/* a placed page moves at once (position registers only); else the next build places it */
	if (osd_svc.phase != OSD_PH_COLD && osd_svc.phase != OSD_PH_FONT)
		osd_svc.err = osd_page_move(page_place());
	line_rest();
	return osd_svc.err;
}

void svc_osd_shift(uint8_t lines) BANKED
{
	osd_shift(lines);
}

/* the quick card at osd_svc.qv, shown (built first if needed): quick and quick_show */
static uint8_t quick_go(void)
{
	osd_svc.quick = true;
	osd_svc.card = false; /* the quick card takes the place of another card at once */
	osd_svc.want = true;
	osd_svc.err = E_OK;
	osd_svc.pgx = OSD_PGX_NONE; /* a page change ended by a hide: the card's page */
	if (osd_svc.page != OSD_PG_PAGE_QUICK)
		page_set(OSD_PG_PAGE_QUICK);
	/* a build in progress shows the value once ready (EV_TIMER of the engine wait) */
	if (osd_svc.phase == OSD_PH_COLD)
		build();
	else if (osd_svc.phase == OSD_PH_READY)
		quick_show();
	return osd_svc.err;
}

#if SILMA_DEBUG || !SILMA_TARGET /* called by svc_dbg.c alone; host tests */
uint8_t svc_osd_quick(bool up) BANKED
{
	fade_finish(); /* a key press during a fade: its end state first (Amendment 17) */
	/* closed-state quick adjust only: a shown menu page takes the keys itself */
	if (osd_svc.want && !osd_svc.quick && !osd_svc.card) {
		osd_svc.err = E_ORDER;
		return E_ORDER;
	}
	if (up && osd_svc.qv + 1u < OSD_PG_QUICK_COUNT)
		osd_svc.qv++;
	else if (!up && osd_svc.qv != 0u)
		osd_svc.qv--;
	return quick_go(); /* a static helper: a BANKED tail call would be a banked jump */
}
#endif

void svc_osd_bright(uint8_t v) BANKED
{
	/* the nearest index of the card's value grid (value = FIRST + index x STEP) */
	uint8_t k = v > OSD_PG_QUICK_FIRST ? (uint8_t)(v - OSD_PG_QUICK_FIRST) : 0u;
	uint8_t i = (uint8_t)((uint8_t)(k + (OSD_PG_QUICK_STEP >> 1u)) / OSD_PG_QUICK_STEP);

	osd_svc.qv = i < OSD_PG_QUICK_COUNT ? i : (uint8_t)(OSD_PG_QUICK_COUNT - 1u);
	if (osd_svc.quick && osd_svc.phase == OSD_PH_READY) {
		osd_svc.err =
			osd_page_value(OSD_PG_QUICK_ROW, (uint8_t)(OSD_PG_QUICK_FIRST +
								   osd_svc.qv * OSD_PG_QUICK_STEP));
		glide_go(); /* the number shows the new value: the fill end goes there too */
	}
}

void svc_osd_card(uint8_t how) BANKED
{
	osd_svc.cards &= (uint8_t)~(OSD_CARD_ON | OSD_CARD_DLY);
	if (how != SVC_OSD_CARD_OFF)
		osd_svc.cards |= OSD_CARD_ON;
	else
		osd_svc.cards &= (uint8_t)~OSD_CARD_STAYS; /* none comes again after the menu */
	if (how == SVC_OSD_CARD_DELAY)
		osd_svc.cards |= OSD_CARD_DLY;
}

void svc_osd_quick_end(void) BANKED
{
	fade_finish(); /* a key press during a fade: its end state first (Amendment 17) */
	if (!osd_svc.quick)
		return;
	quick_end();
	osd_svc.want = false;
	if (osd_svc.phase == OSD_PH_READY)
		vanish(false);
	stay_again();
}

uint8_t svc_osd_quick_show(void) BANKED
{
	fade_finish(); /* a key press during a fade: its end state first (Amendment 17) */
	if (osd_svc.want && !osd_svc.quick && !osd_svc.card) {
		osd_svc.err = E_ORDER;
		return E_ORDER;
	}
	return quick_go();
}
