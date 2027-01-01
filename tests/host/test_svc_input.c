// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the DP build's input service (svc/svc_input.c, compiled in with SILMA_DP): one
 * shown input owns svc_in and the display path's events. HDMI alone passes through; a DP timing
 * takes the feed over a shown HDMI input (the HDMI receiver asked for a power look), the HDMI
 * events are held meanwhile and EV_DISP_ARMED lights the LED instead of reaching the HDMI
 * receiver; the DP loss shows the held HDMI timing with the receive path held for HDMI (the DP
 * input barred from it in auto, no ping-pong), or posts EV_IN_LOST with the searching LED and
 * hands the loss tick to the HDMI receiver's no-signal time. The input select (HDMI / DP / auto)
 * switches the shown input, the receive path and asks the DP receiver for a new training.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"

/* kernel/kshared.h declares SDCC bit variables the host compiler has no type for (unused here) */
#define SILMA_KERNEL_KSHARED_H
/* the DP build's declarations of svc/svc.h (also for the style gate's cppcheck, which has no -D) */
#define SILMA_DP 1
/* the INT1 handler's input select hand-over (kernel/xram_abs.c in the image) */
volatile uint8_t XDATA k_in_req;

#include "svc/svc_input.c"

/* the HDMI receiver's published timing (svc/svc_hdmi.c in the image) */
struct svc_in_timing XDATA svc_in_hdmi;

#define POSTS_MAX 16u
static uint8_t post_svc[POSTS_MAX];
static uint8_t post_ev[POSTS_MAX];
static unsigned int posts;
static unsigned int holds; /* in_dp_path_hold() calls */
static uint8_t hold_arg;   /* its last argument */
static uint16_t now = 100u;

void k_post(uint8_t svc, uint8_t ev)
{
	if (posts < POSTS_MAX) {
		post_svc[posts] = svc;
		post_ev[posts] = ev;
	}
	posts++;
}

uint16_t k_now16(void)
{
	return now;
}

static unsigned int n_release; /* in_dp_path_release() calls */

void in_dp_path_release(void)
{
	n_release++;
}

void in_dp_path_hold(uint8_t h)
{
	holds++;
	hold_arg = h;
}

static uint8_t pd_dp; /* pd_sink_dp() answer: 0 = no DP partner over USB-C */

uint8_t pd_sink_dp(uint8_t XDATA *pin)
{
	(void)pin;
	return pd_dp;
}

static uint8_t path_look = IN_PATH_HDMI; /* in_dp_path_look() answer */

uint8_t in_dp_path_look(void)
{
	return path_look;
}

static uint16_t det_count; /* hdmirx_clkdet_count() answer */
static uint8_t det_inits;

uint16_t hdmirx_clkdet_count(void)
{
	return det_count;
}

void hdmirx_clkdet_init(void)
{
	det_inits++;
}

static uint8_t dp_status = IN_ST_NONE; /* in_dp_status() answer */

uint8_t in_dp_status(void)
{
	return dp_status;
}

static uint8_t dp_idle; /* svc_dp_idle() answer */

uint8_t svc_dp_idle(void)
{
	return dp_idle;
}

static uint8_t dp_trains; /* svc_dp_trains() answer */

uint8_t svc_dp_trains(void)
{
	return dp_trains;
}

void svc_dp_refusal(struct mode_decision XDATA *d)
{
	d->reason = POLICY_REASON_HT_COUNTER;
}

static void clear(void)
{
	posts = 0u;
	holds = 0u;
}

static bool posted(uint8_t svc, uint8_t ev)
{
	unsigned int i;

	for (i = 0u; i < posts && i < POSTS_MAX; i++)
		if (post_svc[i] == svc && post_ev[i] == ev)
			return true;
	return false;
}

static void reset(void)
{
	memset(&inp, 0, sizeof(inp));
	k_in_req = 0u;
	memset(&svc_in, 0, sizeof(svc_in));
	memset(&svc_in_hdmi, 0, sizeof(svc_in_hdmi));
	memset(&svc_in_dp, 0, sizeof(svc_in_dp));
	hold_arg = 0u;
	clear();
}

/* an input select taken by the next pass */
static void select_in(uint8_t sel)
{
	svc_input_select(sel);
	svc_input_pass();
}

static void hdmi_timing(uint16_t h_active)
{
	svc_in_hdmi.t.h_active = h_active;
	svc_in_hdmi.pixel_rep = 2u;
	svc_in_hdmi.known = true;
	svc_input_hdmi(EV_IN_TIMING);
}

static void dp_timing(uint16_t h_active)
{
	svc_in_dp.t.h_active = h_active;
	svc_in_dp.pixel_rep = 1u;
	svc_in_dp.known = true;
	svc_input_dp(EV_IN_TIMING);
}

/* the HDMI source leaves: the receiver's loss restart (svc/svc_hdmi.c rx_lost()) */
static void hdmi_gone(void)
{
	svc_input_hdmi_idle(E_OK);
	svc_input_hdmi(EV_IN_LOST);
}

/* an HDMI source locked and verified: the receiver's measure asks for the path (rx_st_measure()) */
static void hdmi_found(void)
{
	svc_input_hdmi(EV_IN_STABLE);
	(void)svc_input_hdmi_path();
}

/* HDMI alone: every event as before, svc_in = the HDMI receiver's copy */
static void test_hdmi_alone(void)
{
	uint16_t t = 7u;

	reset();
	svc_input_hdmi(EV_IN_STABLE);
	EXPECT(posts == 1u && posted(SVC_DISP, EV_IN_STABLE), "%s", "STABLE passed on");
	clear();
	hdmi_timing(1920u);
	EXPECT(posts == 1u && posted(SVC_DISP, EV_IN_TIMING), "%s", "TIMING passed on");
	EXPECT(svc_in.t.h_active == 1920u && svc_in.pixel_rep == 2u, "%s", "svc_in = HDMI copy");
	clear();
	svc_input_armed();
	EXPECT(posts == 1u && posted(SVC_HDMI, EV_DISP_ARMED), "%s", "ARMED to the HDMI receiver");
	clear();
	svc_in_hdmi.avmute = true;
	svc_input_hdmi(EV_IN_AVMUTE);
	EXPECT(posted(SVC_DISP, EV_IN_AVMUTE) && svc_in.avmute, "%s", "AV mute copied, passed on");
	clear();
	svc_input_hdmi(EV_IN_GLITCH);
	EXPECT(posted(SVC_DISP, EV_IN_GLITCH), "%s", "glitch passed on");
	EXPECT(svc_input_nosig(&t) == 1u && t == 7u, "%s",
	       "HDMI shown: no saving, origin untouched");
	EXPECT(svc_input_hdmi_counts() == 1u, "%s", "HDMI alone counts");
	clear();
	hdmi_gone();
	EXPECT(posts == 1u && posted(SVC_DISP, EV_IN_LOST) && holds == 0u, "%s",
	       "LOST passed on, no LED, path untouched");
	EXPECT(inp.shown == SHOWN_NONE, "%s", "nothing shown");
}

/* the shown HDMI input lost with nothing else to show: svc_in holds no timing (m4-22e) */
static void test_hdmi_lost_known(void)
{
	reset();
	hdmi_timing(1920u);
	EXPECT(svc_in.known && svc_in.t.h_active == 1920u, "%s", "HDMI shown: svc_in holds it");
	clear();
	hdmi_gone();
	EXPECT(posted(SVC_DISP, EV_IN_LOST) && !svc_in.known && svc_in.t.h_active == 1920u, "%s",
	       "HDMI loss: LOST, no timing held, the old one kept");
	hdmi_timing(1280u);
	EXPECT(svc_in.known && svc_in.t.h_active == 1280u, "%s", "HDMI back: svc_in holds it");
}

