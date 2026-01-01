// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display path service: decides when the display path (ip/scaler, ip/dpll) changes; no register
 * access of its own (INTERFACES L3: the only caller of the scaler and DPLL verbs). States:
 * docs/disp_states.md (DS_* in svc/svc_disp_int.h). Boot: the panel free run of M1a
 * (svc/svc_disp_boot.c). The receiver service talks to this one only through events: EV_IN_TIMING
 * after it published svc_in, EV_IN_LOST, EV_IN_STABLE. A timing gets the plan of its policy
 * decision (lib/mode_policy, lib/disp_plan: 1:1 or scaled into a panel window),
 * the handover runs free run -> set-up -> frame sync -> clean frames -> picture; a loss holds the
 * path black with the backlight on (mode change and loss = black picture with
 * backlight on, the stream kept valid); the same timing again returns by the fast path without a
 * DPLL change. The stream of a new plan goes to the panel service as data (svc_stream) with
 * EV_DISP_STREAM; it answers EV_PNL_STREAM_OK. EV_DISP_SHOW tells it the picture is on. No
 * interrupt part: the display watchdog acts in hardware, the monitor polls it.
 */
#include "chip/chip.h"
#include "ip/colour/srgb.h"
#include "ip/dpll/dpll.h"
#include "ip/measure/measure.h"
#include "ip/scaler/scaler.h"
#include "kernel/k.h"
#include "lib/disp_plan.h"
#include "lib/disp_tune.h"
#include "lib/long_div.h"
#include "lib/records.h"
#include "lib/video_timing.h"
#include "lib/xcopy.h" /* XDATA_COPY: design:xcopy */
#include "lib/panel.h"
#include "svc/svc.h"
#include "svc/svc_vrr.h"
#include "lib/mode_policy.h" /* mode_policy_decide, POLICY_* */
#include "svc/svc_disp_dbg.h"
#include "svc/svc_disp_int.h"
#include "svc/svc_hdmi_lab.h" /* svc_hdmi_ring_ev: LAB event ring, empty macro elsewhere */
#include "svc/disp_timing.h"  /* DISP_STREAM_MS, DISP_BOOT_BG: spec/video/disp_timing.tsv */
#include "svc/rx_timing.h"    /* GLITCH_CLEAN_TRIES: spec/video/rx_timing.tsv glitch_clean_tries */

/*
 * (seq/disp_fsync.tsv steps 12-15): the FIFO flags must stay clean this
 * many frames
 */
#define DISP_CLEAN_FRAMES 2u
/* frames of slack on every frame-scaled wait (design:rx-rules bounded waits) */
#define DISP_SLACK_FRAMES 1u
/* frame time used before a timing is known (a 24 Hz frame, the longest M1b takes) */
#define DISP_FRAME_MAX_MS 42u
/* period of the monitor in DS_ACTIVE (design: 1 s monitor of faults and trips) */
#define DISP_MON_MS 1000u
/* a failed tune in HOLD is tried again after this long (return well inside B1b.5's 3 s) */
#define DISP_RETRY_MS 500u
/* a refused card that waits for the backlight looks for it this often */
#define DISP_CARD_LOOK_MS 100u
/*
 * (seq/meas_region.tsv step 7): input frames the region counts run before their
 * pop (the factory firmware pops two input frames after the display count start)
 */
#define DISP_FINE_FRAMES 2u
/* display frame starts in a frame wait: one whole display frame lies between two */
#define DISP_TUNE_STARTS 2u
STATIC_ASSERT(DISP_FINE_FRAMES == DISP_CLEAN_FRAMES, "one frame count serves both waits");

STATIC_ASSERT(LAB_RING_EV_DISP + DS_QUIET < LAB_RING_SAT8, "every display state is a ring kind");

static struct {
	uint8_t state; /* DS_* */
	uint8_t err;   /* last E_* of the display path */
	bool planned;  /* plan and held timing belong together */
	bool plan_due; /* DS_PLAN: the decision ended (E_OK); its plan, then its sync delay are due
			*/
	uint8_t aspect_set; /* aspect setting + 1 (design:aspect); 0 = POLICY_ASPECT_DEFAULT */
	bool aspect_due;    /* the setting changed after the held plan: plan again before a show */
	uint8_t tries;      /* fault clears left of a glitch return (DS_TUNE) */
	bool setup_stale;   /* EV_IN_LOST or a FIFO hold since the set-up: write it again */
	bool fine_due;      /* a new DPLL code of the plan waits for its fine tune */
	int16_t fine_steps; /* N.F code steps of the fine tune */
	struct disp_tune_in fine; /* counts and geometry of the fine tune */
	/* frame-sync delay written, input clocks, 0 = none (info page); DS_PLAN: still to write */
	uint32_t sync_clocks;
	/* a new lock or mode (EV_IN_TIMING): the next show, or its refusal, posts the card */
	bool card_due;
	uint16_t frame_ms;             /* one input frame, ms, rounded up */
	uint8_t starts;                /* DS_TUNE: display frame starts still to come */
	uint16_t t_wait;               /* DS_TUNE: tick at the start of the frame wait */
	struct svc_in_timing in;       /* timing of the plan */
	struct policy_in pol_in;       /* svc_in as the policy sees it */
	struct policy_panel pol_panel; /* panel geometry of the policy */
	struct mode_decision dec;      /* decision of the plan */
	struct disp_plan plan;
	struct scale_sizes sz;  /* captured size and window size of a scaled plan */
	struct scale_pass down; /* scale-down pass of a scaled plan */
	struct scale_pass up;   /* scale-up pass of a scaled plan */
	struct disp_panel_geom geom;
	struct scaler_capture cap;
	struct scaler_timing tm;
	struct dp_link link;
} XDATA disp;

struct svc_disp_stream XDATA svc_stream;

static void disp_go(uint8_t state, uint8_t err)
{
	disp.state = state;
	disp.err = err;
	disp_hr_state(state, err);
	st_put8(ST_DISP_ERR, err);
	/* LAB: the receiver event ring takes the display states too (an observer) */
	svc_hdmi_ring_ev((uint8_t)(LAB_RING_EV_DISP + state), err, &disp.in.t);
}

/*
 * free run + background in one write, then watchdog off (design:rx-rules watchdog order); a trip
 * before that turned the OSD overlay off: svc_osd turns it on again for a shown page
 */
static void disp_hold_black(void)
{
	scaler_frame_sync(false);
	scaler_watchdog_disarm();
	scaler_double_buffer(false);
	scaler_turn_stop(); /* the next input may have shorter lines */
	k_timer_stop(TMR_DISP);
	k_post(SVC_OSD, EV_OSD_PARK);
}

/*
 * images with the frame memory: is the plan one with a frame rate of the panel's own, and may the
 * memory still become ready
 */
#if SILMA_FRAMEMEM
#define DISP_OWN()          (disp.dec.own_rate > POLICY_OWN_BARS)
#define DISP_MEM_STARTING() (svc_mem_state < MEM_READY)
/*
 * or one that follows the input's frames with longer lines than the input's: out of the memory
 * only, the line buffer cannot hold back a picture that is read more slowly than it is written, nor
 * wait for one that is read faster (POLICY_OWN_BARS)
 */
#define DISP_LINES() (disp.dec.own_rate != 0u && disp.dec.own_rate <= POLICY_OWN_BARS)
/* such a plan with bars above and below: its display frame starts at a place of its own */
#define DISP_BARS() (DISP_LINES() && disp.dec.win_h < disp.geom.height)
/* the display V total and the input's, or the heights that stand for them */
#define DISP_VARY_CAP() (DISP_LINES() ? disp.in.t.v_total : disp.dec.cap_h)
#define DISP_VARY_WIN() (DISP_LINES() ? disp.dec.dv : disp.dec.win_h)
/* a frame in the memory has 8 bits a component (scaler_store_own(), a turned picture) */
#define DISP_IN_DEEP() \
	(SVC_IN_DEEP(disp.in) && disp.dec.own_rate == 0u && scaler_store != SCALER_STORE_TURN)
#define DISP_MEM_LOOK() (disp.pol_in.store = disp_mem_look())
static uint8_t XDATA disp_store_misses; /* entries into the memory in a row that were not clean */
#define DISP_STORE_FRESH() (disp_store_misses = 0u)
/* a value of disp_store_misses no count reaches: the next plan asks for no bars */
#define DISP_STORE_NO_BARS 0xFFu

