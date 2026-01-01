// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the input service of an image with three inputs (svc/svc_input.c with SILMA_DP and
 * SILMA_VGA): HDMI, the DP receiver and the analog input take turns. With auto a DP source trains
 * beside an analog picture and takes its place, the analog picture comes back when the DP input
 * fails or goes, and an HDMI source waits behind it; the auto bar keeps a DP source that fails
 * from an analog picture as from an HDMI one, and does not flip between its states. Each select
 * shows its input alone.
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
/* the image with three inputs (also for the style gate's cppcheck, which has no -D) */
#ifndef SILMA_DP
#define SILMA_DP 1
#endif
#ifndef SILMA_VGA
#define SILMA_VGA 1
#endif
/* the request byte of the input select (kernel/xram_abs.c in the image) */
volatile uint8_t XDATA k_in_req;

#include "svc/svc_input.c"

/* the HDMI receiver's published timing (svc/svc_hdmi.c in the image) */
struct svc_in_timing XDATA svc_in_hdmi;

#define POSTS_MAX 32u
static uint8_t post_svc[POSTS_MAX];
static uint8_t post_ev[POSTS_MAX];
static unsigned int posts;
static uint16_t now = 100u;

/* the two inputs beside HDMI, as their drivers answer */
static struct {
	uint8_t path_dp; /* the receive path is the DP input's */
	uint8_t flipped; /* it changed since the last look */
	uint8_t held;
	uint8_t status;
	uint8_t idle;
	unsigned int holds;
} dp;

static struct {
	uint8_t held;
	uint8_t path;
	uint8_t status;
	unsigned int again; /* its picture was set up anew */
} vga;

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

void in_dp_path_release(void)
{
	if (dp.path_dp != 0u)
		dp.flipped = 1u;
	dp.path_dp = 0u;
}

void in_dp_path_hold(uint8_t h)
{
	dp.holds++;
	dp.held = h;
	if (h != 0u) {
		in_dp_path_release();
		dp.status = IN_ST_NONE; /* its link ends with the path */
	}
}

uint8_t in_dp_path_look(void)
{
	uint8_t was = dp.flipped;

	dp.flipped = 0u;
	if (dp.path_dp != 0u)
		return IN_PATH_DP;
	return was != 0u ? IN_PATH_BACK : IN_PATH_HDMI;
}

uint8_t in_dp_status(void)
{
	return dp.status;
}

uint8_t pd_sink_dp(uint8_t XDATA *pin)
{
	(void)pin;
	return PD_DP_OFF;
}

static uint16_t det_count; /* hdmirx_clkdet_count() answer */

uint16_t hdmirx_clkdet_count(void)
{
	return det_count;
}

void hdmirx_clkdet_init(void)
{
}

uint8_t svc_dp_idle(void)
{
	return dp.idle;
}

static uint8_t src_trains; /* svc_dp_trains() answer */

uint8_t svc_dp_trains(void)
{
	return src_trains;
}

void svc_dp_refusal(struct mode_decision XDATA *d)
{
	d->reason = POLICY_REASON_HT_COUNTER;
}

void svc_vga_refusal(struct mode_decision XDATA *d)
{
	d->reason = POLICY_REASON_STREAM;
}

void in_vga_path_hold(uint8_t h)
{
	if (vga.held != 0u && h == 0u && vga.path == 0u && vga.status == IN_ST_VIDEO)
		vga.again++;
	vga.held = h;
}

void in_vga_path_release(void)
{
	vga.path = 0u;
}

uint8_t in_vga_path(void)
{
	return vga.path;
}

uint8_t in_vga_status(void)
{
	return vga.status;
}

static bool posted(uint8_t svc, uint8_t ev)
{
	unsigned int i;

	for (i = 0u; i < posts && i < POSTS_MAX; i++)
		if (post_svc[i] == svc && post_ev[i] == ev)
			return true;
	return false;
}

/* passes of the kernel: the DP receiver's look, then the analog input's */
static void run(unsigned int ms)
{
	while (ms-- > 0u) {
		now++;
		svc_input_pass();
		svc_input_vga_pass();
	}
}

/* syncs of an analog source are there: it takes the capture input when it may, and is measured */
static void vga_comes(void)
{
	if (vga.status < IN_ST_LOCKED)
		vga.status = IN_ST_LOCKED;
	run(1u);
	if (vga.held != 0u)
		return;
	vga.path = 1u;
	vga.status = IN_ST_VIDEO;
	run(1u);
	svc_in_vga.t.h_active = 1024u;
	svc_in_vga.known = true;
	svc_input_vga(EV_IN_TIMING);
}