/* a DP timing over a shown HDMI input, the HDMI events held, the DP loss shows HDMI again */
static void test_dp_over_hdmi(void)
{
	uint16_t t = 0u;

	reset();
	hdmi_timing(1920u);
	clear();
	dp_timing(1280u);
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && !posted(SVC_DISP, EV_IN_LOST), "%s",
	       "DP TIMING to the display path, no LOST");
	EXPECT(posted(SVC_HDMI, EV_IN_PWR), "%s", "power look asked");
	EXPECT(svc_in.t.h_active == 1280u && svc_in.pixel_rep == 1u, "%s", "svc_in = DP copy");
	clear();
	hdmi_timing(1024u);
	svc_in_hdmi.avmute = true;
	svc_input_hdmi(EV_IN_AVMUTE);
	svc_input_hdmi(EV_IN_GLITCH);
	svc_input_hdmi(EV_IN_STABLE);
	EXPECT(posts == 0u, "HDMI events held while DP is shown (%u posts)", posts);
	EXPECT(svc_in.t.h_active == 1280u && !svc_in.avmute, "%s", "svc_in kept the DP copy");
	svc_input_armed();
	EXPECT(posts == 1u && posted(SVC_LED, EV_LED_ACTIVE), "%s", "ARMED lights the LED only");
	now = 500u;
	EXPECT(svc_input_nosig(&t) == 1u && t == 500u, "%s", "DP shown: no-signal origin = now");
	clear();
	dp_timing(1366u);
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && !posted(SVC_HDMI, EV_IN_PWR), "%s",
	       "a new DP mode: TIMING, no second power look");
	clear();
	svc_input_dp(EV_IN_LOST);
	EXPECT(holds == 1u && hold_arg == 1u, "%s", "receive path held for HDMI");
	EXPECT(svc_input_dp_retrain() == 0u, "%s", "no training asked");
	EXPECT(posts == 2u && posted(SVC_DISP, EV_IN_TIMING) && posted(SVC_HDMI, EV_IN_PWR), "%s",
	       "held HDMI timing shown, power look");
	EXPECT(svc_in.t.h_active == 1024u && svc_in.avmute && svc_in.known, "%s",
	       "svc_in = the newest HDMI copy");
	clear();
	svc_input_armed();
	EXPECT(posted(SVC_HDMI, EV_DISP_ARMED), "%s", "ARMED to the HDMI receiver again");
	t = 3u;
	EXPECT(svc_input_nosig(&t) == 1u && t == 3u, "%s",
	       "HDMI shown: no loss tick after a switch");
}

/* the DP input alone: loss = LOST + searching LED, the loss tick handed over once */
static void test_dp_alone(void)
{
	uint16_t t = 0u;

	reset();
	now = 1000u;
	dp_timing(1920u);
	clear();
	now = 4000u;
	svc_input_dp(EV_IN_LOST);
	EXPECT(posted(SVC_DISP, EV_IN_LOST) && posted(SVC_LED, EV_RUN) && holds == 0u, "%s",
	       "LOST, searching LED, path left to the DP receiver");
	EXPECT(!svc_in.known && svc_in.t.h_active == 1920u, "%s",
	       "nothing shown: svc_in holds no timing, the old one kept (m4-22e)");
	now = 4300u;
	EXPECT(svc_input_nosig(&t) == 0u && t == 4000u, "%s", "no-signal origin = the loss tick");
	t = 4300u;
	EXPECT(svc_input_nosig(&t) == 0u && t == 4300u, "%s", "loss tick handed over once");
	clear();
	svc_input_dp(EV_IN_LOST);
	EXPECT(posts == 0u, "%s", "a second DP loss posts nothing");
	clear();
	hdmi_timing(800u);
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && svc_in.t.h_active == 800u && svc_in.known, "%s",
	       "HDMI shown after the DP loss");
}

/* the held HDMI input lost before the DP input: the DP loss posts LOST */
static void test_held_hdmi_lost(void)
{
	reset();
	hdmi_timing(1920u);
	dp_timing(1280u);
	clear();
	hdmi_gone();
	EXPECT(posts == 0u, "%s", "held HDMI loss posts nothing");
	svc_input_dp(EV_IN_LOST);
	EXPECT(posted(SVC_DISP, EV_IN_LOST) && holds == 0u, "%s", "DP loss: LOST, no switch");
	/* HDMI's glitch-class return EV_IN_SHOW counts as a published timing */
	clear();
	svc_input_hdmi(EV_IN_SHOW);
	EXPECT(posted(SVC_DISP, EV_IN_SHOW) && inp.shown == SHOWN_HDMI, "%s",
	       "SHOW makes HDMI shown");
}

/*
 * a held HDMI timing of deep colour is shown as any other: without a DP source the path never left
 * the HDMI input, so nothing would bring it anew
 */
static void test_held_hdmi_deep(void)
{
	reset();
	select_in(SVC_INPUT_DP);
	hdmi_timing(1920u);
	svc_in_hdmi.deep = true;
	clear();
	select_in(SVC_INPUT_HDMI);
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && inp.shown == SHOWN_HDMI && svc_in.deep, "%s",
	       "select without a DP source: the held timing shown");
}

/* a DP description gone for now: a shown one parks black, path and bar stay, HDMI waits its turn */
static void test_dp_glitch(void)
{
	reset();
	hdmi_timing(1920u);
	dp_timing(1280u);
	clear();
	svc_input_dp(EV_IN_GLITCH);
	EXPECT(posts == 1u && posted(SVC_DISP, EV_IN_GLITCH) && holds == 0u && inp.dp_bar == 0u &&
		       inp.shown == SHOWN_DP,
	       "%s", "shown DP: parked, still its turn");
	EXPECT(svc_input_glitch_old() == 0u, "%s", "taken while the description is gone: a park");
	clear();
	dp_timing(1280u);
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && inp.shown == SHOWN_DP, "%s", "back: a new plan");
	/* the display takes EV_IN_TIMING first (lower number): the glitch behind it is old */
	svc_input_dp(EV_IN_GLITCH);
	dp_timing(1280u);
	EXPECT(svc_input_glitch_old() == 1u, "%s", "description back before the glitch is taken");
	EXPECT(svc_input_glitch_old() == 0u, "%s", "the next glitch counts again");
	svc_input_dp(EV_IN_GLITCH);
	clear();
	svc_input_dp(EV_IN_LOST);
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && inp.shown == SHOWN_HDMI && inp.dp_bar == 1u, "%s",
	       "gone for good: the HDMI picture, DP barred");
	EXPECT(svc_input_glitch_old() == 1u, "%s", "the DP glitch does not park the HDMI picture");
	svc_input_hdmi(EV_IN_GLITCH);
	EXPECT(svc_input_glitch_old() == 0u, "%s", "the HDMI receiver's own glitch parks it");
	/* a DP description held under select HDMI that goes: not shown by a later HDMI loss */
	reset();
	select_in(SVC_INPUT_HDMI);
	hdmi_timing(1920u);
	dp_timing(1280u);
	clear();
	svc_input_dp(EV_IN_GLITCH);
	EXPECT(posts == 0u && inp.dp_has == 0u, "%s", "held DP: nothing posted, not held any more");
}

/*
 * auto: a DP input refused or lost is barred from the path while HDMI is shown, until an accepted
 * DP description or a plug; with nothing shown it may take the path
 */