/* what the policy may show out of the memory: POLICY_STORE_* */
static uint8_t disp_mem_look(void)
{
	if (svc_mem_state != MEM_READY)
		return POLICY_STORE_NONE;
	if (scaler_store == SCALER_STORE_TURN || disp_store_misses == DISP_STORE_NO_BARS)
		return POLICY_STORE_TURN;
	return svc_vrr_open() != 0u ? POLICY_STORE_VARY : POLICY_STORE_ON;
}
#else
#define DISP_OWN()          0
#define DISP_LINES()        0
#define DISP_BARS()         0
#define DISP_VARY_CAP()     (disp.dec.cap_h)
#define DISP_VARY_WIN()     (disp.dec.win_h)
#define DISP_MEM_STARTING() 0
#define DISP_IN_DEEP()      SVC_IN_DEEP(disp.in)
#define DISP_MEM_LOOK()     ((void)0)
#define DISP_STORE_FRESH()  ((void)0)
#endif

/* one input frame in ms, rounded up; DISP_FRAME_MAX_MS while the clock is unknown */
static uint16_t disp_frame_ms(const struct video_timing XDATA *t)
{
	uint32_t clocks = (uint32_t)t->h_total * t->v_total;

	if (t->pixel_khz == 0u)
		return DISP_FRAME_MAX_MS;
	return (uint16_t)((clocks + t->pixel_khz - 1u) / t->pixel_khz);
}

/* the panel facts of the plan: active size and starts of the profile */
static void disp_geom(void)
{
	disp.geom.width = panel.h_active;
	disp.geom.height = panel.v_active;
	disp.geom.h_start = panel.h_start;
	disp.geom.v_start = panel.v_start;
	disp.geom.v_sync = panel.v_sync;
	disp.link.link_rate = panel.link_rate;
	disp.link.lanes = panel.lanes;
	disp.link.bpc = panel.bpc;
	disp.link.tu_size_symbols = panel.tu_size_symbols;
}

/*
 * the policy facts of svc_in and the panel profile: the pixel repetition the receiver left in the
 * timing, the field check of svc_hdmi (design:interlace): an interlaced input is one field, shown
 * only by bob (POLICY_BOB; without it disp_plan_begin() took the check's result away)
 */
static void disp_policy_in(void)
{
	disp.pol_in.pixel_khz = disp.in.t.pixel_khz;
	disp.pol_in.h_total = disp.in.t.h_total;
	disp.pol_in.v_total = disp.in.t.v_total;
	disp.pol_in.h_active = disp.in.t.h_active;
	disp.pol_in.v_active = disp.in.t.v_active;
	disp.pol_in.pixel_rep = POLICY_PIXEL_REP_NONE;
	if (disp.in.pixel_rep & SVC_REP_KEPT)
		disp.pol_in.pixel_rep = disp.in.pixel_rep & (uint8_t)~SVC_REP_KEPT;
	disp.pol_in.pic_aspect = disp.in.pic_aspect;
	disp.pol_in.interlaced = false; /* if, no compare result bit (SDCC bit area) */
	if (disp.in.field != SVC_FIELD_NONE)
		disp.pol_in.interlaced = true;
	disp.pol_in.bob = POLICY_BOB != 0u;
	DISP_MEM_LOOK();
	disp.pol_panel.width = panel.h_active;
	disp.pol_panel.height = panel.v_active;
	disp.pol_panel.dv_start = panel.v_start;
}

/*
 * DS_PLAN: the policy decision of svc_in starts; it runs in steps, one per pass (EV_DISP_PLAN,
 * design:mode-policy cost), so the other services run between them
 */
static void disp_plan_begin(void)
{
	XDATA_COPY(disp.in, svc_in);
	if (!POLICY_BOB) /* design:interlace: a field is shown as a progressive picture */
		disp.in.field = SVC_FIELD_NONE;
	disp.planned = false;
	disp.plan_due = false;
	disp.aspect_due = false; /* this plan takes the setting in use */
	disp_go(DS_PLAN, E_OK);
	disp_geom();
	disp_policy_in();
	DISP_STORE_FRESH(); /* behind the look at it */
	mode_policy_start(&disp.pol_in, svc_disp_aspect(), &disp.pol_panel);
	k_post(SVC_DISP, EV_DISP_PLAN);
}

/*
 * the refused card of a new lock or mode (design:refusal-card), once the backlight is on: a source
 * at power-on or one that woke the panel is refused in the dark, where nobody would see the card
 *. The hold has no other timer; a loss ends the wait (disp_on_timer)
 */
static void disp_refused_card(void)
{
	if (!disp.card_due)
		return;
	/* nor before the frame memory has had its start: with it the input may not be refused */
	if (!svc_panel_bl_lit() || DISP_MEM_STARTING()) {
		k_timer_start(TMR_DISP, DISP_CARD_LOOK_MS);
		return;
	}
	disp.card_due = false;
	k_post(SVC_OSD, EV_OSD_UNSUPP);
}

/*
 * a source with variable refresh (design:vrr): the watchdog behind its longest frame, and that
 * frame's blank, which the panel still takes, in the free run of a shown picture
 */
static void disp_vary_totals(void)
{
	uint16_t dv;

	if (DISP_OWN()) { /* the free run is the picture's own rate, the watchdog stays behind it */
		disp.plan.fr_dv_setup = disp.plan.dv_total;
		disp.plan.fr_dv_active = disp.plan.dv_total;
		return;
	}
	dv = svc_vrr_plan(DISP_VARY_CAP(), DISP_VARY_WIN());
	if (!dv)
		return;
	disp.plan.fr_dv_active = dv;
	disp.plan.wd_dv_total = dv + CHIP_DISP_FR_DV_SETUP_LINES + CHIP_DISP_WDOG_DV_MARGIN;
}

/* 1 = the plan follows such a source: elsewhere the free run is longer than the watchdog */
#define DISP_FOLLOWS() (disp.plan.fr_dv_active < disp.plan.wd_dv_total)

#if SILMA_VRR
#define disp_vary_top()  ((void)0)
#define disp_vary_sync() ((void)0)
#else
/*
 * The V sync of the DP receiver comes right before the picture then: no time for a bar above it, so
 * a picture lower than the panel stands at the top. The display's own V sync is short, the window
 * starts a few lines after it (disp_sync_calc())
 */
#define VARY_V_SYNC 1u
static void disp_vary_top(void)
{
	if (svc_vrr_open() != 0u)
		disp.dec.win_y = 0u;
}

static void disp_vary_sync(void)
{
	if (DISP_FOLLOWS())
		disp.tm.v_sync = VARY_V_SYNC;
}
#endif

/*
 * the end of the decision (err: E_OK or E_POLICY), then its plan; false = no plan (the reason in
 * disp.err, a policy refusal is E_POLICY with the policy reason in the HR plan field). The
 * receiver stays ACTIVE either way (class policy-OOR). The 1:1 path gets disp_plan_1to1(), every
 * other path disp_plan_scaled() (window, Dt of the decision); so does the 1:1 path when it shows
 * the middle of a larger input, with the Dt of a bypass, and with a frame rate of the panel's own:
 * disp_plan_1to1() takes the clock from the input, not from the decision. At N30 the decision is
 * 1:1 with DH 2348 (verified tier, design:dh-rule: spec/video/disp_plan.tsv dh_policy), the DH the
 * beta-2 B1b.3 CRC was taken with.
 */
static bool disp_plan_in(uint8_t err)
{
	disp_hr_policy(&disp.dec);
	disp_vary_top();
	/*
	 * a new lock or mode the mode policy refused: the card that says so (design:refusal-card);
	 * a plan the scaled path refuses later (disp_plan_scaled) posts no card
	 */
	if (err == E_POLICY)
		disp_refused_card();
	if (err == E_OK && disp.dec.path == POLICY_PATH_1TO1 && !DISP_OWN() && !DISP_LINES() &&
	    disp.in.t.h_active == disp.geom.width && disp.in.t.v_active == disp.geom.height) {
		err = disp_plan_1to1(&disp.in.t, &disp.in.w, &disp.geom, disp.dec.dh, &disp.plan);
	} else if (err == E_OK) {
		err = disp_plan_scaled(&disp.in.t, &disp.in.w, &disp.geom, &disp.dec, &disp.plan);
		if (disp.dec.path == POLICY_PATH_1TO1)
			disp.plan.dt = CHIP_SYNC_DT_BYPASS;
	}
	if (err != E_OK) {
		disp_go(DS_HOLD, err);
		return false;
	}
	disp_vary_totals();
	disp.frame_ms = disp_frame_ms(&disp.in.t);
	disp.planned = true;
	return true;
}

