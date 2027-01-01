// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Input service of the images with an input beside HDMI: the DP receiver (make DP=1; M4 beta-1
 * plan, decision 5), the analog input (VGA=1, for the emulator only so far) or both. It is the one
 * owner of the display feed, of the receive path that HDMI and DP share, and of the scaler's
 * capture input and measure, which all of them share. The
 * HDMI receiver (svc/svc_hdmi.c, svc/svc_hdmi_glitch.c), the DP receiver (svc/svc_dp.c) and the
 * analog input (svc/svc_vga.c) publish into their own copies (svc_in_hdmi, svc_in_dp, svc_in_vga)
 * and hand their events here; this service
 * copies the shown input's timing into svc_in and passes its events to the display path
 * (SVC_DISP), and the display path's EV_DISP_ARMED back to the shown input. Other builds keep
 * svc_hdmi -> svc_disp direct (the hooks of svc/svc.h are macros there), so the HDMI images stay
 * as they are until a bench run proves a changed HDMI path (plan, decision 5).
 *
 * Input select (plan, decision 4 and part 4; spec/dp/README.md "Input select"): SVC_INPUT_HDMI and
 * SVC_INPUT_DP show only that input; SVC_INPUT_AUTO (the default) shows the input that
 * reached an accepted description last: a DP source that trains takes the feed over a shown HDMI
 * input (the training takes the shared receive path, so the HDMI picture could not stay), and the
 * held HDMI timing is shown again when the DP input is lost. The other input's events are held and
 * its last published timing is kept. A request (svc_input_select(), or the debug command C5 40 s
 * of the DP build through k_in_req) is taken at the next pass.
 *
 * The analog input (spec/vga/README.md "Which input is shown") needs the capture input to be
 * measured at all, so with auto it is shown when nothing else is: it waits while the HDMI receiver
 * works on a source and HDMI_GONE_MS longer, and while a DP picture is shown, and it keeps the
 * capture input until its signal is lost or refused. To HDMI it does not give way: an HDMI source
 * waits before its measure (SVC_PATH_DP: the path is not its own) and measures anew after it
 * (SVC_PATH_ANEW). To DP it does, as a shown HDMI input: a DP source trains beside it, for it takes
 * nothing the analog input needs, and once the link is trained the analog picture parks and leaves
 * the capture input to the stream; without a stream it is set up again. The bar below holds for it
 * as for an HDMI source.
 *
 * Receive path owner (ip/dp_rx link_take()): the DP input may take the path when it is selected,
 * or in auto unless the DP input was lost, refused or without a stream on its trained link
 * (svc/svc_dp.c DP_STREAM_MS) since its last accepted description and the
 * HDMI input is shown or its receiver works on a source (locked and verified, its measure begins,
 * svc_input_hdmi_path(), until its loss restart or an input outside the mode list,
 * svc_input_hdmi_idle()): such a DP source would
 * train again at once and take the path back from the HDMI picture (the ping-pong of the m4-9c
 * review), or keep the path a refused training took from an HDMI source that waits to be measured
 * (the m4-9d review). That bar ends with an accepted DP description, a new
 * USB-C plug-in (svc_input_dp_plug()) or another select; with no HDMI source the DP input may take
 * the path in spite of it. The HDMI receiver finds, locks and verifies a source while the path is
 * DP, but its clock detector alone proves none: on the DP path it counts a clock of its own when
 * no source is there. When the path becomes
 * the DP input's while its link is not up, svc_input_dp_retrain() tells the DP receiver to make its
 * source train again (a link that failed without the path does not come back by itself).
 *
 * Power and LED (spec/power/power.md "Two inputs" D1-D4): the HDMI receiver keeps the power
 * saving decision (its no-signal time); svc_input_nosig() tells it that an input is shown (no
 * saving, a saving panel wakes) and when the shown input went (the no-signal time counts from
 * then), svc_input_hdmi_counts() whether its own input may be shown at all (with select DP a
 * locked HDMI source is no signal), and EV_IN_PWR asks it to look at once when an input becomes
 * shown, so a saving panel wakes without waiting for the receiver's next step. EV_LED_ACTIVE /
 * EV_RUN go to the LED for a DP picture and its loss as the HDMI receiver posts them for its own.
 *
 * No timer, no event of its own: the receivers call it in main context.
 */
#include "svc/svc.h"
#include "ip/hdmi_rx/clkdet.h" /* the clock detector verbs */
#include "ip/in/in.h"         /* in_dp_path_*(), in_vga_path_*(), in_dp_status(), in_vga_status() */
#include "ip/osd/osd_tiles.h" /* OSD_PG_INPUT_*: the info / details Input choices */
#include "kernel/dbg_cmd.h"   /* DBG_INPUT_*: the C5 40 argument codes */
#include "kernel/k.h"         /* k_post(), k_now16() */
#include "kernel/kshared.h"   /* k_in_req: the select asked by C5 40 or svc_input_select() */
#include "lib/mode_policy.h"  /* struct mode_decision */
#include "lib/pd.h"           /* pd_sink_dp(): a DP partner is attached */
#include "lib/tmds_rate.h"    /* the detector's tracking window */
#include "lib/xcopy.h"        /* XDATA_COPY */
#include "menu_cfg.h"         /* MENU_VAL_INPUT_SEL_*: the DP menu's Input choices */

#if SILMA_VGA_IN
/* as below, for the analog input: its choice in the menu, its name in the OSD's Input lines */
STATIC_ASSERT(MENU_VAL_INPUT_SEL_AUTO - SVC_INPUT_AUTO == 0u &&
		      MENU_VAL_INPUT_SEL_HDMI - SVC_INPUT_HDMI == 0u &&
		      MENU_VAL_INPUT_SEL_VGA - SVC_INPUT_VGA == 0u,
	      "the menu's choice VGA is its select code");
STATIC_ASSERT(SVC_NAMED_HDMI - OSD_PG_INPUT_HDMI == 0u && SVC_NAMED_VGA - OSD_PG_INPUT_VGA == 0u,
	      "the OSD's name VGA is its named input code");
#endif
#if SILMA_DP
/*
 * the menu's choice index is the select code (svc/svc_menu.c, spec/menu/consumers.tsv input_sel):
 * each choice index minus its select code is 0
 */
STATIC_ASSERT(MENU_VAL_INPUT_SEL_AUTO - SVC_INPUT_AUTO == 0u &&
		      MENU_VAL_INPUT_SEL_HDMI - SVC_INPUT_HDMI == 0u &&
		      MENU_VAL_INPUT_SEL_USB_C - SVC_INPUT_DP == 0u,
	      "menu Input choices are the select codes");
/*
 * svc_input_named() gives the OSD's Input lines' choice index itself (svc/svc_osd_live.c,
 * svc/svc_osd.c; tools/gen_osd_page.py input_name_defs)
 */