static void vga_goes(void)
{
	vga.status = IN_ST_NONE;
	svc_input_vga(EV_IN_GLITCH);
	svc_input_vga(EV_IN_LOST);
	run(1u);
}

/* a DP source trains: only a path that is not held gives a link */
static void dp_trains(void)
{
	if (dp.held != 0u)
		return;
	dp.path_dp = 1u;
	dp.flipped = 0u;
	dp.status = IN_ST_LOCKED;
	run(1u);
}

static void dp_stream(void)
{
	dp.status = IN_ST_VIDEO;
	svc_in_dp.t.h_active = 2048u;
	svc_in_dp.known = true;
	svc_input_dp(EV_IN_TIMING);
	run(1u);
}

static void dp_goes(void)
{
	dp.status = IN_ST_NONE;
	in_dp_path_release();
	svc_input_dp(EV_IN_LOST);
	run(1u);
}

/* the HDMI receiver asks for its measure, and publishes when it gets it */
static uint8_t hdmi_comes(void)
{
	uint8_t p = svc_input_hdmi_path();

	if (p == SVC_PATH_DP)
		return p;
	svc_in_hdmi.t.h_active = 1920u;
	svc_in_hdmi.known = true;
	svc_input_hdmi(EV_IN_TIMING);
	run(1u);
	return p;
}

static void hdmi_goes(void)
{
	svc_input_hdmi_idle(E_OK);
	svc_input_hdmi(EV_IN_LOST);
	run(1u);
}

static void start(void)
{
	memset(&inp, 0, sizeof(inp));
	memset(&svc_in, 0, sizeof(svc_in));
	memset(&svc_in_hdmi, 0, sizeof(svc_in_hdmi));
	memset(&svc_in_dp, 0, sizeof(svc_in_dp));
	memset(&svc_in_vga, 0, sizeof(svc_in_vga));
	memset(&dp, 0, sizeof(dp));
	memset(&vga, 0, sizeof(vga));
	vga.held = 1u;
	k_in_req = 0u;
	svc_input_vga_start();
	run(START_MS + 1u);
	EXPECT(vga.held == 0u && dp.held == 0u, "without a source every input is free");
	posts = 0u;
}

/* HDMI, USB-C, VGA and HDMI one after another, each shown when the one before it goes */
static void test_turns(void)
{
	start();
	EXPECT(hdmi_comes() == SVC_PATH_HDMI && inp.shown == SHOWN_HDMI, "HDMI is shown");
	dp_trains();
	dp_stream();
	EXPECT(inp.shown == SHOWN_DP && svc_in.t.h_active == 2048u, "DP takes the feed over");
	hdmi_goes();
	vga.status = IN_ST_LOCKED;
	run(HDMI_GONE_MS + 10u);
	EXPECT(vga.held == 1u, "the analog input waits behind a DP picture");
	dp_goes();
	EXPECT(inp.shown == SHOWN_NONE && vga.held == 0u, "and may measure when it goes");
	posts = 0u;
	vga_comes();
	EXPECT(inp.shown == SHOWN_VGA && posted(SVC_DISP, EV_IN_TIMING) &&
		       posted(SVC_HDMI, EV_IN_PWR),
	       "VGA is shown");
	EXPECT(svc_input_named() == SVC_NAMED_VGA && svc_input_osd() == SVC_NAMED_HDMI,
	       "and named");
	EXPECT(hdmi_comes() == SVC_PATH_DP && inp.shown == SHOWN_VGA,
	       "an HDMI source waits before its measure");
	EXPECT(svc_input_hdmi_counts() == 0u, "and does not count");
	vga_goes();
	EXPECT(inp.shown == SHOWN_NONE, "VGA is lost");
	EXPECT(hdmi_comes() == SVC_PATH_ANEW && inp.shown == SHOWN_HDMI,
	       "HDMI is measured anew and shown");
	EXPECT(svc_input_hdmi_path() == SVC_PATH_HDMI, "once");
}