/*
 * capture window of the plan; V start + V delay stays the measured start + 1 line
 * (first 6 / 1, final 4 / 3); the measure
 * gives the start one line before the auto-function start, so the sum is that start (key
 * disp_plan.cap_v_auto_lead, 6 + 1 = 7). The lines the decision cuts off
 * at the top count into it, or the captured part would begin a line early. A start
 * above the plan's V start gives delay 0, never a negative one (key
 * P00.1C: -4 became 508 lines and the picture wrapped by a third of the frame)
 */
static void disp_capture(void)
{
	uint16_t v_first = disp.in.w.v_start + disp.dec.cap_y + 1u;

	disp.cap.h_start = disp.plan.cap_h_start;
	disp.cap.h_delay = disp.plan.cap_h_delay;
	disp.cap.width = disp.plan.width;
	disp.cap.v_start = disp.plan.cap_v_start;
	disp.cap.v_delay = 0u;
	if (v_first > disp.plan.cap_v_start)
		disp.cap.v_delay = (uint16_t)(v_first - disp.plan.cap_v_start);
	disp.cap.height = disp.plan.height;
	disp.cap.h_total = disp.in.t.h_total;
	scaler_capture_window(&disp.cap);
}

/*
 * display timing of the plan: the background is the whole panel, the active area the plan's
 * window (the whole panel at 1:1, so both windows are the same there as in beta-2); both move
 * down by the plan's dv_shift (disp_sync_delay(), the V rows of seq/disp_timing.tsv
 * steps 13-20 + dv_shift; 0 at 1:1), and the OSD goes with them. The shift is some display lines
 * per input line, far below the 8 bits the OSD takes (tests/host/test_svc_disp.c)
 */
static void disp_timing(void)
{
	svc_osd_shift((uint8_t)disp.plan.dv_shift);
	disp.tm.dh_total = disp.plan.dh_total;
	disp.tm.h_sync = (uint8_t)panel.h_sync;
	disp.tm.v_sync = (uint8_t)panel.v_sync;
	disp_vary_sync();
	disp.tm.bg.h_start = panel.h_start;
	disp.tm.bg.width = panel.h_active;
	disp.tm.bg.v_start = panel.v_start + disp.plan.dv_shift;
	disp.tm.bg.height = panel.v_active;
	disp.tm.act.h_start = disp.plan.disp_h_start;
	disp.tm.act.width = disp.plan.win_w;
	disp.tm.act.v_start = disp.plan.disp_v_start + disp.plan.dv_shift;
	disp.tm.act.height = disp.plan.win_h;
	disp.tm.wd_dv_total = disp.plan.wd_dv_total;
	disp.tm.fr_dv_total = disp.plan.fr_dv_setup;
	scaler_display_timing(&disp.tm);
}

/*
 * a tune failed while the receiver keeps its lock: black, HOLD, a new tune after DISP_RETRY_MS.
 * (F2, key P0_28): Pi display off / on keeps the TMDS clock, so neither
 * EV_IN_LOST nor EV_IN_TIMING follows a watchdog trip and the hold had no exit (design:loss-return)
 */
static void disp_hold_retry(uint8_t err)
{
	disp_hold_black();
	disp.tries = 0u;
	if (err == E_FIFO) /* see disp_retune(): a FIFO fault needs the scaler set-up again */
		disp.setup_stale = true;
	disp_go(DS_HOLD, err);
	k_timer_start(TMR_DISP, DISP_RETRY_MS);
}

/*
 * the frame wait of DS_TUNE: two frame periods with two display frame starts in them (design:events
 * "Frame waits"); the flag of a start before the wait is cleared here
 */
static void disp_frames_start(void)
{
	(void)scaler_frame_seen();
	disp.starts = DISP_TUNE_STARTS;
	disp.t_wait = k_now16();
	k_timer_start(TMR_DISP, 0u);
}

/*
 * EV_TIMER in DS_TUNE, every tick: true when the frame wait is over; without the frame starts it
 * ends after one more frame by the clock
 */
static bool disp_frames_over(void)
{
	uint8_t frames = DISP_CLEAN_FRAMES;

	if (disp.starts != 0u) {
		if (scaler_frame_seen())
			disp.starts--;
		if (disp.starts != 0u)
			frames = DISP_CLEAN_FRAMES + DISP_SLACK_FRAMES;
	}
	if ((uint16_t)(k_now16() - disp.t_wait) > disp.frame_ms * frames)
		return true;
	k_timer_start(TMR_DISP, 0u);
	return false;
}

/* the clean-frame wait of DS_TUNE: flags cleared, clean frames waited for */
static void disp_clean_wait(void)
{
	scaler_faults_clear();
	scaler_dvs_clear();
	if (scaler_dvs_seen()) { /* rule I4: the flag must read 0 after the clear */
		disp_hold_retry(E_DVS);
		return;
	}
	disp_frames_start();
	if (COLOUR_SRGB_IMAGE)
		k_post(SVC_SET, EV_SET_PICTURE); /* time for the tables of the preset sRGB */
}

#if SILMA_FRAMEMEM
/*
 * out of the memory again, true then. The display frame of a turned picture started at a place of
 * its own: back to the one of the plan
 */
static uint8_t disp_store_out(void)
{
	uint8_t was = scaler_store_out();

	if (was == SCALER_STORE_TURN)
		(void)scaler_sync_delay(disp.sync_clocks);
	return was;
}

/*
 * A turned picture begins with the input's last line, so the display reads the frame before while
 * the new one is written right behind it, over the same lines. The reading has to be ahead from the
 * first line to the last, and may begin only behind the end of the frame it reads: the middle of
 * both bounds, less what the display side reads ahead. In input lines, from where the line buffer
 * has the display: that is dt lines behind the writing. 1 = its frame starts before the input's.
 * With variable refresh On the input may be caught in a long frame, and shorter ones follow: the
 * reading starts as soon as the frame is whole, a time from its own V sync that no length changes
 * and that ends before the next V sync of the shortest frame
 */
#define DISP_TURN_AHEAD 5120u /* pixels the display side reads ahead */
#define DISP_TURN_ROOM  4u    /* input lines from the end of a frame to its reading */

static uint8_t disp_turn_delay(void)
{
	uint16_t n = disp.in.t.v_total - disp.plan.height;

	/* the stored columns (disp_store_columns()) */
	if (n > DISP_TURN_AHEAD / disp.up.size[SCALE_H])
		n -= DISP_TURN_AHEAD / disp.up.size[SCALE_H];
	LDIV.n = (uint32_t)disp.in.t.v_total * disp.plan.win_h;
	LDIV.d = disp.plan.dv_total;
	long_div_far();
	/* lines written while the picture is read: more than it has when the reading is slower */
	if ((uint16_t)LDIV.q > disp.plan.height)
		LDIV.q -= disp.plan.height;
	else
		LDIV.q = 0u;
	/* from q to n lines before: the last one but the room, or the middle */
	if (DISP_FOLLOWS() && n > (uint16_t)LDIV.q + DISP_TURN_ROOM + DISP_TURN_ROOM)
		n -= DISP_TURN_ROOM;
	else
		n = (uint16_t)(n + (uint16_t)LDIV.q) >> 1;
	n += disp.dec.dt_x256 / POLICY_DT_UNIT;
	LDIV.n = (uint32_t)n * disp.in.t.h_total;
	n = 0u;
	/* before the input's V sync is late in the frame before */
	if (LDIV.n > disp.sync_clocks) {
		LDIV.n -= (uint32_t)disp.in.t.v_total * disp.in.t.h_total;
		n = 1u;
	}
	(void)scaler_sync_delay(disp.sync_clocks - LDIV.n);
	return (uint8_t)n;
}

/* so many entries into the memory in a row have to fail before its path goes off */
#define DISP_STORE_MISSES 3u

static uint8_t XDATA disp_store_cut; /* 1: the frame the entry has cut may still be under way */

/*
 * DS_TUNE of a plan with a frame rate of the panel's own, 1 then: the display keeps its free run
 * and its planned clock, there is nothing to tune it to. Both numbers of the write guard are in
 * lines a millisecond, the one of the display rounded down and the one of the input up. A display
 * that reads faster than the input writes gets the input's: the guard lets every input frame in
 * then that begins behind the reading, and none between the display's V sync and the first lines
 */