STATIC_ASSERT(SVC_NAMED_HDMI - OSD_PG_INPUT_HDMI == 0u && SVC_NAMED_DP - OSD_PG_INPUT_USB_C == 0u,
	      "OSD input names are the named input codes");
/* the debug command's argument is the select code itself (spec/debug_cmds.tsv INPUT_*) */
STATIC_ASSERT(DBG_INPUT_AUTO == SVC_INPUT_AUTO && DBG_INPUT_HDMI == SVC_INPUT_HDMI &&
		      DBG_INPUT_DP == SVC_INPUT_DP,
	      "C5 40 codes are the select codes");
/* the HDMI receiver's path look codes are the DP receiver's (ip/in/in.h) */
STATIC_ASSERT(IN_PATH_HDMI == SVC_PATH_HDMI && IN_PATH_DP == SVC_PATH_DP &&
		      IN_PATH_BACK == SVC_PATH_BACK,
	      "path look codes differ");
#else
/* an image without the DP receiver: the receive path is HDMI's, and no source is at that port */
#define IN_PATH_HDMI          SVC_PATH_HDMI
#define IN_PATH_DP            SVC_PATH_DP
#define in_dp_path_hold(held) ((void)(held))
#define in_dp_path_look()     IN_PATH_HDMI
#define in_dp_status()        IN_ST_NONE
#define pd_sink_dp(pin)       ((void)(pin), PD_DP_OFF)
#define svc_dp_idle()         0u
#define svc_dp_trains()       0u
#define svc_dp_refusal(d)     ((void)(d))
#endif

/*
 * grace of a DP path before a shown HDMI picture parks: one 24 Hz frame, the slowest
 * input the mode list takes (svc_disp's frame time before a timing), so at least one frame of
 * any HDMI input. A fixed time, not the held timing's own frame: that needs 32-bit arithmetic,
 * whose spill temporary does not fit the DEBUG DP image's internal RAM (m4-15).
 */
#define GRACE_MS 42u

/*
 * time a selected DP input with a partner attached has to bring a picture before its select
 * gives way to a held HDMI one (svc_input_nopic()): a source that wakes, trains again or changes
 * its mode takes longer than the no-signal time
 */
#define DP_WAIT_MS 10000u

/*
 * time more for a source that trains when DP_WAIT_MS is over (svc_dp_trains): the path
 * taken then cuts its new link, and a laptop answers that with a lower link rate for every later
 * mode. Its picture comes 0.3 s after its first training write
 *; a source that never gets a link ends here
 */
#define DP_WAIT_MORE_MS 3000u

/*
 * tries of the HDMI receiver in a row that found a clock and no data before a clock on the
 * DP input's path counts as the path's own (svc_input_hdmi_free()): a source that switches its
 * clock on before its data gets more than one
 */
#define FREE_TRIES 3u

/*
 * an HDMI source that changes its mode is away for a moment; the analog input does not take
 * its place for so long
 */
#define HDMI_GONE_MS 3000u

/*
 * with several sources there at the start the HDMI one is shown before the analog one: so
 * long its receiver has to find one before the analog input may take the capture input
 */
#define START_MS 1500u

/*
 * a select takes a digital picture away: it is black before the analog input takes the
 * capture input under it, two frames of 24 Hz
 */
#define PARK_MS 84u

/* struct svc_input_state.grace */
#define GRACE_NONE   0u /* the HDMI receiver's last path look saw the path HDMI */
#define GRACE_RUN    1u /* the path is DP, no park asked yet */
#define GRACE_KEPT   2u /* a park was asked and refused inside the grace */
#define GRACE_PARKED 3u /* a park was asked and granted */

/* shown input */
#define SHOWN_NONE 0u
#define SHOWN_HDMI 1u
#define SHOWN_DP   2u
#define SHOWN_VGA  3u

/* struct svc_input_state.last */
#define LAST_HDMI 0u
#define LAST_DP   1u
#define LAST_VGA  2u

/* the auto bar on the DP input, 0 = none */
#define BAR_ON    1u /* its trainings do not take the receive path */
#define BAR_QUIET 2u /* they do again; its source is asked for one when the HDMI input leaves */

/*
 * the shown input's timing for the display path and the published ones of the other inputs
 * (svc/svc.h; svc_in_hdmi is the HDMI receiver's, svc/svc_hdmi.c)
 */
struct svc_in_timing XDATA svc_in;
#if SILMA_DP
struct svc_in_timing XDATA svc_in_dp;
#endif
#if SILMA_VGA_IN
struct svc_in_timing XDATA svc_in_vga;
#endif

/**
 * struct svc_input_state - the input service
 * @shown: SHOWN_* (the input whose timing is in svc_in and whose events reach the display path)
 * @hdmi_has: the HDMI receiver has a published timing (EV_IN_TIMING / EV_IN_SHOW, no EV_IN_LOST
 *            since), shown or held
 * @hdmi_src: the HDMI receiver works on a source (its measure or deep colour clock began, or a
 *            timing came since its
 *            last svc_input_hdmi_idle()): a barred DP input leaves the receive path to it
 * @lost_due: the shown input went without another one to show (a DP or VGA loss, or a select that
 *            took the shown HDMI input away) and the HDMI receiver has not taken its tick yet
 * @t_lost: tick of that loss
 * @dp_wait: a selected DP input has DP_WAIT_MS from @t_lost (svc_input_nopic())
 * @sel: SVC_INPUT_* in force (a request waits in k_in_req until svc_input_pass() takes it)
 * @dp_has: the DP receiver has a published timing (shown or held)
 * @dp_bar: auto only: the DP input was lost or refused since its last accepted description (BAR_*)
 * @dp_deaf: the bar was lifted once for a source that hears no interrupt (svc_input_dp_deaf()),
 *           since its plug-in or the last select
 * @dp_held: the receive path is held for HDMI (as last told to the DP input)
 * @retrain: the path became the DP input's: its source should train again
 * @moved: the display feed moved (a new plan or another shown input) since the HDMI receiver's
 *         last path look on the HDMI path (svc_input_hdmi_path())
 * @grace: GRACE_* of the DP time the HDMI receiver sees (svc_input_hdmi_park())
 * @t_grace: tick of the first path look that saw the path DP (since the last HDMI loss, timing or
 *           shown picture)
 * @last: LAST_*, the input shown last (HDMI before any)
 * @glitch: the DP or analog input's EV_IN_GLITCH is posted, not taken yet (svc_input_glitch_old())
 * @dp_ref: the DP receiver refused the description in svc_in_dp (svc_input_dp_refused())
 * @no_data: tries of the HDMI receiver in a row that ended on the DP path with a clock and no data
 *           (E_VIDEO, E_CDR), up to FREE_TRIES; 0 again with a verified source
 * @vga_has: the analog input has a description, accepted (its picture has the capture input) or
 *           refused
 * @vga_ref: that is a refused one
 * @vga_own: vga_there() at the last pass
 * @hdmi_out: the analog input had the capture input since the HDMI receiver's last measure
 * @wait: ms from @t_wait on in which the analog input leaves the capture input alone, 0 if none
 * @t_wait: when that began
 */