static void test_auto_bar(void)
{
	reset();
	hdmi_timing(1920u);
	dp_timing(1280u);
	svc_input_dp(EV_IN_LOST);
	EXPECT(inp.shown == SHOWN_HDMI && hold_arg == 1u, "%s", "HDMI shown, path held");
	clear();
	svc_input_dp(EV_IN_LOST);
	EXPECT(posts == 0u && inp.shown == SHOWN_HDMI && holds == 0u, "%s",
	       "a barred input's next refusal: nothing posted, path stays held (no ping-pong)");
	clear();
	hdmi_gone();
	EXPECT(hold_arg == 0u && svc_input_dp_retrain() == 1u, "%s",
	       "HDMI lost: path to DP, a training asked");
	EXPECT(svc_input_dp_retrain() == 0u, "%s", "asked once");
	clear();
	dp_timing(1366u);
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && inp.shown == SHOWN_DP, "%s", "DP shown after it");
	/* an accepted DP description ends the bar: shown over HDMI again (auto, newest wins) */
	svc_input_dp(EV_IN_LOST);
	hdmi_timing(1920u);
	EXPECT(inp.shown == SHOWN_HDMI && hold_arg == 1u, "%s", "lost again: HDMI shown, barred");
	clear();
	dp_timing(1280u);
	EXPECT(inp.shown == SHOWN_DP && inp.dp_bar == 0u && hold_arg == 0u, "%s",
	       "an accepted DP description ends the bar and is shown");
	/* a refusal (no description shown) while HDMI is shown bars the DP input as well */
	reset();
	hdmi_timing(1920u);
	clear();
	svc_input_dp(EV_IN_LOST);
	EXPECT(posts == 0u && hold_arg == 1u && inp.shown == SHOWN_HDMI, "%s",
	       "refused DP while HDMI shown: path held, nothing posted");
	clear();
	svc_input_dp_plug();
	EXPECT(hold_arg == 0u && svc_input_dp_retrain() == 0u, "%s",
	       "a new plug ends the bar without a training request");
	/* a source that stopped training may start anew: the path given back, then no longer held
	 */
	svc_input_dp(EV_IN_LOST);
	clear();
	n_release = 0u;
	svc_input_dp_quiet();
	EXPECT(n_release == 1u && hold_arg == 0u && inp.dp_bar == BAR_QUIET &&
		       svc_input_dp_retrain() == 0u && inp.shown == SHOWN_HDMI && posts == 0u,
	       "%s", "a quiet source: the bar ends, the HDMI picture stays, nothing asked");
	clear();
	svc_input_dp_quiet();
	EXPECT(n_release == 1u && holds == 0u, "%s", "no bar: a quiet source changes nothing");
	hdmi_gone();
	EXPECT(svc_input_dp_retrain() == 1u && inp.dp_bar == BAR_ON && inp.dp_held == 0u, "%s",
	       "HDMI lost after it: a training asked, as with the bar");
	svc_input_hdmi(EV_IN_STABLE);
	EXPECT(hold_arg == 0u, "%s", "an HDMI clock alone takes no path");
	(void)svc_input_hdmi_path();
	EXPECT(hold_arg == 1u, "%s", "HDMI only changed its mode: the path is its own again");
	svc_input_dp_plug();
	(void)svc_input_dp_retrain();
	hdmi_timing(1920u);
	hdmi_gone();
	EXPECT(svc_input_dp_retrain() == 0u, "%s", "HDMI lost without a bar before: nothing asked");
	/* a source that lost its link and trains at no interrupt */
	svc_input_dp_deaf();
	EXPECT(svc_input_dp_retrain() == 1u, "%s", "path not held: a training asked");
	hdmi_timing(1920u);
	svc_input_dp(EV_IN_LOST);
	EXPECT(hold_arg == 1u, "%s", "lost beside an HDMI picture: barred");
	svc_input_dp_deaf();
	EXPECT(hold_arg == 0u && inp.shown == SHOWN_HDMI && svc_input_dp_retrain() == 1u, "%s",
	       "the bar lifted for the deaf source: a training asked, the HDMI picture stays");
	svc_input_dp(EV_IN_LOST);
	svc_input_dp_deaf();
	EXPECT(hold_arg == 1u && svc_input_dp_retrain() == 0u, "%s",
	       "lost again: held for the HDMI picture, nothing asked");
	svc_input_dp_plug();
	svc_input_dp(EV_IN_LOST);
	svc_input_dp_deaf();
	EXPECT(hold_arg == 0u && svc_input_dp_retrain() == 1u, "%s", "a new plug-in: once more");
	svc_input_dp(EV_IN_LOST);
	hdmi_gone();
	EXPECT(svc_input_dp_retrain() == 1u, "%s", "asked when HDMI leaves");
	/* the quiet source trains again and is refused: barred as at first */
	hdmi_timing(1920u);
	svc_input_dp(EV_IN_LOST);
	svc_input_dp_quiet();
	svc_input_dp(EV_IN_LOST);
	EXPECT(inp.dp_bar == BAR_ON && hold_arg == 1u, "%s", "refused again: barred again");
	reset();
	svc_input_dp(EV_IN_LOST);
	n_release = 0u;
	svc_input_dp_quiet();
	EXPECT(n_release == 0u && inp.dp_bar == 1u, "%s",
	       "barred without an HDMI source: the DP input keeps its path");
	/*
	 * refused with nothing shown (its training took the path): an HDMI source takes it back
	 * for its measure (m4-9d review probable 3), not by its clock alone
	 */
	reset();
	svc_input_dp(EV_IN_LOST);
	EXPECT(holds == 0u, "%s", "nothing shown, no HDMI source: the path is left");
	svc_input_hdmi(EV_IN_STABLE);
	EXPECT(holds == 0u && posted(SVC_DISP, EV_IN_STABLE), "%s",
	       "HDMI clock stable: the path is left, STABLE passed on");
	(void)svc_input_hdmi_path();
	EXPECT(holds == 1u && hold_arg == 1u, "%s", "HDMI verified: path held for its measure");
	clear();
	svc_input_dp(EV_IN_LOST);
	EXPECT(posts == 0u && holds == 0u, "%s", "the DP source refused again: path stays held");
	hdmi_timing(1920u);
	EXPECT(inp.shown == SHOWN_HDMI && holds == 0u && posted(SVC_DISP, EV_IN_TIMING), "%s",
	       "HDMI shown, path already held");
	/* a timing change: HDMI measures again, the barred DP input stays off the path */
	clear();
	svc_input_hdmi(EV_IN_LOST);
	EXPECT(inp.shown == SHOWN_NONE && posted(SVC_DISP, EV_IN_LOST) && holds == 0u, "%s",
	       "HDMI re-measure: LOST, path stays held");
	hdmi_timing(1280u);
	EXPECT(inp.shown == SHOWN_HDMI && holds == 0u, "%s", "HDMI shown again, no path change");
	/* the HDMI source leaves (loss restart): idle, then LOST; the path goes to the DP input */
	clear();
	svc_input_hdmi_idle(E_OK);
	EXPECT(holds == 0u && posts == 0u, "%s",
	       "idle with HDMI shown: the LOST that follows decides");
	svc_input_hdmi(EV_IN_LOST);
	EXPECT(posts == 1u && posted(SVC_DISP, EV_IN_LOST) && hold_arg == 0u &&
		       svc_input_dp_retrain() == 1u,
	       "%s", "HDMI gone: one LOST, path to the barred DP input, a training asked");
	/* nothing shown: an HDMI source that never showed (outside the mode list) */
	clear();
	hdmi_found();
	EXPECT(holds == 1u && hold_arg == 1u, "%s", "a second HDMI source: path held again");
	clear();
	svc_input_hdmi_idle(E_OK);
	svc_input_hdmi(EV_IN_LOST);
	EXPECT(holds == 1u && hold_arg == 0u && posts == 0u && svc_input_dp_retrain() == 1u, "%s",
	       "HDMI outside the mode list: path back to DP, nothing posted");
	/* a held DP description (HDMI selected, then auto) is shown when the HDMI source leaves */
	reset();
	select_in(SVC_INPUT_HDMI);
	hdmi_timing(1920u);
	dp_timing(1280u);
	select_in(SVC_INPUT_AUTO);
	clear();
	svc_input_hdmi(EV_IN_LOST);
	EXPECT(inp.shown == SHOWN_NONE && holds == 0u && posted(SVC_DISP, EV_IN_LOST), "%s",
	       "barred auto, HDMI re-measure: the held DP description waits");
	clear();
	svc_input_hdmi_idle(E_OK);
	EXPECT(inp.shown == SHOWN_DP && posted(SVC_DISP, EV_IN_TIMING) && hold_arg == 0u &&
		       svc_in.t.h_active == 1280u,
	       "%s", "HDMI gone with nothing shown: the held DP description shown, path to DP");
	clear();
	svc_input_hdmi(EV_IN_LOST);
	EXPECT(posts == 0u && inp.shown == SHOWN_DP, "%s", "the LOST after it: nothing posted");
	/* a plug ends the bar: the new source keeps the path it trains on when an HDMI clock comes
	 */
	reset();
	svc_input_dp(EV_IN_LOST);
	EXPECT(inp.dp_bar == 1u, "%s", "refused with nothing shown: barred");
	svc_input_dp_plug();
	clear();
	hdmi_found();
	EXPECT(holds == 0u, "%s", "a new DP plug (no bar): an HDMI source does not take the path");
	/* its link trained without a stream (svc/svc_dp.c DP_STREAM_MS) while HDMI waits to measure
	 */
	svc_input_dp(EV_IN_LOST);
	EXPECT(holds == 1u && hold_arg == 1u && posts == 1u, "%s",
	       "no stream on its link: the waiting HDMI source gets the path, nothing posted");
	/* the same without an HDMI source: the path and the link stay, a late stream is shown */
	reset();
	svc_input_dp(EV_IN_LOST);
	dp_timing(1280u);
	EXPECT(holds == 0u && inp.shown == SHOWN_DP && inp.dp_bar == 0u &&
		       svc_input_dp_retrain() == 0u,
	       "%s", "a late stream, no HDMI source: shown, no path change, no training");
	/* HDMI selected and still measuring, a DP description held, then auto: HDMI keeps the path
	 */
	reset();
	select_in(SVC_INPUT_HDMI);
	dp_timing(1280u);
	hdmi_found();
	clear();
	select_in(SVC_INPUT_AUTO);
	EXPECT(inp.dp_bar == 1u && inp.shown == SHOWN_NONE && holds == 0u && posts == 0u, "%s",
	       "auto over a measuring HDMI source: DP barred, path stays held");
	hdmi_timing(1920u);
	EXPECT(inp.shown == SHOWN_HDMI && posted(SVC_DISP, EV_IN_TIMING), "%s", "HDMI shown");
}