/* a DP source under an analog picture: trains, parks it, takes its place, gives it back */
static void test_dp_over_vga(void)
{
	start();
	vga_comes();
	EXPECT(dp.held == 0u, "the DP input is not held under an analog picture");
	posts = 0u;
	dp_trains();
	EXPECT(posted(SVC_DISP, EV_IN_GLITCH) && vga.path == 0u && vga.held == 1u &&
		       inp.shown == SHOWN_VGA,
	       "a trained link: the picture parks, the capture input is free");
	EXPECT(svc_input_glitch_old() == 0u, "that park holds");
	posts = 0u;
	run(10u);
	EXPECT(posts == 0u, "once");
	dp_stream();
	EXPECT(inp.shown == SHOWN_DP && svc_in.t.h_active == 2048u, "the stream is shown");
	EXPECT(vga.again == 0u, "the analog input stays away");
	dp_goes();
	EXPECT(vga.again == 1u, "it is set up again when DP goes");
	EXPECT(posted(SVC_LED, EV_RUN), "searching meanwhile");
	vga_comes();
	EXPECT(inp.shown == SHOWN_VGA && dp.held == 1u, "shown; the lost DP input is barred");
}

/* a link that brings no stream, or one that is refused, costs the picture once */
static void test_dp_fails(void)
{
	unsigned int holds;

	start();
	vga_comes();
	dp_trains();
	EXPECT(vga.path == 0u, "parked for the link");
	dp.idle = 1u;
	svc_input_dp(EV_IN_LOST); /* svc/svc_dp.c after DP_STREAM_MS */
	run(1u);
	EXPECT(vga.again == 1u && dp.held == 1u && inp.shown == SHOWN_VGA,
	       "no stream: the picture is set up again, the DP input is barred");
	dp.idle = 0u;
	vga_comes();
	EXPECT(inp.shown == SHOWN_VGA, "it is back");

	/* the source is quiet: it may train again, and the bar does not flip back (BL-682) */
	holds = dp.holds;
	svc_input_dp_quiet();
	EXPECT(inp.dp_bar == BAR_QUIET && dp.held == 0u && svc_input_dp_retrain() == 0u,
	       "a quiet source may train by itself, it is not asked to");
	run(1u);
	svc_input_dp_quiet();
	run(1u);
	svc_input_dp_quiet();
	EXPECT(inp.dp_bar == BAR_QUIET && dp.holds == holds + 1u, "and stays so");

	dp_trains();
	EXPECT(vga.path == 0u, "it does");
	EXPECT(svc_input_dp_refused() == 0u, "its stream is refused: a loss beside a picture");
	run(1u);
	EXPECT(vga.again == 2u && dp.held == 1u, "the picture again");
	vga_comes();
	EXPECT(inp.shown == SHOWN_VGA, "it is back");
	svc_input_dp_quiet();
	vga_goes();
	EXPECT(inp.dp_bar == BAR_ON && svc_input_dp_retrain() == 1u,
	       "the analog source goes: the DP source is asked to train");
}

/* an HDMI source that waits behind the picture does not keep it dark after a failed DP link */
static void test_hdmi_waits(void)
{
	start();
	vga_comes();
	EXPECT(hdmi_comes() == SVC_PATH_DP, "HDMI waits");
	dp_trains();
	EXPECT(vga.held == 1u && hdmi_comes() == SVC_PATH_DP, "the link comes first");
	dp_goes();
	EXPECT(vga.held == 0u && vga.again == 1u, "then the picture that was there");
	EXPECT(hdmi_comes() == SVC_PATH_DP, "HDMI still waits");
	vga_comes();
	EXPECT(inp.shown == SHOWN_VGA, "it is back");
}

/* the refused cards: none is in the way of a picture */
static void test_refused(void)
{
	struct mode_decision d;

	start();
	vga.status = IN_ST_VIDEO;
	vga.path = 1u;
	svc_input_vga_refused();
	EXPECT(inp.shown == SHOWN_VGA && svc_input_refused(&d) == 1u &&
		       d.reason == (uint8_t)POLICY_REASON_STREAM,
	       "the analog input's card");
	posts = 0u;
	dp_trains();
	EXPECT(!posted(SVC_DISP, EV_IN_GLITCH) && vga.path == 0u,
	       "stays until the stream is there");
	dp_stream();
	EXPECT(inp.shown == SHOWN_DP && svc_input_refused(&d) == 0u, "the stream is shown");
	dp_goes();
	EXPECT(inp.shown == SHOWN_VGA && svc_input_refused(&d) == 1u, "then the card again");

	start();
	dp_trains();
	EXPECT(svc_input_dp_refused() == 1u && svc_input_refused(&d) == 1u &&
		       d.reason == (uint8_t)POLICY_REASON_HT_COUNTER,
	       "the DP input's card");
	run(1u);
	EXPECT(vga.held == 0u, "an analog source may measure under it");
	vga_comes();
	EXPECT(inp.shown == SHOWN_VGA && dp.held == 1u, "and is shown");
}