static uint8_t disp_own_in(void)
{
	uint8_t rate;

	if (!DISP_OWN())
		return 0u;
	disp.fine_due = false;
	LDIV.n = (uint32_t)disp.in.t.pixel_khz + disp.in.t.h_total - 1u;
	LDIV.d = disp.in.t.h_total;
	long_div_far();
	rate = (uint8_t)LDIV.q;
	LDIV.n = disp.dec.lr_hz * disp.plan.height;
	LDIV.d = disp.plan.win_h;
	long_div_far();
	LDIV.n = LDIV.q * disp.plan.height;
	LDIV.d = HZ_PER_KHZ;
	long_div_far();
	LDIV.n = (uint32_t)rate * disp.plan.height;
	if (LDIV.q > LDIV.n)
		LDIV.q = LDIV.n;
	scaler_store_own(LDIV.q, rate, disp.plan.disp_v_start + disp.plan.dv_shift);
	disp_store_cut = 1u;
	disp_frames_start();
	return 1u;
}
#else
#define disp_own_in()    0u
#define disp_store_out() 0u
#endif

/*
 * DS_TUNE entry: frame sync on (background kept); the first tune of a new DPLL code starts the
 * region counts of its fine tune (seq/meas_region.tsv), every other one the clean frames. Always
 * through the line buffer
 */
static void disp_tune(void)
{
	disp_go(DS_TUNE, E_OK);
	disp_hr_inc(HR_DISP_TUNES);
	(void)disp_store_out();
	if (disp_own_in())
		return;
	scaler_frame_sync(true);
	if (disp.fine_due) {
		measure_region_start();
		disp_frames_start();
		return;
	}
	disp_clean_wait();
}

#if POLICY_BOB
#define DISP_FINE_HALF() (disp.fine.in_half = disp.dec.in_half)
#else
#define DISP_FINE_HALF() ((void)0)
#endif

/*
 * the tune input from the counts read and the plan they were taken under, the tune math and the
 * trim: HR_DISP_FINE_TRIM when the trim was written, HR_DISP_FINE_MATH when the math refused
 */
static uint8_t disp_fine_trim(void)
{
	disp.fine.in_h_total = disp.in.t.h_total;
	disp.fine.in_v_total = disp.in.t.v_total;
	disp.fine.in_h_active = disp.in.t.h_active;
	disp.fine.in_v_active = disp.in.t.v_active;
	disp.fine.dh_total = disp.plan.dh_total;
	disp.fine.dv_total = disp.plan.dv_total;
	disp.fine.win_w = disp.plan.win_w;
	disp.fine.win_h = disp.plan.win_h;
	disp.fine.code = dpll_code();
	DISP_FINE_HALF();
	if (disp_tune_steps(&disp.fine, &disp.fine_steps) != E_OK)
		return HR_DISP_FINE_MATH;
	dpll_trim(disp.fine_steps);
	return HR_DISP_FINE_TRIM;
}

/*
 * the display clock fine tune of a new DPLL code, once per plan (design:display-path fine tune;
 * seq/dpll_plan.tsv steps 14-15): the two region counts of the frame-synced frames give the
 * code steps that make one display frame one input frame less DISP_TUNE_LAST_SHORT display clocks
 * (lib/disp_tune). A refused count or correction keeps the planned code (OF-M1B-FINETUNE in
 * spec/open_facts.md: its error is the pixel clock's half-count bound). The HR block takes the
 * result, the steps (0 unless the trim was written) and the code after.
 */
static void disp_fine(void)
{
	uint8_t res = HR_DISP_FINE_READ;

	disp.fine_due = false;
	disp.fine_steps = 0;
	if (measure_region_read(&disp.fine.count_in, &disp.fine.count_disp) == E_OK)
		res = disp_fine_trim();
	disp_hr_fine(res, disp.fine_steps);
	disp_hr_dpll(dpll_code());
}

/* DS_STREAM: the panel writes the stream of the plan; its answer is EV_PNL_STREAM_OK */
static void disp_stream_post(void)
{
	disp_stream(&disp.plan, &disp.link, &svc_stream.s);
	svc_stream.err = E_STREAM;
	disp_go(DS_STREAM, E_OK);
	k_post(SVC_PANEL, EV_DISP_STREAM);
	k_timer_start(TMR_DISP, DISP_STREAM_MS);
}

/*
 * EV_PNL_STREAM_OK in DS_STREAM, or its timer: the panel's error code decides. A refusal (DS_HOLD
 * E_STREAM) keeps the set-up of the plan (scaler, DPLL) for disp_on_video(); planned is false, so
 * every other event plans again
 */
static void disp_stream_end(void)
{
	if (svc_stream.err != E_OK) {
		disp_hr_inc(HR_DISP_STREAM_FAILS);
		disp.planned = false;
		disp_go(DS_HOLD, svc_stream.err);
		return;
	}
	disp_tune();
}

/* the scaler's field mode of the shown input (the sense follows the latch, interlace.md D4) */
static uint8_t disp_field_mode(void)
{
	if (POLICY_BOB && disp.in.field == (SVC_FIELD_MAC | SVC_FIELD_FLIP))
		return SCALER_FIELD_MAC | SCALER_FIELD_FLIP;
	if (POLICY_BOB && disp.in.field == (SVC_FIELD_CAPTURE | SVC_FIELD_FLIP))
		return SCALER_FIELD_CAPTURE | SCALER_FIELD_FLIP;
	if (disp.in.field == SVC_FIELD_MAC)
		return SCALER_FIELD_MAC;
	if (disp.in.field == SVC_FIELD_CAPTURE)
		return SCALER_FIELD_CAPTURE;
	return SCALER_FIELD_OFF;
}

#if SILMA_FRAMEMEM
/*
 * the scale-up of both ways to show an interlaced picture out of the frame memory: the field as
 * planned, and the whole picture (svc/svc_fields.c changes between them). Without a height that
 * scales up in both it stays in the line buffer
 */
static void disp_fields_plan(void)
{
	scaler_fields.ready = 0u;
	if (disp.in.field == SVC_FIELD_NONE || svc_mem_state != MEM_READY)
		return;
	scaler_fields_plan(SCALER_SHOW_FIELD, &disp.up);
	disp.sz.in[SCALE_V] <<= 1;
	if (disp_scale_plan(&disp.sz, &disp.down, &disp.up) != E_OK)
		disp.up.on[SCALE_V] = 0u;
	scaler_fields_plan(SCALER_SHOW_BOTH, &disp.up);
}

/*
 * pixels a millisecond that a turned picture may write; it reads as many. right
 * at six inputs with it; 136000 went, 139000 did not
 */
#define DISP_TURN_PIXELS_MS 131000ul
/*
 * a line starts at a multiple of 256 bytes. so many of these are in
 * 8 MiB, and so many whole pixels of 3 bytes are in one
 */
#define DISP_TURN_PITCHES      32768ul
#define DISP_TURN_PITCH_PIXELS 85u

/*
 * so many columns may the scaler leave for the memory (disp_scale_plan()), 0: all of them. A rate
 * of the panel's own has them in its decision. A picture that is to be turned and is too large for
 * the memory, or too fast, is stored narrower and made wide again behind it. Not one as high as the
 * panel with variable refresh On: the blank of the panel's own mode is 9 lines, too short for a
 * start of the reading that is right for every frame length. It stays upright
 */
#define DISP_RATE_PART 8u /* both line rates in units of so many a second, for 16 bits */

/*
 * so many are fast enough for a picture with bars: it is written and read at the same time. The
 * sum of both rates stands where the columns go: XDATA is full
 */
static void disp_bars_columns(void)
{
	LDIV.n = disp.dec.lr_hz / DISP_RATE_PART * disp.plan.height;
	LDIV.d = disp.plan.win_h;
	long_div_far();
	disp.up.size[SCALE_H] = (uint16_t)LDIV.q + 1u;
	LDIV.n = disp.in.t.pixel_khz * (HZ_PER_KHZ / DISP_RATE_PART);
	LDIV.d = disp.in.t.h_total;
	long_div_far();
	disp.up.size[SCALE_H] += (uint16_t)LDIV.q + 1u;
	LDIV.n = POLICY_OWN_PIXELS_S / DISP_RATE_PART;
	LDIV.d = disp.up.size[SCALE_H];
	long_div_far();
	/* every width is more than all of them where it does not fit 16 bits */
	disp.up.size[SCALE_H] = LDIV.q > UINT16_MAX ? 0u : (uint16_t)LDIV.q;
	disp.up.size[SCALE_H] &= (uint16_t)~(POLICY_OWN_COLUMNS - 1u);
}