/*
 * power.md "Two inputs": select DP over a locked HDMI source without a DP picture = no signal
 * from the select (D2, D3); a select that shows the held HDMI timing asks for the wake look (D1)
 */
static void test_power_held(void)
{
	uint16_t t = 50u;

	reset();
	now = 1000u;
	hdmi_timing(1920u);
	EXPECT(svc_input_hdmi_counts() == 1u, "%s", "auto, HDMI shown: counts");
	clear();
	now = 2000u;
	select_in(SVC_INPUT_DP);
	EXPECT(inp.shown == SHOWN_NONE && posted(SVC_DISP, EV_IN_LOST) && posted(SVC_LED, EV_RUN),
	       "%s", "select DP: nothing shown, searching LED");
	EXPECT(svc_input_hdmi_counts() == 0u, "%s", "select DP: the HDMI input does not count");
	now = 2100u;
	EXPECT(svc_input_nosig(&t) == 0u && t == 2000u, "%s", "no-signal origin = the select tick");
	t = 2100u;
	EXPECT(svc_input_nosig(&t) == 0u && t == 2100u, "%s", "select tick handed over once");
	clear();
	hdmi_timing(1280u);
	EXPECT(posts == 0u && svc_input_hdmi_counts() == 0u, "%s",
	       "a new HDMI timing under select DP: held, still no signal");
	clear();
	select_in(SVC_INPUT_AUTO);
	EXPECT(inp.shown == SHOWN_HDMI && posted(SVC_HDMI, EV_IN_PWR) &&
		       posted(SVC_DISP, EV_IN_TIMING),
	       "%s", "auto: held HDMI shown, the HDMI receiver asked for the wake look");
	EXPECT(svc_input_nosig(&t) == 1u && t == 2100u && svc_input_hdmi_counts() == 1u, "%s",
	       "HDMI shown again: wake, origin untouched");
	/* the DP input shown in auto: a held HDMI input's loss is no picture loss */
	clear();
	dp_timing(1366u);
	EXPECT(inp.shown == SHOWN_DP && svc_input_hdmi_counts() == 0u, "%s",
	       "DP shown over HDMI: the HDMI input does not count");
	clear();
	svc_input_dp(EV_IN_LOST);
	EXPECT(inp.shown == SHOWN_HDMI && posted(SVC_HDMI, EV_IN_PWR) &&
		       svc_input_hdmi_counts() == 1u,
	       "%s", "DP lost: held HDMI shown again, power look, counts");
	/* select HDMI: a DP source does not keep the panel on */
	select_in(SVC_INPUT_HDMI);
	hdmi_gone();
	dp_timing(1920u);
	EXPECT(inp.shown == SHOWN_NONE && svc_input_hdmi_counts() == 1u, "%s",
	       "select HDMI, DP held, no HDMI: the HDMI receiver's own rule");
	t = 9u;
	EXPECT(svc_input_nosig(&t) == 0u && t == 9u, "%s", "nothing shown: origin untouched");
	/* select DP with a held DP description: shown, no select tick */
	clear();
	now = 3000u;
	select_in(SVC_INPUT_DP);
	EXPECT(inp.shown == SHOWN_DP && inp.lost_due == 0u, "%s", "select DP: held DP shown");
	EXPECT(svc_input_nosig(&t) == 1u && t == 3000u, "%s", "DP shown: origin = now");
	/* select DP and back to auto before the HDMI receiver looked: no stale select tick later */
	reset();
	now = 4000u;
	hdmi_timing(1920u);
	select_in(SVC_INPUT_DP);
	select_in(SVC_INPUT_AUTO);
	EXPECT(inp.shown == SHOWN_HDMI && inp.lost_due == 0u, "%s",
	       "toggle: HDMI shown, no tick due");
	now = 9000u;
	hdmi_gone();
	t = 9000u;
	EXPECT(svc_input_nosig(&t) == 0u && t == 9000u, "%s",
	       "HDMI loss after a toggle: origin kept");
}

/*
 * power.md D4: the no-signal time is over with nothing shown: a select gives way
 * to auto when the input it bars holds a timing, and only then
 */
static void test_nopic(void)
{
	/* select DP, the HDMI source comes on later (the panel saves): shown again by auto */
	reset();
	select_in(SVC_INPUT_DP);
	EXPECT(svc_input_nopic() == 0u && k_in_req == 0u, "%s",
	       "select DP, no picture anywhere: the select stays");
	hdmi_timing(1920u);
	EXPECT(inp.shown == SHOWN_NONE, "%s", "the HDMI timing is held");
	clear();
	EXPECT(svc_input_nopic() == 1u && svc_input_asked() == SVC_INPUT_AUTO && k_in_req != 0u,
	       "%s", "auto is asked for");
	svc_input_pass();
	EXPECT(inp.sel == SVC_INPUT_AUTO && inp.shown == SHOWN_HDMI &&
		       posted(SVC_DISP, EV_IN_TIMING) && posted(SVC_HDMI, EV_IN_PWR),
	       "%s", "the held HDMI picture is shown, the panel wakes");
	/* select HDMI without an HDMI source, a DP picture held: the same */
	reset();
	select_in(SVC_INPUT_HDMI);
	dp_timing(1280u);
	EXPECT(inp.shown == SHOWN_NONE, "%s", "the DP timing is held");
	EXPECT(svc_input_nopic() == 1u, "%s", "auto is asked for");
	svc_input_pass();
	EXPECT(inp.sel == SVC_INPUT_AUTO && inp.shown == SHOWN_DP, "%s", "the DP picture is shown");
	/* a shown picture keeps its select; auto asks for nothing */
	reset();
	hdmi_timing(1920u);
	dp_timing(1280u);
	select_in(SVC_INPUT_HDMI);
	EXPECT(svc_input_nopic() == 0u && k_in_req == 0u && inp.sel == SVC_INPUT_HDMI, "%s",
	       "a shown input keeps its select");
	reset();
	EXPECT(svc_input_nopic() == 0u && k_in_req == 0u, "%s", "auto: nothing to ask for");
}