static struct svc_input_state {
	uint8_t shown;
	uint8_t hdmi_has;
	uint8_t hdmi_src;
	uint8_t lost_due;
	uint16_t t_lost;
	uint8_t dp_wait;
	uint8_t sel;
	uint8_t dp_has;
	uint8_t dp_bar;
	uint8_t dp_deaf;
	uint8_t dp_held;
	uint8_t retrain;
	uint8_t moved;
	uint8_t grace;
	uint16_t t_grace;
	uint8_t last;
	uint8_t glitch;
	uint8_t dp_ref;
	uint8_t no_data;
#if SILMA_VGA_IN
	uint8_t vga_has;
	uint8_t vga_ref;
	uint8_t vga_own;
	uint8_t hdmi_out;
	uint16_t wait;
	uint16_t t_wait;
#endif
} XDATA inp;

#if SILMA_VGA_IN
#define SVC_INPUT_LAST SVC_INPUT_VGA
/* a select this image has an input for */
#define SEL_KNOWN(s) ((s) <= SVC_INPUT_VGA)

/* the analog input's picture or its refused card is shown */
#define VGA_SHOWN (inp.shown == SHOWN_VGA)

/* its picture is shown, or it measures for one: a refused signal needs no capture input */
static uint8_t vga_there(void)
{
	if (inp.vga_ref != 0u)
		return 0u;
	return (inp.shown == SHOWN_VGA || in_vga_path() != 0u) ? 1u : 0u;
}

/* its picture is shown: an HDMI timing does not take its place */
static uint8_t vga_picture(void)
{
	return (inp.shown == SHOWN_VGA && inp.vga_ref == 0u) ? 1u : 0u;
}

/* it may be shown; with auto a refused card of the DP input gives way to a picture */
static uint8_t vga_may(void)
{
	if (inp.sel == SVC_INPUT_VGA)
		return 1u;
	if (inp.sel != SVC_INPUT_AUTO || inp.shown == SHOWN_HDMI)
		return 0u;
	return (inp.shown != SHOWN_DP || inp.dp_ref != 0u) ? 1u : 0u;
}

/* it has something to show and may: a picture only while the capture input is its own */
static uint8_t vga_ready(void)
{
	if (inp.vga_has == 0u || (inp.vga_ref == 0u && in_vga_path() == 0u))
		return 0u;
	return vga_may();
}

/* it leaves the capture input alone for @ms from now */
static void vga_waits(uint16_t ms)
{
	inp.wait = ms;
	inp.t_wait = k_now16();
}

/* the HDMI receiver has no source any more */
static void vga_hdmi_left(void)
{
	if (inp.hdmi_src != 0u && inp.sel == SVC_INPUT_AUTO)
		vga_waits(HDMI_GONE_MS);
}

/* the HDMI receiver wants to measure: 1 while the capture input is not for it */
static uint8_t vga_keeps(void)
{
	if (inp.sel == SVC_INPUT_VGA || vga_there() != 0u) {
		inp.hdmi_out = 1u;
		return 1u;
	}
	if (in_vga_path() != 0u)
		in_vga_path_release(); /* a refused signal gives it back */
	return 0u;
}

/* once after it had the capture input */
static uint8_t vga_was(void)
{
	uint8_t was = inp.hdmi_out;

	inp.hdmi_out = 0u;
	return was;
}

/* a new select is in force */
static void vga_select(void)
{
	inp.wait = 0u;
	if (inp.sel == SVC_INPUT_VGA && (inp.shown == SHOWN_HDMI || inp.shown == SHOWN_DP))
		vga_waits(PARK_MS);
	if (inp.sel == SVC_INPUT_HDMI || inp.sel == SVC_INPUT_DP) {
		if (inp.vga_ref == 0u)
			inp.vga_has = 0u;
		in_vga_path_release(); /* a waiting HDMI source is measured now */
	}
}

/* its refused card, for the display path */
static uint8_t vga_refused(struct mode_decision XDATA *d)
{
	if (inp.shown != SHOWN_VGA || inp.vga_ref == 0u)
		return 0u;
	svc_vga_refusal(d);
	return 1u;
}

/* a source of an input the select does not allow waits for the capture input (power.md D4) */
static uint8_t vga_other_waits(void)
{
	if (inp.sel == SVC_INPUT_VGA)
		return inp.hdmi_src;
	return in_vga_status() >= IN_ST_LOCKED ? 1u : 0u;
}

/* its picture parks and waits for a new set-up */
#define VGA_PARKED (inp.shown == SHOWN_VGA && inp.vga_has == 0u)

/* its name is the one to tell (svc_input_named()) */
#define VGA_NAMED                    \
	(inp.shown == SHOWN_VGA ||   \
	 (inp.shown == SHOWN_NONE && \
	  (inp.sel == SVC_INPUT_VGA || (inp.sel == SVC_INPUT_AUTO && inp.last == LAST_VGA))))

/* 1 when the select in force lets the DP input take a shown one's place */
#define SEL_TAKES_DP (inp.sel == SVC_INPUT_DP ? 1u : 0u)
#else
#define SVC_INPUT_LAST SVC_INPUT_DP
#define SEL_KNOWN(s)   ((s) <= SVC_INPUT_DP)
#define VGA_SHOWN      0u
#define VGA_PARKED     0u
#define VGA_NAMED      0u
#define SEL_TAKES_DP   1u

#define vga_there()       0u
#define vga_picture()     0u
#define vga_may()         0u
#define vga_ready()       0u
#define vga_keeps()       0u
#define vga_was()         0u
#define vga_other_waits() 0u
#define vga_refused(d)    ((void)(d), 0u)
#define vga_hdmi_left()   ((void)0)
#define vga_select()      ((void)0)
#define show_vga()        ((void)0)
#endif

/* the HDMI input may be shown; in auto a refused card of another input gives way to a picture */
static uint8_t hdmi_may(void)
{
	if (inp.sel == SVC_INPUT_HDMI)
		return 1u;
	if (vga_picture() != 0u)
		return 0u;
	return (inp.sel == SVC_INPUT_AUTO && (inp.shown != SHOWN_DP || inp.dp_ref != 0u)) ? 1u : 0u;
}

/* the DP input may be shown and hold the receive path */
static uint8_t dp_may(void)
{
	if (inp.sel == SVC_INPUT_DP)
		return 1u;
	if (inp.sel != SVC_INPUT_AUTO)
		return 0u;
	if (inp.dp_bar != BAR_ON)
		return 1u;
	return (inp.shown == SHOWN_HDMI || inp.hdmi_src != 0u || vga_there() != 0u) ? 0u : 1u;
}