/* VCP 60 and C5 40: every input alone, and auto again */
static void test_select(void)
{
	start();
	vga_comes();
	EXPECT(hdmi_comes() == SVC_PATH_DP, "HDMI waits under auto");
	posts = 0u;
	svc_input_select(SVC_INPUT_HDMI);
	EXPECT(svc_input_asked() == SVC_INPUT_HDMI, "asked for");
	run(1u);
	EXPECT(posted(SVC_DISP, EV_IN_LOST) && vga.path == 0u && vga.held == 1u && dp.held == 1u,
	       "the analog picture goes");
	EXPECT(hdmi_comes() == SVC_PATH_ANEW && inp.shown == SHOWN_HDMI, "HDMI is shown");
	dp_trains();
	EXPECT(dp.status == IN_ST_NONE, "no DP link under it");

	svc_input_select(SVC_INPUT_DP);
	run(1u);
	EXPECT(inp.shown == SHOWN_NONE && dp.held == 0u && svc_input_dp_retrain() == 1u &&
		       vga.held == 1u,
	       "USB-C: its source is asked to train");
	EXPECT(svc_input_named() == SVC_NAMED_DP, "named");
	dp_trains();
	dp_stream();
	EXPECT(inp.shown == SHOWN_DP, "shown");

	svc_input_select(SVC_INPUT_VGA);
	posts = 0u;
	run(1u);
	EXPECT(inp.shown == SHOWN_NONE && dp.held == 1u && svc_input_dp_retrain() == 0u,
	       "VGA: the DP link ends, its source is not asked");
	EXPECT(svc_input_named() == SVC_NAMED_VGA && svc_input_menu() == SVC_INPUT_AUTO,
	       "named; the menu has no row for it");
	EXPECT(vga.held == 1u, "the old picture is black first");
	run(PARK_MS + 1u);
	EXPECT(vga.held == 0u, "then it may measure");
	EXPECT(svc_input_hdmi_path() == SVC_PATH_DP, "HDMI may not");
	vga_comes();
	EXPECT(inp.shown == SHOWN_VGA, "shown");

	svc_input_select(SVC_INPUT_DP);
	run(1u);
	EXPECT(inp.shown == SHOWN_NONE && dp.held == 0u && svc_input_dp_retrain() == 1u,
	       "and USB-C from VGA");
	svc_input_select(SVC_INPUT_VGA);
	run(2u);
	vga_comes();
	svc_input_select(SVC_INPUT_AUTO);
	run(1u);
	EXPECT(inp.shown == SHOWN_VGA && dp.held == 1u && inp.dp_bar == BAR_ON,
	       "auto keeps the picture that is there");
	svc_input_select(SVC_INPUT_VGA + 1u);
	EXPECT(k_in_req == 0u, "no such select");
}

/* a select without a picture ends when another input has a source (power.md D4) */
static void test_select_ends(void)
{
	start();
	svc_input_select(SVC_INPUT_VGA);
	run(1u);
	EXPECT(svc_input_nopic() == 0u, "nothing waits: it stays");
	(void)svc_input_hdmi_path();
	EXPECT(svc_input_nopic() == 1u, "an HDMI source waits");
	run(1u);
	EXPECT(inp.sel == SVC_INPUT_AUTO, "auto");
	svc_input_hdmi_idle(E_OK);
	svc_input_select(SVC_INPUT_DP);
	run(1u);
	vga.status = IN_ST_CLOCK;
	EXPECT(svc_input_nopic() == 0u, "syncs alone are no source");
	vga.status = IN_ST_LOCKED;
	EXPECT(svc_input_nopic() == 1u, "an analog source waits");
}

int main(void)
{
	test_turns();
	test_dp_over_vga();
	test_dp_fails();
	test_hdmi_waits();
	test_refused();
	test_select();
	test_select_ends();
	return expect_summary("test_svc_input_three");
}