/* power.md D4: select DP, a trained link without a stream keeps an HDMI source unmeasured */
static void test_nopic_dp_idle(void)
{
	reset();
	select_in(SVC_INPUT_DP);
	hdmi_found();
	EXPECT(svc_input_nopic() == 0u, "%s", "an HDMI source waits, the link has its time");
	dp_idle = 1u;
	EXPECT(inp.dp_held == 0u && svc_input_nopic() == 1u, "%s",
	       "no stream on the link: auto is asked for");
	svc_input_pass();
	EXPECT(inp.sel == SVC_INPUT_AUTO && hold_arg == 1u, "%s", "auto: the path to HDMI");
	hdmi_timing(1920u);
	EXPECT(inp.shown == SHOWN_HDMI, "%s", "measured and shown");

	reset();
	dp_idle = 1u;
	select_in(SVC_INPUT_DP);
	EXPECT(svc_input_nopic() == 0u, "%s", "no HDMI source: the select stays");
	hdmi_found();
	svc_input_hdmi_idle(E_OK);
	EXPECT(svc_input_nopic() == 0u, "%s", "the HDMI source gone: the select stays");
	hdmi_found();
	select_in(SVC_INPUT_HDMI);
	EXPECT(svc_input_nopic() == 0u, "%s", "select HDMI: it measures, the select stays");

	/* the partner's 10 s count here too */
	reset();
	dp_idle = 1u;
	pd_dp = PD_DP_CONFIGURED;
	hdmi_timing(1920u);
	select_in(SVC_INPUT_DP);
	svc_input_hdmi(EV_IN_LOST); /* measures again: a source, no timing */
	now = (uint16_t)(now + DP_WAIT_MS - 1u);
	EXPECT(svc_input_nopic() == 0u, "%s", "the attached partner keeps its 10 s");
	now++;
	EXPECT(svc_input_nopic() == 1u, "%s", "its time is over: auto is asked for");
	pd_dp = 0u;
	dp_idle = 0u;
}

/*
 * power.md D4: a selected DP input with its partner attached has DP_WAIT_MS from the select or its
 * loss (its training would lose the receive path), once and not again when the tick wraps
 */
static void test_nopic_dp_wait(void)
{
	/* select DP over the shown HDMI picture, the partner trains slowly */
	reset();
	pd_dp = PD_DP_CONFIGURED;
	now = 60000u;
	hdmi_timing(1920u);
	select_in(SVC_INPUT_DP);
	EXPECT(inp.shown == SHOWN_NONE && inp.hdmi_has != 0u, "%s", "the HDMI picture is held");
	now = (uint16_t)(now + DP_WAIT_MS - 1u);
	EXPECT(svc_input_nopic() == 0u && k_in_req == 0u && inp.dp_held == 0u, "%s",
	       "the partner keeps the path while it trains");
	now++;
	EXPECT(svc_input_nopic() == 1u, "%s", "its time is over: auto is asked for");
	/* no HDMI picture at the end of the time: the wait does not come back by the tick wrap */
	reset();
	hdmi_timing(1920u);
	select_in(SVC_INPUT_DP);
	now = (uint16_t)(now + DP_WAIT_MS);
	hdmi_gone();
	EXPECT(svc_input_nopic() == 0u, "%s", "no picture anywhere: nothing to ask for");
	now = inp.t_lost;
	hdmi_timing(1920u);
	EXPECT(svc_input_nopic() == 1u, "%s", "a wrapped tick starts no second wait");
	/* the DP picture is lost under select DP (a mode change of the source): the same time */
	reset();
	dp_timing(1280u);
	select_in(SVC_INPUT_DP);
	hdmi_timing(1920u);
	svc_input_dp(EV_IN_LOST);
	now = (uint16_t)(now + DP_WAIT_MS - 1u);
	EXPECT(svc_input_nopic() == 0u, "%s", "DP loss: the source may train again");
	/* it trains when the time is over: up to DP_WAIT_MORE_MS more */
	dp_trains = 1u;
	now++;
	EXPECT(svc_input_nopic() == 0u && k_in_req == 0u && inp.dp_held == 0u, "%s",
	       "a training source keeps the path");
	now = (uint16_t)(now + DP_WAIT_MORE_MS - 1u);
	EXPECT(svc_input_nopic() == 0u, "%s", "up to the end of the time more");
	now++;
	EXPECT(svc_input_nopic() == 1u, "%s", "a source that only trains: auto is asked for");
	/* its picture comes in that time: the select stays */
	reset();
	dp_timing(1280u);
	select_in(SVC_INPUT_DP);
	hdmi_timing(1920u);
	svc_input_dp(EV_IN_LOST);
	now = (uint16_t)(now + DP_WAIT_MS + 1u);
	EXPECT(svc_input_nopic() == 0u, "%s", "trains: no auto");
	dp_timing(1280u);
	EXPECT(svc_input_nopic() == 0u && inp.shown == SHOWN_DP && inp.sel == SVC_INPUT_DP, "%s",
	       "its picture is shown, the select stayed");
	/* it slept through the time: auto at once, and its next loss has the whole time again */
	svc_input_dp(EV_IN_LOST);
	dp_trains = 0u;
	now = (uint16_t)(now + DP_WAIT_MS - 1u);
	EXPECT(svc_input_nopic() == 0u, "%s", "a new loss: the whole time");
	/* the partner leaves: no wait */
	pd_dp = 0u;
	EXPECT(svc_input_nopic() == 1u, "%s", "no partner: auto is asked for");
}

/*
 * the HDMI signal off: the clock detector reports a clock again and again, no
 * lock is ever verified; the DP source asked to train keeps the path until its picture is there
 */
static void test_false_clock(void)
{
	unsigned int i;

	reset();
	hdmi_timing(1920u);
	svc_input_dp(EV_IN_LOST);
	svc_input_dp_quiet();
	hdmi_gone();
	EXPECT(svc_input_dp_retrain() == 1u && inp.dp_held == 0u, "%s",
	       "HDMI off: the DP source is asked to train");
	clear();
	for (i = 0u; i < 20u; i++) {
		svc_input_hdmi(EV_IN_STABLE);
		hdmi_gone();
	}
	EXPECT(holds == 0u && svc_input_dp_retrain() == 0u && inp.shown == SHOWN_NONE, "%s",
	       "clocks without a source: the path stays, nothing asked again");
	dp_timing(1280u);
	EXPECT(inp.shown == SHOWN_DP && inp.dp_bar == 0u, "%s", "the DP picture is shown");
	/* select DP, its link without a stream: such a clock is no source that waits */
	reset();
	dp_idle = 1u;
	select_in(SVC_INPUT_DP);
	svc_input_hdmi(EV_IN_STABLE);
	EXPECT(svc_input_nopic() == 0u, "%s", "an HDMI clock alone: the select stays");
	dp_idle = 0u;
}