/* the receive path decision to the DP input when it changed; a path given asks for a training */
static void path_update(void)
{
	uint8_t held;

	held = (dp_may() != 0u) ? 0u : 1u;
	if (inp.dp_bar == BAR_QUIET && inp.shown != SHOWN_HDMI && inp.hdmi_src == 0u &&
	    vga_there() == 0u) {
		/*
		 * the HDMI or analog input left: the source whose link the bar cut trains again;
		 * the bar itself is back, so an HDMI source that only changed its mode takes the
		 * path back
		 */
		inp.dp_bar = BAR_ON;
		inp.retrain = 1u;
	}
	if (held == inp.dp_held)
		return;
	inp.dp_held = held;
	if (held == 0u)
		inp.retrain = 1u;
	in_dp_path_hold(held);
}

/* the HDMI input's timing to the display path (a new plan from its svc_in copy) */
static void show_hdmi(void)
{
	inp.shown = SHOWN_HDMI;
	inp.last = LAST_HDMI;
	inp.moved = 1u;
	inp.lost_due = 0u;           /* a picture again: no loss tick left (D2) */
	k_post(SVC_HDMI, EV_IN_PWR); /* power look: a panel saved while HDMI was held wakes (D1) */
	XDATA_COPY(svc_in, svc_in_hdmi);
	path_update();
	k_post(SVC_DISP, EV_IN_TIMING);
}

#if SILMA_DP
/* the DP input's timing to the display path */
static void show_dp(void)
{
	if (inp.shown != SHOWN_DP)
		k_post(SVC_HDMI, EV_IN_PWR); /* a saving panel wakes now (power.md P4) */
	inp.shown = SHOWN_DP;
	inp.last = LAST_DP;
	inp.moved = 1u;
	inp.lost_due = 0u;
	XDATA_COPY(svc_in, svc_in_dp);
	path_update();
	k_post(SVC_DISP, EV_IN_TIMING);
}
#else
#define show_dp() ((void)0)
#endif

#if SILMA_VGA_IN
/* the analog input's timing, or its refusal, to the display path */
static void show_vga(void)
{
	if (inp.shown != SHOWN_VGA)
		k_post(SVC_HDMI, EV_IN_PWR); /* a saving panel wakes now (power.md P4) */
	inp.shown = SHOWN_VGA;
	inp.last = LAST_VGA;
	inp.moved = 1u;
	inp.lost_due = 0u;
	XDATA_COPY(svc_in, svc_in_vga);
	path_update();
	k_post(SVC_DISP, EV_IN_TIMING);
}
#endif

/*
 * nothing to show: EV_IN_LOST to the display path; svc_in keeps the last timing but says it is
 * none (the OSD info rows show dashes, spec/osd/info_fields.tsv "No measured timing")
 */
static void show_none(void)
{
	inp.shown = SHOWN_NONE;
	svc_in.known = false;
	inp.moved = 1u;
	path_update();
	k_post(SVC_DISP, EV_IN_LOST);
}

/* the shown DP or analog input is gone (loss, refusal, select): the held HDMI timing or nothing */
static void shown_gone(void)
{
	inp.shown = SHOWN_NONE;
	if (inp.hdmi_has != 0u && hdmi_may() != 0u) {
		show_hdmi();
		return;
	}
	if (vga_ready() != 0u) {
		show_vga(); /* the card of a refused signal */
		return;
	}
	inp.lost_due = 1u;
	inp.dp_wait = 1u;
	inp.t_lost = k_now16();
	k_post(SVC_LED, EV_RUN); /* searching, as the HDMI receiver's loss (power.md P1) */
	show_none();
}

/**
 * svc_input_hdmi() - an event of the HDMI receiver for the display path
 * @ev: EV_IN_* (kernel/k.h), svc_in_hdmi written before as for svc_in in the other builds
 *
 * Passed on while the HDMI input is shown (or nothing is and it may be, then it becomes shown with
 * a timing); held otherwise: a timing is kept and shown when the HDMI input may be shown again.
 * A timing marks the HDMI source present (a barred DP input leaves the path). EV_IN_STABLE does
 * not: with the signal off it came again and again, and each one took the path from the DP source's
 * training; svc_input_hdmi_path marks a source the receiver has verified.
 * A loss, a timing or a picture shown again ends the grace count of svc_input_hdmi_park().
 *
 * Context: main (the HDMI receiver service).
 */
void svc_input_hdmi(uint8_t ev) BANKED
{
	if (ev == EV_IN_LOST || ev == EV_IN_TIMING || ev == EV_IN_SHOW)
		inp.grace = GRACE_NONE; /* another picture: its DP time counts from its next look */
	if (ev == EV_IN_TIMING || ev == EV_IN_SHOW) {
		inp.hdmi_src = 1u;
		inp.hdmi_has = 1u;
		path_update(); /* a barred DP input leaves the path to it */
		if (hdmi_may() == 0u)
			return;
		inp.shown = SHOWN_HDMI;
		inp.last = LAST_HDMI;
		inp.moved = 1u;    /* a new plan of the HDMI input */
		inp.lost_due = 0u; /* a picture again (D2) */
		XDATA_COPY(svc_in, svc_in_hdmi);
		path_update();
	} else if (ev == EV_IN_LOST) {
		inp.hdmi_has = 0u;
		if (inp.shown != SHOWN_HDMI)
			return;
		inp.shown = SHOWN_NONE;
		if (inp.dp_has != 0u && dp_may() != 0u)
			show_dp(); /* a held DP description (an HDMI select before auto) */
		else if (vga_ready() != 0u)
			show_vga(); /* a refused signal kept its card */
		else
			show_none();
		return;
	} else if (inp.shown == SHOWN_DP || hdmi_may() == 0u) {
		/*
		 * a held input's EV_IN_STABLE, glitch class (GLITCH / RESUME / QUIET; SHOW above)
		 * and AV mute: dropped, the full copy of show_hdmi() takes its state when it is
		 * shown
		 */
		return;
	} else if (ev == EV_IN_AVMUTE) {
		svc_in.avmute = svc_in_hdmi.avmute;
	}
	k_post(SVC_DISP, ev);
}

/**
 * svc_input_hdmi_idle() - the HDMI receiver has no source to lock or show
 * @err: why its input went: E_VIDEO and E_CDR (a locked clock without data, or with data lanes off
 *       that clock) on the DP path count for svc_input_hdmi_free(), anything else starts that
 *       count again
 *
 * Its loss restart (back to the clock wait) or an input outside the mode list, told before the
 * EV_IN_LOST of the same step: a barred DP input may have the receive path again (with a shown
 * HDMI input the EV_IN_LOST that follows decides, so the display path gets one event).
 *
 * Context: main (the HDMI receiver service).
 */