static void disp_store_columns(void)
{
	disp.up.size[SCALE_H] = 0u;
	if (disp.dec.own_rate == POLICY_OWN_BARS) {
		disp_bars_columns();
		return;
	}
	if (DISP_OWN()) {
		if (disp.dec.own_rate != POLICY_OWN_ALL)
			disp.up.size[SCALE_H] = (uint16_t)disp.dec.own_rate * POLICY_OWN_COLUMNS;
		return;
	}
	if (scaler_store != SCALER_STORE_TURN || disp.in.field != SVC_FIELD_NONE)
		return;
	if (DISP_FOLLOWS() && disp.plan.height >= disp.geom.height)
		return;
	LDIV.n = DISP_TURN_PITCHES;
	LDIV.d = disp.plan.height;
	long_div_far();
	disp.up.size[SCALE_H] = (uint16_t)LDIV.q * DISP_TURN_PITCH_PIXELS;
	LDIV.n = DISP_TURN_PIXELS_MS * disp.in.t.h_total;
	LDIV.d = disp.in.t.pixel_khz;
	long_div_far();
	if (LDIV.q < disp.up.size[SCALE_H])
		disp.up.size[SCALE_H] = (uint16_t)LDIV.q;
	/* as the columns of a rate of the panel's own: every width that was measured */
	disp.up.size[SCALE_H] &= (uint16_t)~(POLICY_OWN_COLUMNS - 1u);
}
#else
#define disp_fields_plan()   ((void)0)
#define disp_store_columns() ((void)0)
#endif

/*
 * the scaling of the held plan: both passes from the captured size to the window (lib/disp_plan
 * disp_scale_plan; at 1:1 every axis bypasses both passes, seq/disp_bypass.tsv, else
 * seq/disp_scale.tsv)
 */
static uint8_t disp_scaling(void)
{
	uint8_t err;

	disp.sz.in[SCALE_H] = disp.plan.width;
	disp.sz.in[SCALE_V] = disp.plan.height;
	disp.sz.out[SCALE_H] = disp.plan.win_w;
	disp.sz.out[SCALE_V] = disp.plan.win_h;
	disp_store_columns();
	err = disp_scale_plan(&disp.sz, &disp.down, &disp.up);
	if (err != E_OK)
		return err;
	/* bob: the field offset in the V phase, then the compensation (design:interlace) */
	if (POLICY_BOB && disp.in.field != SVC_FIELD_NONE) {
		if (!disp_scale_bob(&disp.up))
			return E_POLICY; /* the policy never plans a field without V scale-up */
	}
	SCALER_DEEP_SET(DISP_IN_DEEP());
	scaler_scaling(&disp.down, &disp.up);
	if (POLICY_BOB)
		scaler_field(disp_field_mode());
	disp_hr_scale(&disp.down, &disp.up);
	disp_fields_plan();
	return E_OK;
}

#if SILMA_FRAMEMEM
/*
 * The display V sync of a picture with bars above and below (DISP_BARS()), in whole input lines
 * behind the input's. The panel's lines go on during a bar, so the picture is read in less time
 * than it is written: the reading may not reach the last lines before they are there, and what the
 * display side holds ahead counts to it. Nor may the V sync come before the first lines are
 * written, the display side reads those there. Both are times from the input's V sync that no
 * length of the V blank changes (design:vrr)
 */
#define DISP_BARS_FIFO  10240u /* pixels the display side holds, and a quarter */
#define DISP_BARS_LINES 8u     /* input lines on top of that */
#define DISP_BARS_FIRST 5u     /* 4 on top of DISP_TURN_AHEAD, and one */

static void disp_bars_sync(void)
{
	disp.plan.dv_shift = 0u;
	/* the picture's end at the display, behind its V sync; no locals: XDATA is full */
	LDIV.n = (uint32_t)disp.in.t.v_total * (disp.plan.disp_v_start + disp.plan.win_h);
	LDIV.d = disp.plan.dv_total;
	long_div_far();
	/* the last line and the first one, the measured start is a line early */
	LDIV.n = disp.plan.cap_v_start + 1u + disp.plan.height + DISP_BARS_LINES;
	LDIV.n += DISP_BARS_FIFO / disp.plan.width;
	LDIV.d = disp.plan.cap_v_start + 1u + DISP_BARS_FIRST;
	LDIV.d += DISP_TURN_AHEAD / disp.plan.width;
	if (LDIV.n > LDIV.d + LDIV.q)
		LDIV.d = LDIV.n - LDIV.q;
	disp.sync_clocks = LDIV.d * disp.in.t.h_total;
}
#else
#define disp_bars_sync() ((void)0)
#endif

#if SILMA_VRR
/*
 * the held plan's sync delay into sync_clocks; disp_sync_delay() moves the capture start of a short
 * blank: each time from where the plan had it
 */
static void disp_sync_calc(void)
{
	disp.plan.cap_v_start = disp.in.w.v_start + disp.dec.cap_y;
	if (DISP_OWN()) { /* the display starts its frames by itself */
		disp.sync_clocks = 0u;
		disp.plan.dv_shift = disp.plan.win_h < panel.v_active ? SCALER_STORE_LOWER :
									SCALER_STORE_LATER;
		return;
	}
	if (DISP_BARS()) {
		disp_bars_sync();
		return;
	}
	disp.sync_clocks = disp_sync_delay(&disp.plan, &disp.in.t, &disp.geom);
}
#else
/*
 * The input's V sync comes right before the picture then, by half a picture FIFO (128 clocks at 16
 * bits a component to 256 at 8 bits), and the line buffer takes no picture whose first pixel is
 * captured before the display V sync. So that one comes FOLLOW_CLOCKS after the input's in every
 * mode, and the line buffer's latency is the window's start after it, whole display lines: as near
 * FOLLOW_LINES / FOLLOW_PARTS input lines as they go. right at 80 and 144
 * clocks, not at 272; and at 2.1 to 2.8 input lines in every mode
 */
#define FOLLOW_CLOCKS 80u
#define FOLLOW_LINES  26u /* in 1 / FOLLOW_PARTS */
#define FOLLOW_PARTS  10u
/* the sums below stay in 16 bits up to a panel of 1733 lines */
STATIC_ASSERT(UINT16_MAX / FOLLOW_PARTS >= POLICY_IN_CAP_H_MAX,
	      "disp_sync_calc() counts in 16 bits");

static void disp_sync_calc(void)
{
	uint16_t v;

	/* disp_sync_delay() moves it for a short blank: each time from where the plan had it */
	disp.plan.cap_v_start = disp.in.w.v_start + disp.dec.cap_y;
	if (!DISP_FOLLOWS()) {
		disp.sync_clocks = disp_sync_delay(&disp.plan, &disp.in.t, &disp.geom);
		return;
	}
	/* the picture's first line itself: a V sync delay has no effect then */
	disp.plan.cap_v_start++;
	v = disp.plan.height * FOLLOW_PARTS;
	v = (disp.plan.win_h * FOLLOW_LINES + (v >> 1)) / v;
	disp.plan.dv_shift = v - disp.plan.disp_v_start;
	disp.sync_clocks = FOLLOW_CLOCKS;
}
#endif

/*
 * the scaler part of the set-up of the held plan: capture, scaling, the sync delay of
 * disp_sync_calc(), totals
 */
static uint8_t disp_scaler_setup(void)
{
	uint8_t err;

	disp_capture();
	err = disp_scaling();
	if (err == E_OK)
		err = scaler_sync_delay(disp.sync_clocks);
	if (err != E_OK)
		disp.sync_clocks = 0u;
	disp_timing();
	disp.setup_stale = false;
	return err;
}

/* DS_SETUP: everything at the free run, then the clock of the plan; the stream stays valid */
static void disp_setup(void)
{
	uint8_t err;

	disp_go(DS_SETUP, E_OK);
	disp_hold_black();
	err = disp_scaler_setup(); /* sync delay: the pass before (disp_on_plan()) */
	disp_hr_plan(&disp.plan);
	LDIV.n = disp.plan.dclk_hz; /* kHz by the long division (lib/long_div.h) */
	LDIV.d = HZ_PER_KHZ;
	long_div_far();
	if (CHIP_DPLL_STEPS && err == E_OK) {
		disp_clock_plan(LDIV.q); /* first: disp_stream() works in the arena of LDIV */
		/* the stream now: the panel service writes it when the clock is back */
		disp_stream(&disp.plan, &disp.link, &svc_stream.s);
		k_post(SVC_DISP, EV_DISP_PLAN); /* disp_clock_run() goes on */
		return;
	}
	if (err == E_OK && dpll_set_khz_step(LDIV.q) != STEP_DONE)
		err = E_PLAN_DPLL;
	disp_hr_dpll(dpll_code());
	if (err != E_OK) {
		disp.planned = false;
		disp_go(DS_HOLD, err);
		return;
	}
	disp.fine_due = true;
	disp_stream_post();
}