/* the input select: HDMI / DP only, back to auto, a bad value refused */
static void test_select(void)
{
	reset();
	hdmi_timing(1920u);
	dp_timing(1280u);
	clear();
	select_in(SVC_INPUT_HDMI);
	EXPECT(inp.shown == SHOWN_HDMI && posted(SVC_DISP, EV_IN_TIMING) && hold_arg == 1u, "%s",
	       "select HDMI: held HDMI timing shown, path held");
	EXPECT(svc_in.t.h_active == 1920u, "%s", "svc_in = HDMI copy");
	clear();
	dp_timing(1280u);
	EXPECT(posts == 0u && inp.shown == SHOWN_HDMI, "%s", "DP held while HDMI is selected");
	svc_input_dp(EV_IN_LOST);
	clear();
	select_in(SVC_INPUT_DP);
	EXPECT(inp.shown == SHOWN_NONE && posted(SVC_DISP, EV_IN_LOST) && posted(SVC_LED, EV_RUN),
	       "%s", "select DP without a DP timing: LOST, searching");
	EXPECT(hold_arg == 0u && svc_input_dp_retrain() == 1u, "%s",
	       "path to DP, a training asked");
	clear();
	hdmi_timing(1024u);
	svc_input_hdmi(EV_IN_STABLE);
	EXPECT(posts == 0u && inp.shown == SHOWN_NONE, "%s", "HDMI events held while DP selected");
	dp_timing(1280u);
	EXPECT(inp.shown == SHOWN_DP && posted(SVC_DISP, EV_IN_TIMING), "%s", "DP shown");
	clear();
	svc_input_dp(EV_IN_LOST);
	EXPECT(inp.shown == SHOWN_NONE && posted(SVC_DISP, EV_IN_LOST) && holds == 0u, "%s",
	       "DP selected: its loss shows nothing, path kept");
	dp_timing(1280u);
	clear();
	select_in(SVC_INPUT_AUTO);
	EXPECT(posts == 0u && inp.shown == SHOWN_DP, "%s", "auto keeps the shown input");
	clear();
	select_in(SVC_INPUT_DP + 1u);
	EXPECT(posts == 0u && inp.sel == SVC_INPUT_AUTO && k_in_req == 0u, "%s",
	       "a bad select is refused (and taken: the next one may come)");
	/* the debug command's request (INT1: k_in_req = s + 1) is taken as svc_input_select()'s */
	clear();
	k_in_req = (uint8_t)(DBG_INPUT_HDMI + 1u);
	svc_input_pass();
	EXPECT(inp.sel == SVC_INPUT_HDMI && k_in_req == 0u && inp.shown == SHOWN_HDMI &&
		       posted(SVC_DISP, EV_IN_TIMING),
	       "%s", "C5 40 01 takes HDMI at the next pass: the held HDMI timing is shown");
	select_in(SVC_INPUT_AUTO);
	clear();
	svc_input_pass();
	EXPECT(posts == 0u && holds == 0u, "%s", "a pass without a request does nothing");
	/* HDMI selected with a DP description held, then auto: HDMI stays, its loss shows DP */
	reset();
	select_in(SVC_INPUT_HDMI);
	hdmi_timing(1920u);
	dp_timing(1280u);
	clear();
	select_in(SVC_INPUT_AUTO);
	EXPECT(posts == 0u && inp.shown == SHOWN_HDMI && hold_arg == 1u, "%s",
	       "auto over a shown HDMI input: kept, path still held");
	clear();
	hdmi_gone();
	EXPECT(inp.shown == SHOWN_DP && posted(SVC_DISP, EV_IN_TIMING) && hold_arg == 0u, "%s",
	       "HDMI lost: the held DP description shown, path to DP");
	EXPECT(svc_in.t.h_active == 1280u, "%s", "svc_in = DP copy");
}

/* the DP receiver's refusal told, its timing published before */
static uint8_t dp_refused(uint16_t h_active)
{
	svc_in_dp.t.h_active = h_active;
	svc_in_dp.known = true;
	return svc_input_dp_refused();
}

/* a description the DP receiver refused: shown for the refused card, or a loss */
static void test_refused(void)
{
	struct mode_decision XDATA d;
	uint16_t t = 0u;

	/* auto, no HDMI source: shown, the path stays, no power saving */
	reset();
	memset(&d, 0, sizeof(d));
	EXPECT(dp_refused(3840u) == 1u && inp.shown == SHOWN_DP && posted(SVC_DISP, EV_IN_TIMING) &&
		       !posted(SVC_DISP, EV_IN_LOST) && holds == 0u,
	       "%s", "auto, nothing else: shown, the path untouched");
	EXPECT(svc_input_refused(&d) == 1u && d.reason == POLICY_REASON_HT_COUNTER, "%s",
	       "the display service gets the reason");
	now = 700u;
	EXPECT(svc_in.known && svc_in.t.h_active == 3840u && svc_input_nosig(&t) == 1u &&
		       t == 700u && svc_input_named() == SVC_NAMED_DP,
	       "%s", "its timing in svc_in, no saving, named USB-C");
	EXPECT(svc_input_dp_retrain() == 0u, "%s", "no new training asked");
	/* an HDMI source comes: the path at its verify, the picture at its timing */
	clear();
	hdmi_found();
	EXPECT(holds == 1u && hold_arg == 1u && inp.shown == SHOWN_DP, "%s",
	       "HDMI source verified: the path to HDMI, the card stays");
	svc_input_dp(EV_IN_GLITCH); /* the link ended */
	EXPECT(svc_input_hdmi_counts() == 1u, "%s", "the HDMI input may be shown");
	clear();
	hdmi_timing(1920u);
	EXPECT(inp.shown == SHOWN_HDMI && posted(SVC_DISP, EV_IN_TIMING) &&
		       svc_in.t.h_active == 1920u && svc_input_refused(&d) == 0u,
	       "%s", "the HDMI picture in place of the card, planned as ever");
	clear();
	svc_input_dp(EV_IN_LOST);
	EXPECT(posts == 0u && inp.shown == SHOWN_HDMI && inp.dp_ref == 0u && hold_arg == 1u, "%s",
	       "the DP loss after it changes nothing, DP barred");

	/* auto with an HDMI source, shown or not measured yet: a loss as before */
	clear();
	EXPECT(dp_refused(3840u) == 0u && posts == 0u && inp.shown == SHOWN_HDMI &&
		       inp.dp_has == 0u && inp.dp_bar == BAR_ON,
	       "%s", "HDMI shown: barred, no card");
	reset();
	path_look = IN_PATH_DP;
	hdmi_found();
	clear();
	EXPECT(dp_refused(3840u) == 0u && inp.shown == SHOWN_NONE && hold_arg == 1u, "%s",
	       "an HDMI source waits: barred, the path to it");
	path_look = IN_PATH_HDMI;

	/* an accepted description after a refused one */
	reset();
	(void)dp_refused(3840u);
	clear();
	dp_timing(1280u);
	EXPECT(inp.shown == SHOWN_DP && svc_input_refused(&d) == 0u && inp.dp_bar == 0u &&
		       posted(SVC_DISP, EV_IN_TIMING),
	       "%s", "accepted: planned, no bar");
	(void)dp_refused(3840u);
	svc_input_dp(EV_IN_LOST);
	EXPECT(inp.shown == SHOWN_NONE && posted(SVC_DISP, EV_IN_LOST) &&
		       svc_input_refused(&d) == 0u && !svc_in.known,
	       "%s", "the refused stream gone: nothing shown");

	/* DP selected with an HDMI picture held: the card stays; auto then goes to HDMI */
	reset();
	hdmi_timing(1920u);
	select_in(SVC_INPUT_DP);
	clear();
	EXPECT(dp_refused(3840u) == 1u && inp.shown == SHOWN_DP && inp.dp_bar == 0u &&
		       svc_input_hdmi_counts() == 0u && holds == 0u,
	       "%s", "DP selected: shown over a held HDMI picture");
	hdmi_timing(1920u);
	EXPECT(inp.shown == SHOWN_DP, "%s", "DP selected: an HDMI timing is held");
	clear();
	select_in(SVC_INPUT_AUTO);
	EXPECT(inp.shown == SHOWN_HDMI && svc_in.t.h_active == 1920u && hold_arg == 1u &&
		       inp.dp_bar == BAR_ON,
	       "%s", "auto: the HDMI picture in place of the card");
	/* the same without an HDMI source: the card stays, and one that comes is shown */
	reset();
	select_in(SVC_INPUT_DP);
	(void)dp_refused(3840u);
	clear();
	select_in(SVC_INPUT_AUTO);
	EXPECT(posts == 0u && inp.shown == SHOWN_DP && holds == 0u, "%s", "auto: the card stays");
	hdmi_found();
	hdmi_timing(1920u);
	EXPECT(inp.shown == SHOWN_HDMI, "%s", "an HDMI source after it is shown");
	/* HDMI selected: never shown */
	reset();
	select_in(SVC_INPUT_HDMI);
	clear();
	EXPECT(dp_refused(3840u) == 0u && inp.shown == SHOWN_NONE && inp.dp_has == 0u, "%s",
	       "HDMI selected: a loss");
}