void svc_input_hdmi_idle(uint8_t err) BANKED
{
	if ((err != E_VIDEO && err != E_CDR) || in_dp_path_look() != IN_PATH_DP)
		inp.no_data = 0u;
	else if (inp.no_data < FREE_TRIES)
		inp.no_data++;
	vga_hdmi_left();
	inp.hdmi_src = 0u;
	if (inp.shown == SHOWN_HDMI)
		return;
	if (inp.shown == SHOWN_NONE && inp.dp_has != 0u && dp_may() != 0u)
		show_dp(); /* a held DP description (an HDMI select before auto) */
	else
		path_update();
}

/**
 * svc_input_hdmi_free() - the clock the HDMI receiver finds is the receive path's own
 *
 * While the DP input holds the path and no HDMI source sends, the clock detector counts a stable
 * clock of about 46 MHz. It locks, but fails the lane check or, beside a DP
 * picture, never brings data: FREE_TRIES such tries in a row on the DP path say so.
 *
 * Context: main (the HDMI receiver service, in its clock wait: the path look taken here is lost to
 * svc_input_hdmi_path(), which starts a new measure anyway).
 *
 * Return: 1 while that holds, else 0.
 */
uint8_t svc_input_hdmi_free(void) BANKED
{
	return (inp.no_data >= FREE_TRIES && in_dp_path_look() == IN_PATH_DP) ? 1u : 0u;
}

/**
 * svc_input_hdmi_still() - the receive path's own clock is still the one the detector counts
 * @held: the count of the last try without data
 *
 * Another count or the path back on HDMI ends it: the tries count from 0 and the detector starts
 * again, for a new clock wait.
 *
 * Context: main (the HDMI receiver service, while it leaves that clock alone).
 *
 * Return: 1 while it is, else 0.
 */
uint8_t svc_input_hdmi_still(uint16_t held) BANKED
{
	uint16_t count = hdmirx_clkdet_count();

	if (count >= tmds_window_lo(held) && count <= tmds_window_hi(held) &&
	    /* cppcheck-suppress knownConditionTrueFalse ; false without SILMA_DP */
	    svc_input_hdmi_free() != 0u)
		return 1u;
	inp.no_data = 0u;
	hdmirx_clkdet_init();
	return 0u;
}

#if SILMA_DP
/**
 * svc_input_dp() - an event of the DP receiver for the display path
 * @ev: EV_IN_TIMING (svc_in_dp holds an accepted description), EV_IN_LOST (the published
 *      description is gone, the input refused one, or its trained link brings no stream) or
 *      EV_IN_GLITCH (the description is gone for now: one of the others follows)
 *
 * EV_IN_GLITCH parks a shown DP picture black, a held description is not shown any more; the path
 * and the bar stay.
 * The DP input's timing is shown at once when it may be (it holds the receive path), else held;
 * the loss of a shown DP input shows the held HDMI timing or posts EV_IN_LOST; in auto a loss or
 * refusal bars the DP input from the receive path while the HDMI input is shown or has a source.
 *
 * Context: main (the DP receiver service).
 */
void svc_input_dp(uint8_t ev) BANKED
{
	if (ev == EV_IN_TIMING) {
		inp.dp_ref = 0u;
		inp.dp_has = 1u;
		inp.dp_bar = 0u;
		if (dp_may() != 0u)
			show_dp();
		return;
	}
	inp.dp_has = 0u;
	if (ev == EV_IN_GLITCH) {
		if (inp.shown == SHOWN_DP) {
			inp.glitch = 1u;
			k_post(SVC_DISP, EV_IN_GLITCH);
		}
		return;
	}
	inp.dp_ref = 0u;
	/* auto: its next training must not take the path from a shown HDMI input */
	if (inp.sel == SVC_INPUT_AUTO)
		inp.dp_bar = BAR_ON;
	if (inp.shown == SHOWN_DP)
		shown_gone();
	else
		path_update();
}

/**
 * svc_input_dp_refused() - the DP receiver refused its stream's description
 *
 * svc_in_dp holds the timing (@known false: none to name) and svc_dp_refusal() the reason. With the
 * DP input selected, or in auto without an HDMI source, it is shown like an input the mode policy
 * refuses: the refused card, and the link stays. In auto it is barred at once, so an HDMI source
 * that comes takes the path and is shown in its place. With an HDMI source, or HDMI selected, it is
 * a loss (EV_IN_LOST).
 *
 * Context: main (the DP receiver service).
 *
 * Return: 1 when the refused description is shown, 0 when it was taken as a loss.
 */
uint8_t svc_input_dp_refused(void) BANKED
{
	if (inp.sel == SVC_INPUT_AUTO)
		inp.dp_bar = BAR_ON;
	if (dp_may() == 0u) {
		svc_input_dp(EV_IN_LOST);
		return 0u;
	}
	inp.dp_has = 1u;
	inp.dp_ref = 1u;
	show_dp();
	return 1u;
}
#endif

#if SILMA_VGA_IN
/**
 * svc_input_vga() - an event of the analog input for the display path
 * @ev: EV_IN_TIMING (svc_in_vga holds an accepted timing), EV_IN_GLITCH (it went, the picture
 *      parks) or EV_IN_LOST (it is gone)
 *
 * Context: main (svc/svc_vga.c).
 */
void svc_input_vga(uint8_t ev) BANKED
{
	if (ev == EV_IN_TIMING) {
		inp.vga_ref = 0u;
		inp.vga_has = 1u;
		if (vga_ready() != 0u)
			show_vga();
		return;
	}
	inp.vga_has = 0u;
	if (ev == EV_IN_GLITCH) {
		if (inp.shown == SHOWN_VGA) {
			inp.glitch = 1u;
			k_post(SVC_DISP, EV_IN_GLITCH);
		}
		return;
	}
	inp.vga_ref = 0u;
	in_vga_path_release(); /* an HDMI source that waits is measured now */
	if (inp.shown == SHOWN_VGA)
		shown_gone();
	else
		path_update();
}

/**
 * svc_input_vga_refused() - the analog input's signal is refused, svc_vga_refusal() says why
 *
 * Its card is shown when the input may be shown and no picture is. Context: main (svc/svc_vga.c).
 */
void svc_input_vga_refused(void) BANKED
{
	inp.vga_has = 1u;
	inp.vga_ref = 1u;
	if (vga_may() != 0u)
		show_vga();
}

/**
 * svc_input_vga_start() - the analog input's first search begins: the HDMI receiver's goes first
 *
 * Context: main (svc/svc_vga.c).
 */
void svc_input_vga_start(void) BANKED
{
	vga_waits(START_MS);
}

/*
 * a DP source has trained its link and may be shown: its stream comes next, and the DP receiver
 * sets the capture input and the measure up for it (ip/dp_rx/dp_stream.c). Not for a link that
 * brought no stream for DP_STREAM_MS, nor one that is refused
 */
static uint8_t dp_comes(void)
{
	if (inp.dp_held != 0u || inp.dp_ref != 0u || svc_dp_idle() != 0u)
		return 0u;
	/* cppcheck-suppress unsignedLessThanZero ; no source without SILMA_DP */
	return in_dp_status() >= IN_ST_LOCKED ? 1u : 0u;
}