#if CHIP_DPLL_STEPS
/*
 * EV_DISP_PLAN on a chip with CHIP_DPLL_STEPS: the display clock, one step at a time beside the
 * states, so that a loss or a new timing never leaves the panel without one. A clock that came
 * after its state had gone still needs its stream on the link; the state that comes next asks for
 * its own.
 */
static void disp_clock_run(void)
{
	uint8_t end = disp_clock_step();

	if (end == CLOCK_REST)
		return;
	k_post(SVC_DISP, EV_DISP_PLAN); /* another clock may wait */
	if (end == CLOCK_BUSY)
		return;
	svc_stream.gap = false; /* the panel service may put the frames back */
	(void)scaler_crc_start(SCALER_CRC_DISPLAY);
	if (end == CLOCK_BOOT) {
		scaler_stages_off(); /* the display side has its clock for the first time */
		scaler_background_colour(DISP_BOOT_BG, DISP_BOOT_BG, DISP_BOOT_BG);
		k_post(SVC_PANEL, EV_STEP);
		return;
	}
	disp_hr_dpll(dpll_code());
	if (disp.state != DS_SETUP) {
		k_post(SVC_PANEL, EV_DISP_STREAM);
		return;
	}
	if (disp_clock_busy()) /* a newer plan was set up meanwhile: its clock is next */
		return;
	if (end == CLOCK_FAIL) {
		disp.planned = false;
		disp_go(DS_HOLD, E_PLAN_DPLL);
		return;
	}
	disp.fine_due = true;
	disp_stream_post();
}
#else
#define disp_clock_run() ((void)0)
#endif

static void disp_on_timing(void); /* below: a new plan of the held input (aspect setting) */

/*
 * DS_ACTIVE entry: free-run total of the picture, watchdog armed, double buffers, background off
 * (kept forced while the source AV mute is on)
 */
static void disp_show(void)
{
	/* an aspect setting that came during the set-up, park or hold: that plan is not shown */
	if (disp.aspect_due) {
		disp_on_timing();
		return;
	}
	scaler_free_run_total(disp.plan.fr_dv_active);
	svc_disp_pic_show(); /* range, sharpness, contrast, dither: before the watchdog is armed */
	scaler_watchdog_arm();
	scaler_double_buffer(true);
	/* a source still in AV mute stays black after a park or tune (svc_in.avmute) */
	scaler_background(svc_in.avmute);
	disp.tries = 0u;
	disp_go(DS_ACTIVE, E_OK);
	disp_hr_time(HR_DISP_T_SHOW);
	disp_hr_black(svc_in.avmute); /* HR2 black_ms closes unless muted (DEBUG hook) */
	disp_hr_crc_arm();
	k_post(SVC_PANEL, EV_DISP_SHOW);
	if (disp.card_due) /* a new lock or mode change; glitch and tune re-shows post no card */
		k_post(SVC_OSD, EV_OSD_SIGNAL);
	disp.card_due = false;
	svc_input_armed(); /* fault flags count as glitch triggers from now on */
	k_timer_start(TMR_DISP, DISP_MON_MS);
}

#if SILMA_FRAMEMEM
/*
 * the picture into the memory. The entry cuts a frame wherever it stands, and what is left of it
 * raises the FIFO flags again after a clear: the frames of one wait go by
 * before the clean ones are counted
 */
static uint8_t disp_store_in(void)
{
	uint8_t in = 0u;

	if (scaler_store_lead != 0u) {
		disp_store_misses = 0u; /* it is there, and clean */
		return 0u;
	}
	/* an interlaced picture that was not clean there so many times stays in the line buffer */
	if (disp_store_misses >= DISP_STORE_MISSES)
		return 0u;
	/* before the entry: the display side reads ahead there */
	if (DISP_BARS()) /* never turned (POLICY_STORE_TURN) */
		in = SCALER_STORE_PLACED;
	else if (scaler_store == SCALER_STORE_TURN && disp.in.field == SVC_FIELD_NONE)
		in = disp_turn_delay();
	in = scaler_store_in(in);
	if (in == 0u && scaler_store == SCALER_STORE_TURN)
		(void)scaler_sync_delay(disp.sync_clocks);
	/* longer lines have no other place: upright then, or without the setting */
	if (in == 0u && DISP_LINES())
		in = scaler_store_in(SCALER_STORE_MUST);
	if (in == 1u) {
		disp_store_cut = 1u;
		disp_frames_start();
		return 1u;
	}
	disp_store_misses = 0u; /* it is clean where it is going to stay */
	return 0u;
}

/* the frames behind the entry are over: true when the clean ones have started now */
static uint8_t disp_store_settled(void)
{
	if (disp_store_cut == 0u)
		return 0u;
	disp_store_cut = 0u;
	disp_clean_wait();
	return 1u;
}

/*
 * a picture that is not clean through the memory goes back to the line buffer, true then: it is
 * tuned there and enters again, or stays after DISP_STORE_MISSES entries in a row. A plan that
 * needs the memory has no other place: the hold tries it again. The next input is turned again (a
 * setting), the bench's plain path stays off
 */
static uint8_t disp_store_off(void)
{
	if (disp_store_out() == 0u)
		return 0u;
	if (++disp_store_misses < DISP_STORE_MISSES)
		return 1u;
	/* a picture that had the panel's bars there is planned for the line buffer now, without */
	if (disp.dec.own_rate == POLICY_OWN_BARS) {
		disp_store_misses = DISP_STORE_NO_BARS;
		k_post(SVC_DISP, EV_DISP_ASPECT);
		return 1u;
	}
	if (disp.dec.own_rate != 0u) {
		disp_store_misses = 0u;
		return 0u;
	}
	if (disp.in.field == SVC_FIELD_NONE && scaler_store != SCALER_STORE_TURN) {
		scaler_store = 0u;
		disp_store_misses = 0u;
	}
	return 1u;
}

/*
 * the faults of the wait that is over: a plan with longer lines is in the line buffer until its
 * clock is tuned, and the line buffer's faults say nothing about it
 */
static uint8_t disp_wait_faults(void)
{
	if (DISP_LINES() && scaler_store_lead == 0u)
		return SCALER_FAULT_NONE;
	return scaler_faults();
}
#else
#define disp_store_in()      0u
#define disp_store_settled() 0u
#define disp_store_off()     0u
#define disp_wait_faults()   scaler_faults()
#endif

/*
 * EV_TIMER in DS_TUNE: the frames are over; a frame seen and no fault = clean. A glitch return
 * clears the faults again while tries are left (design:glitch-return, reference build glitch
 * ride-through step), then the hold retry runs the same-plan fast path
 */
static void disp_tune_end(void)
{
	uint8_t faults;

	if (disp.fine_due) { /* the region counts are over: fine tune, then the clean frames */
		disp_fine();
		disp_clean_wait();
		return;
	}
	if (disp_store_settled())
		return;
	faults = disp_wait_faults();
	disp_hr_faults(faults);
	/* the panel's CRC copy clears the DVS event too: counted frame starts are enough */
	if (disp.starts != 0u && !scaler_dvs_seen()) {
		disp_hold_retry(E_DVS);
	} else if (faults != SCALER_FAULT_NONE && disp_store_off()) {
		disp_tune();
	} else if (faults != SCALER_FAULT_NONE && disp.tries) {
		disp.tries--;
		disp_tune();
	} else if (faults != SCALER_FAULT_NONE) {
		disp_hold_retry(E_FIFO);
	} else if (disp_store_in() == 0u) {
		disp_show();
	}
}

/* EV_TIMER in DS_ACTIVE: faults and watchdog trips; a trip runs the fast path again */
static void disp_monitor(void)
{
	disp_hr_faults(scaler_faults());
	disp_hr_crc_copy();
	if (scaler_watchdog_tripped()) {
		disp_hr_inc(HR_DISP_TRIPS);
		disp_hold_black();
		disp_tune();
		return;
	}
	k_timer_start(TMR_DISP, DISP_MON_MS);
}

/*
 * the same plan again, without a DPLL or stream write; a stale set-up is written first.
 * After EV_IN_LOST the receiver has run its active-window measure (seq/rx_measure.tsv
 * steps 35-47, key P00.1E and the auto function), which shares the capture path.
 * (b1b5_offon_ff, HR disp_tunes 10, faults 0x01 FIFO on every tune after the
 * re-measure; the hold retry without a re-measure returned 10 of 10 in beta-1). A FIFO hold is
 * stale too: (N60 quiet, key P00.02 fault flags: HOLD E_FIFO for ~4 min,
 * disp_tunes 20 -> 255 on hold retries without the set-up; only a return with the set-up brought
 * the picture back)
 */