/*
 * the HDMI receiver's path look is the DP receiver's (spec/dp/README.md "Input select"); back on
 * HDMI it is KEEP when the HDMI input stayed shown without a new plan, else BACK
 */
static void test_hdmi_path(void)
{
	reset();
	path_look = IN_PATH_HDMI;
	EXPECT(svc_input_hdmi_path() == SVC_PATH_HDMI, "path HDMI: the HDMI look runs");
	hdmi_timing(2048u);
	path_look = IN_PATH_HDMI;
	(void)svc_input_hdmi_path(); /* the HDMI plan seen on the HDMI path */
	path_look = IN_PATH_DP;
	dp_status = IN_ST_LOCKED;
	EXPECT(svc_input_hdmi_path() == SVC_PATH_DP, "path DP: the HDMI look holds");
	path_look = IN_PATH_BACK;
	EXPECT(svc_input_hdmi_path() == SVC_PATH_KEEP, "path back, HDMI shown all along: KEEP");
	path_look = IN_PATH_DP;
	(void)svc_input_hdmi_path();
	dp_timing(1920u);         /* the DP input shown */
	svc_input_dp(EV_IN_LOST); /* and lost: the held HDMI timing again, a new plan */
	path_look = IN_PATH_BACK;
	EXPECT(svc_input_hdmi_path() == SVC_PATH_BACK, "path back after a moved feed: BACK");
	path_look = IN_PATH_HDMI;
	dp_status = IN_ST_NONE;
}

/*
 * grace (spec/dp/README.md "Input select"): while the DP training runs the park is refused for
 * 42 ms (one 24 Hz frame) from the first DP look; a trained link or a longer DP time parks; a
 * picture kept through the grace gets EV_DISP_ARMED with KEEP, a parked one or one never asked
 * for does not; a look on the HDMI path ends the grace
 */
static void test_hdmi_path_grace(void)
{
	reset();
	hdmi_timing(1920u);
	path_look = IN_PATH_HDMI;
	(void)svc_input_hdmi_path();
	dp_status = IN_ST_CLOCK; /* the DP source trains */
	path_look = IN_PATH_DP;
	now = 1000u;
	EXPECT(svc_input_hdmi_path() == SVC_PATH_DP, "%s", "path DP: DP");
	EXPECT(svc_input_hdmi_park() == 0u, "%s", "first DP look while training: no park");
	now = 1042u;
	(void)svc_input_hdmi_path();
	EXPECT(svc_input_hdmi_park() == 0u, "%s", "42 ms DP: still no park");
	path_look = IN_PATH_BACK;
	clear();
	EXPECT(svc_input_hdmi_path() == SVC_PATH_KEEP, "%s", "back, shown all along: KEEP");
	EXPECT(posted(SVC_HDMI, EV_DISP_ARMED), "%s", "kept through the grace: armed again");
	path_look = IN_PATH_DP;
	now = 2000u;
	(void)svc_input_hdmi_path();
	EXPECT(svc_input_hdmi_park() == 0u, "%s", "a new DP time: the grace again");
	now = 2043u;
	EXPECT(svc_input_hdmi_park() == 1u, "%s", "longer than 42 ms DP: park");
	path_look = IN_PATH_BACK;
	clear();
	EXPECT(svc_input_hdmi_path() == SVC_PATH_KEEP && !posted(SVC_HDMI, EV_DISP_ARMED), "%s",
	       "parked: KEEP without an arm (the glitch class returns it)");
	path_look = IN_PATH_DP;
	now = 3000u;
	(void)svc_input_hdmi_path();
	dp_status = IN_ST_LOCKED;
	EXPECT(svc_input_hdmi_park() == 1u, "%s", "trained link inside the grace: park");
	dp_status = IN_ST_CLOCK;
	path_look = IN_PATH_BACK;
	(void)svc_input_hdmi_path();
	path_look = IN_PATH_DP; /* a DP time with no park asked (picture not armed) */
	(void)svc_input_hdmi_path();
	path_look = IN_PATH_BACK;
	clear();
	EXPECT(svc_input_hdmi_path() == SVC_PATH_KEEP && !posted(SVC_HDMI, EV_DISP_ARMED), "%s",
	       "no park asked: no arm");
	path_look = IN_PATH_HDMI; /* a look on the HDMI path ends it */
	(void)svc_input_hdmi_path();
	path_look = IN_PATH_DP;
	now = 4000u;
	(void)svc_input_hdmi_path();
	now = 4042u;
	EXPECT(svc_input_hdmi_park() == 0u, "%s", "grace counted from the new DP look");
	/* a moved feed: BACK, no arm */
	svc_input_hdmi(EV_IN_TIMING); /* a new plan of the HDMI input */
	path_look = IN_PATH_BACK;
	clear();
	EXPECT(svc_input_hdmi_path() == SVC_PATH_BACK && !posted(SVC_HDMI, EV_DISP_ARMED), "%s",
	       "moved feed after a grace: BACK, no arm");
	/* near the tick wrap */
	path_look = IN_PATH_DP;
	now = 0xFFF0u;
	(void)svc_input_hdmi_path();
	now = (uint16_t)(0xFFF0u + 42u);
	EXPECT(svc_input_hdmi_park() == 0u, "%s", "42 ms grace over the wrap");
	now = (uint16_t)(0xFFF0u + 43u);
	EXPECT(svc_input_hdmi_park() == 1u, "%s", "park after 42 ms over the wrap");
	path_look = IN_PATH_HDMI;
	(void)svc_input_hdmi_path();
	/* an HDMI loss, a new timing or a picture shown again restarts the count (review, m4-16) */
	dp_status = IN_ST_CLOCK; /* the DP source still trains */
	path_look = IN_PATH_DP;
	now = 5000u;
	(void)svc_input_hdmi_path();
	EXPECT(svc_input_hdmi_park() == 0u, "%s", "DP time of the old picture: no park");
	svc_input_hdmi(EV_IN_LOST); /* a loss inside the same DP time */
	now = 5100u;
	(void)svc_input_hdmi_path();
	EXPECT(svc_input_hdmi_park() == 0u, "%s", "after a loss: the grace from this look");
	now = 5143u;
	EXPECT(svc_input_hdmi_park() == 1u, "%s", "43 ms after that look: park");
	hdmi_timing(1920u); /* a new timing (re-lock) inside the same DP time */
	now = 5200u;
	(void)svc_input_hdmi_path();
	EXPECT(svc_input_hdmi_park() == 0u, "%s", "after a new timing: the grace again");
	svc_input_hdmi(EV_IN_SHOW); /* the picture shown again */
	now = 5300u;
	(void)svc_input_hdmi_path();
	EXPECT(svc_input_hdmi_park() == 0u, "%s", "after a picture shown again: the grace again");
	svc_input_hdmi(EV_IN_STABLE); /* no new picture: the count goes on */
	now = 5343u;
	(void)svc_input_hdmi_path();
	EXPECT(svc_input_hdmi_park() == 1u, "%s", "EV_IN_STABLE keeps the count: park");
	/* kept through a grace, then shown again: the new plan's BACK, no arm of the old grace */
	path_look = IN_PATH_HDMI;
	(void)svc_input_hdmi_path();
	path_look = IN_PATH_DP;
	now = 6000u;
	(void)svc_input_hdmi_path();
	EXPECT(svc_input_hdmi_park() == 0u, "%s", "kept inside the grace");
	svc_input_hdmi(EV_IN_SHOW);
	path_look = IN_PATH_BACK;
	clear();
	EXPECT(svc_input_hdmi_path() == SVC_PATH_BACK && !posted(SVC_HDMI, EV_DISP_ARMED), "%s",
	       "kept, then shown again: BACK, no arm");
	path_look = IN_PATH_HDMI;
	dp_status = IN_ST_NONE;
	now = 100u;
}