/*
 * the analog input gives the capture input up for a stream. Its picture parks black and stays the
 * shown one: when no stream comes it is set up again. The card of a refused signal needs no capture
 * input and stays until the stream is shown
 */
static void vga_yields(void)
{
	if (in_vga_path() != 0u)
		in_vga_path_release();
	if (inp.shown != SHOWN_VGA || inp.vga_ref != 0u || inp.vga_has == 0u)
		return;
	inp.vga_has = 0u;
	inp.glitch = 1u;
	k_post(SVC_DISP, EV_IN_GLITCH);
}

/* the capture input is not for the analog input now */
static uint8_t vga_held(void)
{
	if (inp.wait != 0u)
		return 1u;
	if (inp.sel != SVC_INPUT_AUTO)
		return inp.sel == SVC_INPUT_VGA ? 0u : 1u;
	if (inp.shown == SHOWN_DP && inp.dp_ref == 0u)
		return 1u;
	/* an HDMI source that waits behind the picture does not keep it from coming back */
	return (inp.hdmi_src != 0u && vga_picture() == 0u) ? 1u : 0u;
}

/**
 * svc_input_vga_pass() - may the analog input take the capture input; what follows when it did
 *
 * Context: main, once per pass before the input's look (svc/svc_vga.c), after the DP receiver's.
 */
void svc_input_vga_pass(void) BANKED
{
	uint8_t held;
	uint8_t there;

	if (!SILMA_THREE_IN)
		svc_input_pass(); /* else in the DP receiver's pass */
	held = vga_held();
	/* cppcheck-suppress knownConditionTrueFalse ; false without SILMA_DP */
	if (dp_comes() != 0u) {
		held = 1u;
		vga_yields();
	}
	in_vga_path_hold(held);
	there = vga_there();
	if (there != inp.vga_own) {
		inp.vga_own = there;
		if (there != 0u) {
			/* the HDMI receiver's timing is no longer the one the capture sees */
			inp.hdmi_out = 1u;
			inp.hdmi_has = 0u;
		}
		path_update(); /* a barred DP input: the path is not for it, or is again */
	}
	/* the tick wraps after a minute: the wait ends once */
	if (inp.wait != 0u && (uint16_t)(k_now16() - inp.t_wait) >= inp.wait)
		inp.wait = 0u;
}
#endif

/**
 * svc_input_refused() - the shown input was refused by its receiver, not by the mode policy
 * @d: the reason and its facts, written on 1 only
 *
 * Context: main (the display service, before it plans svc_in).
 *
 * Return: 1 for a shown description the DP receiver or the analog input refused (no plan can be
 *         made), else 0.
 */
uint8_t svc_input_refused(struct mode_decision XDATA *d) BANKED
{
	if (vga_refused(d) != 0u)
		return 1u;
	if (inp.shown != SHOWN_DP || inp.dp_ref == 0u)
		return 0u;
	svc_dp_refusal(d);
	return 1u;
}

/**
 * svc_input_glitch_old() - the EV_IN_GLITCH the display path takes now is out of date
 *
 * The kernel hands pending events out by number, so an EV_IN_TIMING posted after the DP input's
 * EV_IN_GLITCH runs before it: the late glitch would park the new picture black, and nothing ends
 * that park (cable out with an HDMI source, the HDMI picture stayed black).
 *
 * Context: main (the display service, once per EV_IN_GLITCH).
 *
 * Return: 1 for a glitch of the DP or analog input whose description is back or whose input is not
 *         shown any more, else 0 (one that still holds, or the HDMI receiver's).
 */
uint8_t svc_input_glitch_old(void) BANKED
{
	if (inp.glitch == 0u)
		return 0u;
	inp.glitch = 0u;
	if (VGA_PARKED)
		return 0u;
	return (inp.shown == SHOWN_DP && inp.dp_has == 0u) ? 0u : 1u;
}

/**
 * svc_input_select() - ask for an input select
 * @sel: SVC_INPUT_* of an input this image has (others are ignored)
 *
 * Taken by svc_input_pass() at the next pass; the debug command C5 40 s asks the same way from the
 * INT1 handler (kernel/int1_dp.h: k_in_req = s + 1, only while no request waits). A request of
 * main context replaces one that waits.
 *
 * Context: main (the firmware menu, the DDC/CI service).
 */
void svc_input_select(uint8_t sel) BANKED
{
	if (!SEL_KNOWN(sel))
		return; /* not a select: a waiting request stays */
	k_in_req = (uint8_t)(sel + 1u);
}

/**
 * svc_input_asked() - the input select the menu shows
 *
 * The request waiting for svc_input_pass() (svc_input_select() or C5 40), else the select in force:
 * the firmware menu's Input value follows it, so a select asked from outside the menu
 * moves the menu's value too (spec/osd/README.md "Input rows in DP builds").
 *
 * Context: main (the firmware menu's tick).
 *
 * Return: SVC_INPUT_*.
 */
uint8_t svc_input_asked(void) BANKED
{
	uint8_t r = k_in_req;

	if (r != 0u && r <= SVC_INPUT_LAST + 1u)
		return (uint8_t)(r - 1u);
	return inp.sel;
}

/**
 * svc_input_pass() - take an asked input select
 *
 * The shown input that the new select does not allow goes (the held other input is shown, or
 * EV_IN_LOST); with nothing shown the allowed input with a timing is shown; the receive path and
 * the DP bar follow.
 *
 * Context: main (the DP receiver's pass; without one the analog input's).
 */
void svc_input_pass(void) BANKED
{
	uint8_t r = k_in_req;

	if (r == 0u)
		return;
	k_in_req = 0u; /* taken: the next C5 40 may come */
	r--;
	/* the select in force, or not a select (refused): nothing changes */
	if (r == inp.sel || !SEL_KNOWN(r))
		return;
	inp.sel = r;
	vga_select();
	/*
	 * auto over a shown HDMI input (or, with nothing shown, an HDMI source still locking or
	 * measuring) keeps it: a DP link up without the path (a trained link without a stream, or
	 * a held description) must not take the path until its source trains anew, or by a
	 * plug-in or the HDMI loss; a shown DP input stays shown, but a refused one only without an
	 * HDMI source (svc_input_dp_refused()). An analog picture is kept as an HDMI one
	 */
	inp.dp_bar = 0u;
	inp.dp_deaf = 0u;
	if (inp.sel == SVC_INPUT_AUTO &&
	    (inp.shown == SHOWN_HDMI || inp.dp_ref != 0u ||
	     (inp.shown == SHOWN_NONE && inp.hdmi_src != 0u) || vga_there() != 0u))
		inp.dp_bar = BAR_ON;
	if (inp.shown == SHOWN_DP && dp_may() == 0u) {
		shown_gone();
	} else if (inp.shown == SHOWN_HDMI && hdmi_may() == 0u) {
		inp.shown = SHOWN_NONE;
		if (inp.dp_has != 0u && SEL_TAKES_DP) {
			show_dp();
		} else if (vga_ready() != 0u) {
			show_vga(); /* a refused signal kept its card */
		} else {
			inp.retrain = SEL_TAKES_DP; /* a DP link that failed earlier trains again */
			inp.lost_due = 1u; /* the no-signal time counts from the select (D2) */
			inp.dp_wait = 1u;
			inp.t_lost = k_now16();
			k_post(SVC_LED, EV_RUN); /* searching for the selected input */
			show_none();
		}
	} else if (VGA_SHOWN && vga_may() == 0u) {
		shown_gone();
		if (SEL_TAKES_DP != 0u)
			inp.retrain = 1u;
	} else if (inp.shown == SHOWN_NONE && inp.dp_has != 0u && dp_may() != 0u) {
		show_dp();
	} else if (inp.shown == SHOWN_NONE && inp.hdmi_has != 0u && hdmi_may() != 0u) {
		show_hdmi();
	} else if (inp.shown == SHOWN_NONE && vga_ready() != 0u) {
		show_vga();
	} else {
		path_update();
	}
}