static void disp_retune(void)
{
	uint8_t err = E_OK;

	if (disp.setup_stale) {
		disp_sync_calc();
		err = disp_scaler_setup();
	}
	if (err != E_OK) {
		disp.planned = false;
		disp_go(DS_HOLD, err);
		return;
	}
	disp_tune();
}

/* EV_IN_TIMING of the held plan after a loss: black, then the same plan again (disp_retune()) */
static void disp_return(void)
{
	disp_hr_inc(HR_DISP_RETURNS);
	disp_hr_time(HR_DISP_T_BACK);
	disp_hold_black();
	disp_retune();
}

static void disp_on_lost(void);

#if SILMA_VRR
/*
 * design:vrr, for a new lock on the held timing: 1 = the plan is not the one of this lock. The
 * follow came on or went off since (the watchdog of a fixed rate trips 65 lines past its V total,
 * the free run of a followed picture is shorter than its watchdog), or the
 * source's own syncs stand elsewhere before the picture. With made syncs the start is the blank's
 */
static uint8_t disp_vary_moved(void)
{
	if (DISP_OWN()) /* it does not follow, whatever the source does */
		return 0u;
	if (svc_vrr_open() == 0u) {
		if (disp.plan.fr_dv_active < disp.plan.wd_dv_total)
			return 1u;
		return 0u;
	}
	if (disp.plan.fr_dv_active > disp.plan.wd_dv_total)
		return 1u;
	if (svc_in.w.h_start != disp.in.w.h_start)
		return 1u;
	if (svc_in.w.v_start != disp.in.w.v_start)
		return 1u;
	return 0u;
}
#else
/* the same for the DP input: 1 = the follow came on or went off, its made syncs are fixed numbers
 */
static uint8_t disp_vary_moved(void)
{
	uint8_t open = svc_vrr_open();

	if (!DISP_FOLLOWS())
		return open;
	return open == 0u ? 1u : 0u;
}
#endif

/*
 * EV_IN_TIMING: the same timing at the same line rate (and the same AVI picture aspect,
 * design:aspect, and the same depth, SVC_IN_DEPTH_SAME()) returns without a DPLL or stream write
 * (fast path); another one is a stream update: new plan, DPLL in place, stream, no link training
 * (design:boot-fast-path, design:rx-rules state never-write). N30 and N60 differ
 * only in the line rate, so video_timing_same() alone took the fast path on a rate change
 */
static void disp_on_timing(void)
{
	/*
	 * the DP receiver refused the input: black, and the card with its reason, no plan. Asked
	 * first: the timing may be the held one, now on a link too slow for it
	 */
	if (svc_input_refused(&disp.dec) != 0u) {
		disp_on_lost();
		disp.planned = false;
		disp.aspect_due = false;
		(void)disp_plan_in(E_POLICY);
		return;
	}
	/* planned read where used, not kept: a bool local took internal RAM (DEBUG LAB link) */
	if (disp.state == DS_HOLD && disp.planned && !disp.aspect_due &&
	    disp.in.pic_aspect == svc_in.pic_aspect && SVC_IN_DEPTH_SAME(disp.in, svc_in) &&
	    video_timing_same_rate(&svc_in.t, &disp.in.t) && disp_vary_moved() == 0u) {
		disp_vary_totals(); /* the window is the plan's again */
		disp_return();
		return;
	}
	if (disp.planned)
		disp_hr_inc(HR_DISP_UPDATES);
	disp_plan_begin();
}

/*
 * EV_DISP_PLAN: the next step of the decision of DS_PLAN; after its end the plan, the sync delay
 * and the set-up, each in a pass of its own (design:mode-policy cost: one long service event each;
 * the delay's long divisions took 1.4 of the set-up's 4.6 ms, emu2 release N30). After a loss
 * (state) nothing; a new timing has started a new decision. E_ORDER (another decision or another
 * work arena user changed its values: the numbers of a DP stream, the updater) starts it again. A
 * refusal holds at once.
 */
static void disp_on_plan(void)
{
	uint8_t err;

	disp_clock_run();
	if (disp.state != DS_PLAN)
		return;
	svc_dp_long();
	if (disp.planned) {
		if (disp.plan_due) {
			disp_sync_calc();
			disp.plan_due = false;
			k_post(SVC_DISP, EV_DISP_PLAN);
			return;
		}
		disp_setup();
		return;
	}
	if (disp.plan_due) {
		if (!disp_plan_in(E_OK))
			return;
	} else {
		err = mode_policy_step(&disp.dec);
		if (err == E_ORDER) {
			disp_plan_begin();
			return;
		}
		if (err == E_OK) {
			disp.plan_due = true;
		} else if (err != POLICY_MORE) {
			(void)disp_plan_in(err);
			return;
		}
	}
	k_post(SVC_DISP, EV_DISP_PLAN);
}

/*
 * EV_IN_TIMING of the receiver: a new lock or a mode change, the only source of the signal card
 * (spec/osd/STYLE.md "Signal card"); a panel recovery (disp_on_video) or a glitch return does not
 * set it
 */
static void disp_on_new_timing(void)
{
	disp.card_due = true;
	disp_on_timing();
}

/*
 * EV_PNL_VIDEO: the panel's video runs again. A plan whose stream it refused (DS_HOLD E_STREAM,
 * planned false) had no exit: the receiver stays locked and sends no new EV_IN_TIMING. A C5 03
 * with the source on lets the receiver lock before the panel's video-on sequence; the plan's stream
 * then gets E_STREAM and the display stays black (seq/edptx_stream.tsv step 15: a
 * refused stream gets one recovery, run 20261211T120414 b1b1_active:
 * DS_HOLD 0x23, rx LOCKED E_OK, P0_28 = A3). svc_in still holds the locked timing: EV_IN_LOST
 * clears disp.err to E_OK, a new decision leaves DS_HOLD. So in DS_HOLD E_STREAM the set-up of
 * the refused plan is in place and only its stream is due (seq/disp_stream_update.tsv step
 * 16), unless a panel bring-up wrote its boot timing and clock since (setup_stale: the whole plan
 * again, as before). A cold boot measures the input before the panel's video (panel VCC at T6;
 * the boot timing and clock run at ~60 ms), and the whole plan again cost ~45 ms there
 * (bl-166 N30 release, measure 614 ms, video 743, frame sync 792).
 */
static void disp_on_video(void)
{
	if (disp.state != DS_HOLD || disp.err != E_STREAM)
		return;
	if (disp.setup_stale) {
		disp_on_timing();
		return;
	}
	disp.planned = true;
	disp_stream_post();
}

/*
 * EV_PNL_STREAM_OK: the answer in DS_STREAM; a late one after the DISP_STREAM_MS wait (DS_HOLD
 * E_STREAM) that says the panel took the stream sets the plan up again like EV_PNL_VIDEO, so
 * the hold always ends when the panel can take a stream (a refusal ends at the next PS_VIDEO
 * entry, a late acceptance here). See seq/disp_stream_update.tsv step 16;
 * (see k_timer_start: a wait that expired before the panel answered left DS_HOLD
 * E_STREAM with the panel in PS_VIDEO)
 */
static void disp_on_stream_ok(void)
{
	if (disp.state == DS_STREAM)
		disp_stream_end();
	else if (svc_stream.err == E_OK)
		disp_on_video();
}

/* EV_IN_GLITCH / EV_IN_QUIET: park black (no PHY, DPLL, geometry or stream write) */
static void disp_on_glitch(uint8_t state)
{
	if (disp.state != DS_ACTIVE && disp.state != DS_TUNE)
		return;
	disp_hold_black();
	disp_hr_black(true); /* every park opens the HR2 black period (DEBUG hook) */
	disp_go(state, E_OK);
}

/*
 * EV_IN_AVMUTE, the source AV mute started or ended (svc_in.avmute; the AV mute rows of
 * seq/rx_pkt_watch.tsv): the background only. In the other states the picture is not shown;
 * disp_show() takes svc_in.avmute when it shows it.
 */
static void disp_on_avmute(void)
{
	if (disp.state != DS_ACTIVE)
		return;
	scaler_background(svc_in.avmute);
	disp_hr_black(svc_in.avmute);
}

/*
 * EV_IN_RESUME / EV_IN_SHOW: stored plan again, frame sync, clean frames (design:glitch-return). A
 * picture that a tune showed before the receiver's return (the park came in DS_HOLD) stays: its
 * arm found the receiver outside RXS_LOCKED, so it is armed again here
 */
static void disp_on_resume(void)
{
	if (disp.state == DS_ACTIVE)
		svc_input_armed();
	if (disp.state != DS_GLITCH && disp.state != DS_QUIET)
		return;
	disp_hr_inc(HR_DISP_RETURNS);
	disp_hr_time(HR_DISP_T_BACK);
	disp.tries = GLITCH_CLEAN_TRIES;
	disp_tune();
}