/* the input the OSD's Input lines name: the shown one, else the select's, else (auto) the last */
static void test_named(void)
{
	reset();
	EXPECT(svc_input_named() == SVC_NAMED_HDMI, "%s", "nothing shown yet: HDMI");
	dp_timing(1920u);
	EXPECT(svc_input_named() == SVC_NAMED_DP, "%s", "DP shown");
	svc_input_dp(EV_IN_LOST);
	EXPECT(inp.shown == SHOWN_NONE && svc_input_named() == SVC_NAMED_DP, "%s",
	       "auto, nothing shown: the DP input shown last");
	hdmi_timing(1024u);
	EXPECT(svc_input_named() == SVC_NAMED_HDMI, "%s", "HDMI shown");
	hdmi_gone();
	EXPECT(svc_input_named() == SVC_NAMED_HDMI, "%s", "auto, nothing shown: HDMI shown last");
	select_in(SVC_INPUT_DP);
	EXPECT(inp.shown == SHOWN_NONE && svc_input_named() == SVC_NAMED_DP, "%s",
	       "select DP, nothing shown: DP");
	svc_input_select(SVC_INPUT_HDMI);
	EXPECT(svc_input_named() == SVC_NAMED_DP, "%s", "a request not taken yet does not count");
	svc_input_pass();
	EXPECT(svc_input_named() == SVC_NAMED_HDMI, "%s", "select HDMI taken: HDMI");
	dp_timing(1280u);
	EXPECT(inp.shown == SHOWN_NONE && svc_input_named() == SVC_NAMED_HDMI, "%s",
	       "select HDMI, a held DP timing: still HDMI");
	select_in(SVC_INPUT_AUTO);
	EXPECT(inp.shown == SHOWN_DP && svc_input_named() == SVC_NAMED_DP, "%s",
	       "auto shows the held DP input: DP");
}

/* the select the menu shows: a waiting request first, else the select in force */
static void test_asked(void)
{
	reset();
	EXPECT(svc_input_asked() == SVC_INPUT_AUTO, "%s", "starts auto");
	k_in_req = (uint8_t)(DBG_INPUT_DP + 1u); /* C5 40 02 not taken yet */
	EXPECT(svc_input_asked() == SVC_INPUT_DP, "%s", "the waiting request counts");
	svc_input_pass();
	EXPECT(k_in_req == 0u && svc_input_asked() == SVC_INPUT_DP, "%s", "taken: in force");
	svc_input_select(SVC_INPUT_HDMI);
	EXPECT(svc_input_asked() == SVC_INPUT_HDMI, "%s", "the menu's request counts");
	svc_input_pass();
	k_in_req = (uint8_t)(SVC_INPUT_DP + 2u); /* not a select: svc_input_pass refuses it */
	EXPECT(svc_input_asked() == SVC_INPUT_HDMI, "%s", "a refused request does not count");
	svc_input_pass();
	EXPECT(svc_input_asked() == SVC_INPUT_HDMI && inp.sel == SVC_INPUT_HDMI, "%s",
	       "refused: the select stays");
}

/*
 * A clock without data on the DP input's path is the path's own after three tries
 * in a row; another loss reason or the path back ends that
 */
static void test_free_clock(void)
{
	uint8_t n;

	reset();
	path_look = IN_PATH_DP;
	EXPECT(svc_input_hdmi_free() == 0u, "%s", "no try yet: a clock is taken");
	for (n = 0u; n < FREE_TRIES; n++) {
		EXPECT(svc_input_hdmi_free() == 0u, "%s", "too few tries: a clock is taken");
		svc_input_hdmi_idle(E_VIDEO);
	}
	EXPECT(svc_input_hdmi_free() == 1u, "%s", "three clocks without data: the path's own");
	path_look = IN_PATH_HDMI;
	EXPECT(svc_input_hdmi_free() == 0u, "%s", "the path is HDMI: a clock is a source's");
	path_look = IN_PATH_DP;
	for (n = 0u; n < UINT8_MAX; n++)
		svc_input_hdmi_idle(E_VIDEO);
	EXPECT(svc_input_hdmi_free() == 1u, "%s", "the count of the tries does not wrap");
	svc_input_hdmi_idle(E_OK);
	EXPECT(svc_input_hdmi_free() == 0u, "%s", "another loss: the tries count from 0");
	svc_input_hdmi_idle(E_CDR);
	svc_input_hdmi_idle(E_VIDEO);
	EXPECT(svc_input_hdmi_free() == 0u, "%s", "two tries after it: a clock is taken");
	svc_input_hdmi_idle(E_CDR);
	EXPECT(svc_input_hdmi_free() == 1u, "%s", "lanes off the clock count too");
	(void)svc_input_hdmi_path();
	EXPECT(svc_input_hdmi_free() == 0u, "%s", "a verified source: the tries count from 0");
	path_look = IN_PATH_HDMI;
	for (n = 0u; n < FREE_TRIES; n++)
		svc_input_hdmi_idle(E_CDR);
	path_look = IN_PATH_DP;
	EXPECT(svc_input_hdmi_free() == 0u, "%s", "losses on the HDMI path do not count");
	for (n = 0u; n < FREE_TRIES; n++)
		svc_input_hdmi_idle(E_CDR);

	/* the counts the path's own clock, then the bench's HDMI source */
	det_inits = 0u;
	det_count = 1713u;
	EXPECT(svc_input_hdmi_still(1707u) == 1u && det_inits == 0u, "%s", "the same clock");
	det_count = 3654u;
	EXPECT(svc_input_hdmi_still(1707u) == 0u && det_inits == 1u && svc_input_hdmi_free() == 0u,
	       "%s", "another clock: the detector starts again, the tries count from 0");
	for (n = 0u; n < FREE_TRIES; n++)
		svc_input_hdmi_idle(E_CDR);
	det_count = 1707u;
	path_look = IN_PATH_HDMI;
	EXPECT(svc_input_hdmi_still(1707u) == 0u && det_inits == 2u, "%s", "the path is back");
	path_look = IN_PATH_DP;
	EXPECT(svc_input_hdmi_free() == 0u, "%s", "and DP again: the tries count from 0");
	path_look = IN_PATH_HDMI;
}

int main(void)
{
	test_hdmi_alone();
	test_hdmi_lost_known();
	test_dp_over_hdmi();
	test_dp_alone();
	test_dp_glitch();
	test_held_hdmi_lost();
	test_held_hdmi_deep();
	test_auto_bar();
	test_select();
	test_refused();
	test_power_held();
	test_nopic();
	test_nopic_dp_wait();
	test_false_clock();
	test_free_clock();
	test_nopic_dp_idle();
	test_hdmi_path();
	test_hdmi_path_grace();
	test_named();
	test_asked();
	return expect_summary("test_svc_input");
}