#if SILMA_DP
/* the bar off (@bar: 0 or BAR_QUIET); no training request: the source trains by itself */
static void bar_end(uint8_t bar)
{
	inp.dp_bar = bar;
	path_update();
	inp.retrain = 0u;
}

/**
 * svc_input_dp_plug() - a new USB-C partner attached
 *
 * Ends the auto select's bar on the DP input: a source plugged in takes the feed as one that
 * trains for the first time. No training request: the new partner trains when it is told HPD.
 *
 * Context: main (the DP receiver service).
 */
void svc_input_dp_plug(void) BANKED
{
	inp.dp_deaf = 0u;
	bar_end(0u);
}

/**
 * svc_input_dp_quiet() - the DP source has written nothing of a training for a while
 *
 * Ends the auto select's bar while it keeps the receive path from the DP input: the bar is there
 * for a source that trains again and again, not for one that slept, changed its mode or was set up
 * anew. The path stays the HDMI receiver's, given back first, so nothing
 * changes until the source trains again, as one that trains for the first time, or the HDMI input
 * leaves: then it is asked to (its link ended without a word when the bar took the path).
 *
 * Context: main (the DP receiver service).
 */
void svc_input_dp_quiet(void) BANKED
{
	if (inp.dp_bar != BAR_ON || inp.dp_held == 0u || inp.sel != SVC_INPUT_AUTO)
		return;
	in_dp_path_release();
	bar_end(BAR_QUIET);
}

/**
 * svc_input_dp_retrain() - the receive path became the DP input's since the last call
 *
 * Context: main (the DP receiver service).
 *
 * Return: 1 once after the path was given to the DP input, else 0.
 */
uint8_t svc_input_dp_retrain(void) BANKED
{
	uint8_t r = inp.retrain;

	inp.retrain = 0u;
	return r;
}

/**
 * svc_input_dp_deaf() - the DP source lost its link and did not train at an HPD interrupt
 *
 * It trains again as after a path decision (svc_input_dp_retrain()), so that its picture comes
 * back. In auto an HDMI picture has taken its place by then and the bar is on. A source that hears
 * the interrupt trains before that, so the bar is lifted for this one as for a new plug-in, but
 * once: a link that is lost again and again would take turns with the HDMI picture. After that,
 * and with HDMI selected, it is asked when the path is the DP input's again.
 *
 * Context: main (the DP receiver service).
 */
void svc_input_dp_deaf(void) BANKED
{
	if (inp.dp_held != 0u && inp.dp_deaf == 0u && inp.sel == SVC_INPUT_AUTO) {
		inp.dp_deaf = 1u;
		in_dp_path_release();
		bar_end(0u);
	}
	if (inp.dp_held == 0u)
		inp.retrain = 1u;
}
#endif

/**
 * svc_input_named() - the input the OSD's Input lines name
 *
 * The shown input; with nothing shown the input the select points at, in auto the one shown last
 * (HDMI before any): never none, so the lines show no dash (spec/osd/README.md "Input rows in DP
 * builds"). The select taken counts (a request still in k_in_req does not).
 *
 * Context: main (the OSD service's live pass, the DDC/CI service).
 *
 * Return: SVC_NAMED_* (the choice index of the input's name, the place of its code over DDC/CI).
 */
uint8_t svc_input_named(void) BANKED
{
	if (VGA_NAMED)
		return SVC_NAMED_VGA;
	if (inp.shown == SHOWN_DP)
		return SVC_NAMED_DP;
	if (inp.shown == SHOWN_HDMI || inp.sel == SVC_INPUT_HDMI)
		return SVC_NAMED_HDMI;
	if (inp.sel == SVC_INPUT_DP || inp.last != LAST_HDMI)
		return SVC_NAMED_DP;
	return SVC_NAMED_HDMI;
}

/**
 * svc_input_armed() - the display path armed the shown picture (EV_DISP_ARMED)
 *
 * To the HDMI receiver while its input is shown (its glitch class and link watch start there);
 * for a shown DP or analog input the LED shows the picture active (power.md P6).
 *
 * Context: main (the display path service).
 */
void svc_input_armed(void) BANKED
{
	if (inp.shown == SHOWN_DP || VGA_SHOWN)
		k_post(SVC_LED, EV_LED_ACTIVE);
	else
		k_post(SVC_HDMI, EV_DISP_ARMED);
}

/**
 * svc_input_nosig() - the input service's part of the HDMI receiver's no-signal time
 * @t_nosig: the HDMI receiver's no-signal origin (tick)
 *
 * While an input is shown the receiver does not save and a saving panel wakes (D1); a shown DP
 * or analog input also makes @t_nosig now. The first call after the shown input went without
 * another one to show (a DP loss, or a select that took the shown HDMI input away) sets @t_nosig to
 * the tick it went, so the power saving follows by the no-signal time (D2, spec/power/power.md P2),
 * not the receiver's last look.
 *
 * Context: main (the HDMI receiver service).
 *
 * Return: 1 while an input is shown, else 0.
 */
uint8_t svc_input_nosig(uint16_t XDATA *t_nosig) BANKED
{
	if (inp.shown == SHOWN_DP || VGA_SHOWN) {
		*t_nosig = k_now16();
		return 1u;
	}
	if (inp.shown == SHOWN_HDMI)
		return 1u; /* its own published timing: the origin is the receiver's (P1) */
	if (inp.lost_due != 0u) {
		inp.lost_due = 0u;
		*t_nosig = inp.t_lost;
	}
	return 0u;
}

/*
 * a selected DP input whose trained link brings no stream keeps the receive path, so an HDMI source
 * the receiver works on cannot be measured: it may hold a picture, and only auto lets it look
 */