/* EV_IN_LOST: black at once, plan, DPLL, display totals and stream unchanged, backlight on */
static void disp_on_lost(void)
{
	disp.err = E_OK; /* no tune retry after a real loss: the return is EV_IN_TIMING */
	disp.setup_stale = true;
	disp.sync_clocks = 0u; /* the info page shows no delay without a picture */
	/*
	 * the panel's answer to a new stream is not awaited any more, or a plan was not set up yet:
	 * the return plans again
	 */
	if (disp.state == DS_STREAM || disp.state == DS_PLAN)
		disp.planned = false;
	if (CHIP_DPLL_STEPS && disp.state == DS_SETUP) /* the same: its clock is on the way */
		disp.planned = false;
	if (disp.state == DS_FREERUN || disp.state == DS_HOLD)
		return;
	disp_hold_black();
	disp_hr_inc(HR_DISP_LOSSES);
	disp_hr_time(HR_DISP_T_LOSS);
	disp_go(DS_HOLD, E_OK);
}

/* EV_TIMER: the frame wait of the state is over */
static void disp_on_timer(void)
{
	if (disp.state == DS_STREAM)
		disp_stream_end();
	else if (disp.state == DS_TUNE && disp_frames_over())
		disp_tune_end();
	else if (disp.state == DS_ACTIVE)
		disp_monitor();
	else if (disp.state == DS_HOLD && disp.err != E_OK && disp.planned) /* disp_hold_retry() */
		disp_retune();
	else if (disp.state == DS_HOLD && disp.err == E_POLICY)
		disp_refused_card();
}

/*
 * The receiver events (svc_hdmi): a new timing, the loss, the glitch class and the level-2 re-set
 * of the link-quality monitor park and return the picture (design:link-watch, design:glitch).
 * EV_IN_STABLE needs nothing: free run and hold already show the background.
 */
static void disp_on_input(uint8_t ev)
{
	if (svc_panel_none() != 0u)
		return;
	if (ev == EV_IN_AVMUTE)
		disp_on_avmute();
	else if (ev == EV_IN_TIMING)
		disp_on_new_timing();
	else if (ev == EV_IN_LOST)
		disp_on_lost();
	else if (ev == EV_IN_GLITCH && svc_input_glitch_old() == 0u)
		disp_on_glitch(DS_GLITCH);
	else if (ev == EV_IN_QUIET)
		disp_on_glitch(DS_QUIET);
	else if (ev == EV_IN_RESUME || ev == EV_IN_SHOW)
		disp_on_resume();
}

/*
 * EV_DISP_ASPECT (design:aspect): a shown or tuning picture is planned again now from the held
 * input timing through the stream-update path of disp_on_timing() (DPLL in place, stream, no link
 * training, the receiver untouched); a plan in set-up, parked or held is planned again before it
 * is shown (disp_show()) or at its return (the fast path is closed); a plan that failed in a
 * hold with the input still locked (err set; a loss clears it) is tried again with the new
 * setting; without a plan the next timing takes the setting
 */
static void disp_on_aspect(void)
{
	if (disp.state == DS_PLAN) { /* decision steps or a plan not set up: again, new setting */
		disp.planned = false;
		disp_on_timing();
		return;
	}
	/*
	 * a plan the last setting could not make, or one that failed and is tried again and again
	 * (disp_hold_retry()): the locked input sends no new timing
	 */
	if (disp.state == DS_HOLD && disp.err != E_OK) {
		disp.planned = false;
		disp_on_timing();
		return;
	}
	if (!disp.planned)
		return;
	if (disp.state == DS_ACTIVE || disp.state == DS_TUNE) {
		disp_on_timing();
		return;
	}
	disp.aspect_due = true;
}

uint8_t svc_disp_aspect_set(uint8_t id) BANKED
{
	if (id >= POLICY_ASPECT_COUNT)
		return E_ARG;
	if (id != svc_disp_aspect()) {
		disp.aspect_set = (uint8_t)(id + 1u);
		k_post(SVC_DISP, EV_DISP_ASPECT);
	}
	return E_OK;
}

/*
 * No EV_START reaches the display service at boot (kernel/init.c), so the zero of the cleared
 * memory stands for the default: aspect_emu.py k1080c planned Full while
 * the setting was kept in a byte that only EV_START set
 */
uint8_t svc_disp_aspect(void) BANKED
{
	if (!disp.aspect_set)
		return POLICY_ASPECT_DEFAULT;
	return (uint8_t)(disp.aspect_set - 1u);
}

bool svc_disp_shown(void) BANKED
{
	return disp.state == DS_ACTIVE;
}

uint32_t svc_disp_sync_clocks(void) BANKED
{
	return disp.sync_clocks;
}

const struct mode_decision XDATA *svc_disp_refusal(void) BANKED
{
	return &disp.dec;
}

bool svc_disp_refused(void) BANKED
{
	return disp.err == E_POLICY;
}

#if SILMA_FRAMEMEM
bool svc_disp_undecided(void) BANKED
{
	/*
	 * an interlaced picture that was planned before goes into the memory by a new plan only; a
	 * picture with a border on all four sides may be one that a long V blank made small
	 */
	if (disp.dec.win_h < panel.v_active && disp.dec.win_w < panel.h_active)
		return true;
	/* and one of another shape than the source's has none, but would out of the memory */
	if (disp.dec.meas != 0u)
		return true;
	return disp.err == E_POLICY || disp.state == DS_PLAN || disp.in.field != SVC_FIELD_NONE;
}
#endif

bool svc_disp_oor_card(void) BANKED
{
	/* an input the display path refused has its own card and facts (DP builds) */
	if (disp.err != E_OK || !svc_panel_bl_lit())
		return false;
	disp.dec.reason = POLICY_REASON_BAND;
	disp.dec.unit = POLICY_UNIT_NONE;
	k_post(SVC_OSD, EV_OSD_UNSUPP);
	return true;
}

/**
 * svc_disp_run() - event entry of the display path service
 * @ev: EV_START, EV_TIMER, EV_DISP_BOOT_TIMING / _CLOCK (panel boot, answered with EV_STEP),
 *      EV_IN_STABLE, EV_IN_TIMING, EV_IN_LOST, EV_IN_GLITCH / _RESUME, EV_IN_QUIET / _SHOW,
 *      EV_IN_AVMUTE (receiver; kernel/k.h), EV_PNL_STREAM_OK, EV_PNL_VIDEO (panel),
 *      EV_DISP_ASPECT (svc_disp_aspect_set()), EV_DISP_PLAN (its own: the next decision step)
 *
 * Context: main (kernel dispatch); no wait, every frame wait is the timer TMR_DISP.
 */
void svc_disp_run(uint8_t ev) BANKED
{
	switch (ev) {
	case EV_START:
		disp.planned = false;
		disp.card_due = false;
		disp.aspect_due = false;
		disp_go(DS_FREERUN, E_OK);
		break;
	case EV_DISP_BOOT_TIMING:
		scaler_display_init();   /* display free run, after the AUX init, before the CMU */
		disp.setup_stale = true; /* and the DPLL next: a held plan's set-up is gone */
		if (CHIP_DPLL_STEPS && disp.state == DS_SETUP) {
			disp.planned = false; /* a plan that waits for its clock: at EV_PNL_VIDEO */
			disp_go(DS_HOLD, E_STREAM);
		}
		k_post(SVC_PANEL, EV_STEP);
		break;
	case EV_DISP_BOOT_CLOCK:
		disp_boot_clock();     /* the DPLL off and on at the panel clock */
		if (CHIP_DPLL_STEPS) { /* disp_clock_run() makes the other steps */
			k_post(SVC_DISP, EV_DISP_PLAN);
			break;
		}
		/* then the black background and the display CRC restart */
		scaler_background_colour(DISP_BOOT_BG, DISP_BOOT_BG, DISP_BOOT_BG);
		(void)scaler_crc_start(SCALER_CRC_DISPLAY);
		k_post(SVC_PANEL, EV_STEP);
		break;
	case EV_PNL_STREAM_OK:
		disp_on_stream_ok();
		break;
	case EV_PNL_VIDEO:
		disp_on_video();
		break;
	case EV_DISP_ASPECT:
		disp_on_aspect();
		break;
	case EV_DISP_PLAN:
		disp_on_plan();
		break;
	case EV_TIMER:
		disp_on_timer();
		break;
	default: /* EV_IN_*: the receiver events */
		disp_on_input(ev);
		break;
	}
}