static uint8_t hdmi_waits(void)
{
	return (inp.sel == SVC_INPUT_DP && inp.hdmi_src != 0u && svc_dp_idle() != 0u) ? 1u : 0u;
}

/**
 * svc_input_nopic() - the no-signal time is over with nothing shown
 *
 * A select never keeps the panel dark while the other input has a picture (spec/dp/README.md "Input
 * select", select DP by the menu, the HDMI source came on and the panel stayed in
 * power saving, where no menu can be seen to change the select back): when the input that the
 * select does not allow holds a timing, auto is asked for (svc_input_pass() takes it and shows that
 * timing; the menu's value follows). The same for an HDMI source that cannot be measured because
 * the selected DP input holds the path with a link without a stream (hdmi_waits()). No timing held
 * and none waiting: the select stays, and the next call looks again. A selected DP input with a
 * partner attached keeps its select for DP_WAIT_MS from the select or its loss, up to
 * DP_WAIT_MORE_MS longer while its source trains: giving the receive path back sooner would cut its
 * training off.
 *
 * Context: main (the HDMI receiver service, at the power saving time and while saving).
 *
 * Return: 1 when auto was asked for (a picture comes: no power saving now), else 0.
 */
uint8_t svc_input_nopic(void) BANKED
{
	uint16_t since;

	if (inp.sel == SVC_INPUT_AUTO || inp.shown != SHOWN_NONE)
		return 0u;
	/* an attached DP source gets its time once; the latch ends it before the tick wraps */
	if (inp.sel == SVC_INPUT_DP && inp.dp_wait != 0u) {
		since = (uint16_t)(k_now16() - inp.t_lost);
		if (pd_sink_dp(0) == PD_DP_CONFIGURED &&
		    (since < DP_WAIT_MS ||
		     (since < DP_WAIT_MS + DP_WAIT_MORE_MS && svc_dp_trains() != 0u)))
			return 0u;
		inp.dp_wait = 0u;
	}
	/* cppcheck-suppress knownConditionTrueFalse ; hdmi_waits() needs SILMA_DP */
	if (inp.hdmi_has == 0u && inp.dp_has == 0u && hdmi_waits() == 0u && vga_other_waits() == 0u)
		return 0u;
	svc_input_select(SVC_INPUT_AUTO);
	return 1u;
}

/**
 * svc_input_hdmi_counts() - the HDMI receiver's own input may be shown
 *
 * Not with another input selected, nor while its picture is shown (D3): then its published timing
 * and an input outside the mode list keep no panel on, its timing wakes no panel and its loss moves
 * neither the no-signal origin nor the LED.
 *
 * Context: main (the HDMI receiver service).
 *
 * Return: 1 when the HDMI input is or may be shown, else 0.
 */
uint8_t svc_input_hdmi_counts(void) BANKED
{
	return hdmi_may();
}

/**
 * svc_input_hdmi_path() - whether the HDMI receiver's measure and watch see its own input
 *
 * The measure and the on-line watch read the shared receive path: while the DP input holds it
 * they would see the DP stream (spec/dp/README.md "Input select", OF-DP-12), so the receiver
 * holds its look then and looks again when the path is back. Back on HDMI, SVC_PATH_KEEP tells it
 * that the HDMI input stayed shown without a new plan (no display arm follows: a picture it parked
 * returns by its glitch class), SVC_PATH_BACK that the display feed moved meanwhile.
 *
 * The DP time is counted from the first call that sees the path DP (the grace of
 * svc_input_hdmi_park()). A shown picture the receiver kept through the grace gets EV_DISP_ARMED
 * with the KEEP answer: its watch restart takes the arm away, and no display plan follows.
 *
 * The receiver asks only for a source it has locked and verified (its measure, then the watch), so
 * the first call marks the HDMI source present: a barred DP input gives the path back for the
 * measure.
 *
 * Context: main (the HDMI receiver service).
 *
 * The same holds while the analog input has the capture input (SVC_PATH_DP), but after it the
 * receiver measures anew (SVC_PATH_ANEW).
 *
 * Return: SVC_PATH_HDMI, SVC_PATH_DP, or once after the path was DP since the last call (also for
 * a switch to DP and back between two calls) SVC_PATH_KEEP or SVC_PATH_BACK, after the analog input
 * SVC_PATH_ANEW.
 */
uint8_t svc_input_hdmi_path(void) BANKED
{
	uint8_t p;
	uint8_t moved = inp.moved;
	uint8_t grace = inp.grace;

	inp.no_data = 0u;
	if (inp.hdmi_src == 0u) {
		inp.hdmi_src = 1u;
		path_update();
	}
	if (vga_keeps() != 0u)
		return SVC_PATH_DP;
	p = in_dp_path_look();
	if (p == IN_PATH_DP) {
		if (grace == GRACE_NONE) {
			inp.grace = GRACE_RUN;
			inp.t_grace = k_now16();
		}
		return SVC_PATH_DP;
	}
	inp.grace = GRACE_NONE;
	inp.moved = 0u;
	if (vga_was() != 0u)
		return SVC_PATH_ANEW;
	if (p == IN_PATH_HDMI)
		return SVC_PATH_HDMI;
	if (moved != 0u || inp.shown != SHOWN_HDMI)
		return SVC_PATH_BACK;
	/*
	 * Never parked: armed again after the restart. The event arms only in RXS_LOCKED. A plan
	 * of a new timing needs the receiver's measure steps of later timer ticks first, and an
	 * interrupt or loss handled first leaves RXS_LOCKED; a re-plan of the same timing (aspect,
	 * tune) finds the arm it had before the DP time. So the queued arm meets no plan it does
	 * not belong to; the same holds for svc_input_armed().
	 */
	if (grace == GRACE_KEPT)
		k_post(SVC_HDMI, EV_DISP_ARMED);
	return SVC_PATH_KEEP;
}

/**
 * svc_input_hdmi_park() - whether a shown and armed HDMI picture parks at the DP path now
 *
 * Grace (spec/dp/README.md "Input select"): while the DP training runs (the input not yet
 * IN_ST_LOCKED) and the path has been DP for at most GRACE_MS (one frame of the slowest input)
 * the picture stays: a training that fails flips the path for its fallback chain (m4-14). A
 * trained link (its stream comes next) or a longer DP time parks it.
 *
 * Context: main (the HDMI receiver service, at a path answer SVC_PATH_DP).
 *
 * Return: 1 = park now, 0 = keep (and arm it again when the path is back, svc_input_hdmi_path()).
 */
uint8_t svc_input_hdmi_park(void) BANKED
{
	if (in_dp_status() < IN_ST_LOCKED && (uint16_t)(k_now16() - inp.t_grace) <= GRACE_MS) {
		inp.grace = GRACE_KEPT;
		return 0u;
	}
	inp.grace = GRACE_PARKED;
	return 1u;
}
