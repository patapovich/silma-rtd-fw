// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the two services of an image with HDMI and the analog input (svc/svc_vga.c and
 * svc/svc_input.c without the DP receiver, with the real mode policy): which input is shown and who
 * may measure. The shown input stays until it is lost, then the other one comes; the analog input
 * waits for 3 s without an HDMI source; a loss is told after a second, a refusal shows its card and
 * gives the capture input to an HDMI source.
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
/* the build with the analog input (also for the style gate's cppcheck, which has no -D) */
#define SILMA_VGA 1

/* the request byte of the input select (kernel/xram_abs.c in the image) */
volatile uint8_t XDATA k_in_req;

#include "svc/svc_input.c"
#include "svc/svc_vga.c"

/* the HDMI receiver's clock detector: only a DP input asks for it */
static uint16_t det_count; /* hdmirx_clkdet_count() answer */

uint16_t hdmirx_clkdet_count(void)
{
	return det_count;
}

void hdmirx_clkdet_init(void)
{
}

/* the HDMI receiver's published timing (svc/svc_hdmi.c in the image) */
struct svc_in_timing XDATA svc_in_hdmi;

#define POSTS_MAX 16u
static uint8_t post_svc[POSTS_MAX];
static uint8_t post_ev[POSTS_MAX];
static unsigned int posts;
static uint16_t now = 100u;
static uint8_t mode, bandgaps, ups, downs, edids;

/* its adjustments */
static uint8_t value[IN_VGA_V + 1u], auto_asked, kept;
static uint8_t put_err;  /* what in_vga_put() and in_vga_auto() say */
static uint8_t auto_end; /* how the automatic adjustment ended, 0: by auto_asked */
static unsigned int saves;

/* the analog input */
static struct {
	uint8_t gen, err, held, path;
	bool on, away;
	uint8_t status;
	uint32_t pixel_khz;
	uint16_t lines;
} in;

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

uint8_t k_get_mode(void)
{
	return mode;
}

void edp_adc_bandgap(void)
{
	bandgaps++;
}

void in_vga_power_up(void)
{
	EXPECT(bandgaps == 1u, "the bandgap comes first");
	ups++;
	in.held = 1u;
}

void in_vga_power_down(void)
{
	downs++;
}

uint8_t in_vga_away(void)
{
	return in.away;
}

uint8_t in_vga_status(void)
{
	return in.status;
}

uint8_t in_vga_lock_step(void)
{
	return in.status;
}

void ddc_vga_edid(void)
{
	edids++;
}

uint8_t in_vga_gen(void)
{
	return in.gen;
}

void in_vga_path_hold(uint8_t h)
{
	in.held = h;
}

void in_vga_path_release(void)
{
	in.path = 0u;
}

uint8_t in_vga_path(void)
{
	return in.path;
}

/* the image's data of the panel are bad (svc/svc_panel_data.c) */
static uint8_t no_panel;

uint8_t svc_panel_none(void)
{
	return no_panel;
}

uint8_t in_vga_policy_in(struct policy_in XDATA *p, struct mode_decision XDATA *d)
{
	if (!in.on)
		return E_VIDEO;
	if (in.err != E_OK) {
		d->reason = POLICY_REASON_STREAM;
		return in.err;
	}
	memset(p, 0, sizeof(*p));
	p->pixel_khz = in.pixel_khz;
	p->h_total = 1344u;
	p->v_total = in.lines;
	p->h_active = 1024u;
	p->v_active = 768u;
	p->pixel_rep = 1u;
	return E_OK;
}

bool in_vga_timing(struct video_timing XDATA *t, struct video_window XDATA *w)
{
	memset(w, 0, sizeof(*w));
	t->v_total = in.lines;
	return in.on && in.err == E_OK;
}

uint8_t in_vga_adjustable(void)
{
	return in.on && in.path != 0u;
}

uint8_t in_vga_get(uint8_t what)
{
	return value[what];
}

uint8_t in_vga_put(uint8_t what, uint8_t v)
{
	if (put_err != E_OK)
		return put_err;
	value[what] = v;
	return E_OK;
}

uint8_t in_vga_auto(uint8_t what)
{
	if (put_err != E_OK)
		return put_err;
	auto_asked = what;
	auto_end = 0u;
	return E_OK;
}

uint8_t in_vga_auto_result(void)
{
	if (auto_end != 0u)
		return auto_end;
	return auto_asked != 0u ? IN_VGA_AUTO_RUNS : IN_VGA_AUTO_DONE;
}

uint8_t in_vga_kept(void)
{
	return kept;
}

void svc_set_vga(void)
{
	saves++;
}

bool in_vga_refused(struct video_timing XDATA *t)
{
	(void)t;
	return false;
}

static bool posted(uint8_t svc, uint8_t ev)
{
	unsigned int i;

	for (i = 0u; i < posts && i < POSTS_MAX; i++) {
		if (post_svc[i] == svc && post_ev[i] == ev)
			return true;
	}
	return false;
}

static void run(unsigned int ms)
{
	while (ms-- > 0u) {
		now++;
		svc_vga_pass();
	}
}

/* the analog input describes a signal, or loses it */
static void vga_signal(bool on, uint8_t err)
{
	in.on = on;
	in.err = err;
	in.gen++;
	posts = 0u;
	run(1u);
}

static void start(void)
{
	memset(&inp, 0, sizeof(inp));
	k_in_req = 0u;
	memset(&svc_vga, 0, sizeof(svc_vga));
	memset(&svc_in, 0, sizeof(svc_in));
	memset(&in, 0, sizeof(in));
	in.pixel_khz = 65000u;
	in.lines = 806u;
	bandgaps = 0u;
	ups = 0u;
	downs = 0u;
	edids = 0u;
	mode = 0u;
	posts = 0u;
	run(5u);
	mode = MODE_RUN;
	run(5u);
	EXPECT(ups == 0u, "it waits for the HDMI receiver's init");
	svc_vga_rx_up();
	run(2u);
	EXPECT(ups == 1u && edids == 1u, "started once, its EDID is served");
	EXPECT(in.held == 1u, "the HDMI receiver looks first");
	run(START_MS);
	EXPECT(ups == 1u && edids == 1u && in.held == 0u, "free without an HDMI source");
}

/* the HDMI receiver has a source and publishes it */
static void hdmi_on(void)
{
	posts = 0u;
	(void)svc_input_hdmi_path();
	svc_in_hdmi.t.v_total = 1580u;
	svc_in_hdmi.known = true;
	svc_input_hdmi(EV_IN_TIMING);
}

static void hdmi_off(void)
{
	posts = 0u;
	svc_input_hdmi(EV_IN_LOST);
	svc_input_hdmi_idle(E_VIDEO);
}

static void test_vga_alone(void)
{
	uint16_t t = 0u;

	start();
	in.path = 1u;
	vga_signal(true, E_OK);
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && posted(SVC_HDMI, EV_IN_PWR), "shown, panel woken");
	EXPECT(svc_in.known && svc_in.t.v_total == 806u && svc_in.pixel_rep == 1u, "its timing");
	EXPECT(svc_input_nosig(&t) == 1u && t == now, "no no-signal time runs");
	posts = 0u;
	svc_input_armed();
	EXPECT(posted(SVC_LED, EV_LED_ACTIVE) && !posted(SVC_HDMI, EV_DISP_ARMED), "the LED");

	/* a short loss: the picture parks and comes back, no card */
	vga_signal(false, E_VIDEO);
	EXPECT(posted(SVC_DISP, EV_IN_GLITCH) && svc_input_glitch_old() == 0u, "parks at once");
	run(500u);
	EXPECT(!posted(SVC_DISP, EV_IN_LOST), "not told yet");
	vga_signal(true, E_OK);
	run(2000u);
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && !posted(SVC_DISP, EV_IN_LOST), "back");

	vga_signal(false, E_VIDEO);
	run(VGA_HOLD_MS);
	EXPECT(posted(SVC_DISP, EV_IN_LOST) && posted(SVC_LED, EV_RUN) && !svc_in.known, "lost");
	EXPECT(in.path == 0u, "the capture input goes back");
	EXPECT(svc_input_nosig(&t) == 0u && (uint16_t)(now - t) < 5u, "the no-signal time starts");
	t = 1u;
	EXPECT(svc_input_nosig(&t) == 0u && t == 1u, "once");
}

static void test_hdmi_first(void)
{
	start();
	hdmi_on();
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && svc_in.t.v_total == 1580u, "HDMI is shown");
	run(1u);
	EXPECT(in.held == 1u, "the analog input may not measure");
	hdmi_off();
	EXPECT(posted(SVC_DISP, EV_IN_LOST), "HDMI is lost");
	run(HDMI_GONE_MS - 10u);
	EXPECT(in.held == 1u, "a mode change of HDMI lets nobody in");
	run(20u);
	EXPECT(in.held == 0u, "3 s without a source do");
	run(65536u);
	EXPECT(in.held == 0u, "also when the tick has gone round");
}

static void test_vga_first(void)
{
	start();
	in.path = 1u;
	vga_signal(true, E_OK);
	EXPECT(svc_input_hdmi_path() == SVC_PATH_DP && svc_input_hdmi_counts() == 0u,
	       "an HDMI source waits behind the analog picture");
	hdmi_on();
	EXPECT(!posted(SVC_DISP, EV_IN_TIMING) && svc_in.t.v_total == 806u, "and is not shown");
	run(1u);
	vga_signal(false, E_VIDEO);
	run(VGA_HOLD_MS);
	EXPECT(svc_input_hdmi_path() == SVC_PATH_ANEW, "it is measured when the analog one goes");
	hdmi_on();
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && svc_in.t.v_total == 1580u, "and shown");
}

static void test_refused(void)
{
	struct mode_decision d;

	start();
	in.path = 1u;
	vga_signal(true, E_POLICY);
	EXPECT(!posted(SVC_DISP, EV_IN_TIMING), "a refusal has to stand first");
	run(VGA_HOLD_MS);
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && svc_input_refused(&d) == 1u &&
		       d.reason == (uint8_t)POLICY_REASON_STREAM,
	       "its card");
	EXPECT(svc_input_hdmi_path() == SVC_PATH_ANEW && in.path == 0u &&
		       svc_input_hdmi_counts() == 1u,
	       "an HDMI source gets the capture input");
	hdmi_on();
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && svc_input_refused(&d) == 0u, "and is shown");
	hdmi_off();
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && svc_input_refused(&d) == 1u,
	       "then the card again");

	/* the panel's own limit is the display path's to refuse: the timing goes there */
	start();
	in.path = 1u;
	in.pixel_khz = 78750u;
	vga_signal(true, E_OK);
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && svc_input_refused(&d) == 0u, "75 Hz goes on");

	start();
	in.path = 1u;
	no_panel = 1u;
	vga_signal(true, E_OK);
	no_panel = 0u;
	EXPECT(!posted(SVC_DISP, EV_IN_TIMING), "no data of the panel: no timing goes on");
}

/* the codes of DDC/CI on the verbs of the input, and a new value to the settings */
static void test_codes(void)
{
	static const uint8_t codes[][2] = { { VCP_CLOCK, IN_VGA_CLOCK },
					    { VCP_CLOCK_PHASE, IN_VGA_PHASE },
					    { VCP_HORIZONTAL_POSITION, IN_VGA_H },
					    { VCP_VERTICAL_POSITION, IN_VGA_V } };
	unsigned int i, was;

	in.on = false;
	EXPECT(svc_vga_get(VCP_CLOCK) == SV_NONE && svc_vga_max(VCP_CLOCK) == 100u,
	       "without a picture no value, but the code is there");
	in.on = true;
	in.path = 1u;
	for (i = 0u; i < ARRAY_LEN(codes); i++) {
		svc_vga_put(codes[i][0], (uint8_t)(20u + i));
		EXPECT(value[codes[i][1]] == 20u + i && svc_vga_get(codes[i][0]) == 20u + i,
		       "code %02X", codes[i][0]);
	}
	EXPECT(svc_vga_max(VCP_CLOCK_PHASE) == 63u && svc_vga_max(VCP_LUMINANCE) == 0u &&
		       svc_vga_get(VCP_LUMINANCE) == SV_NONE,
	       "another code is none");
	svc_vga_put(VCP_AUTO_SETUP, 0u);
	EXPECT(auto_asked == 0u && svc_vga_get(VCP_AUTO_SETUP) == 0u, "0 starts nothing");
	svc_vga_put(VCP_AUTO_SETUP, 1u);
	EXPECT(auto_asked == IN_VGA_PICTURE && svc_vga_get(VCP_AUTO_SETUP) == 1u, "1 starts it");
	svc_vga_put(VCP_AUTO_COLOUR_SETUP, 1u);
	EXPECT(auto_asked == IN_VGA_COLOUR, "the levels");
	was = saves;
	run(5u);
	EXPECT(saves == was, "nothing new to save");
	kept++;
	run(5u);
	EXPECT(saves == was + 1u, "one save");
}

/* a select: the shown input goes when it is not the one, the other one gets the capture input */
static void test_select(void)
{
	uint16_t t = 0u;

	start();
	hdmi_on();
	run(1u);
	EXPECT(svc_input_named() == SVC_NAMED_HDMI && in.held == 1u, "HDMI is shown");
	posts = 0u;
	svc_input_select(SVC_INPUT_VGA + 1u);
	svc_input_select(SVC_INPUT_DP);
	EXPECT(svc_input_asked() == SVC_INPUT_AUTO, "no such select, no such input");
	svc_input_select(SVC_INPUT_VGA);
	EXPECT(svc_input_asked() == SVC_INPUT_VGA && posts == 0u, "asked for, not taken yet");
	run(1u);
	EXPECT(posted(SVC_DISP, EV_IN_LOST) && in.held == 1u, "the HDMI picture goes black first");
	EXPECT(svc_input_named() == SVC_NAMED_VGA, "the selected input is named");
	EXPECT(svc_input_nosig(&t) == 0u && t == now, "the no-signal time starts at the select");
	EXPECT(svc_input_hdmi_path() == SVC_PATH_DP && svc_input_hdmi_counts() == 0u,
	       "the HDMI receiver waits");
	run(PARK_MS + 1u);
	EXPECT(in.held == 0u, "then the analog input may measure");
	in.path = 1u;
	vga_signal(true, E_OK);
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && svc_in.t.v_total == 806u, "and is shown");
	svc_input_hdmi_idle(E_VIDEO);
	run(1u);
	EXPECT(in.held == 0u, "a loss of HDMI is nothing to it");

	(void)svc_input_hdmi_path();
	posts = 0u;
	svc_input_select(SVC_INPUT_HDMI);
	run(1u);
	EXPECT(posted(SVC_DISP, EV_IN_LOST) && in.path == 0u && in.held == 1u, "back");
	EXPECT(svc_input_hdmi_path() == SVC_PATH_ANEW && svc_input_hdmi_path() == SVC_PATH_HDMI,
	       "it measures anew, once");
	hdmi_on();
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && svc_in.t.v_total == 1580u, "HDMI is shown");
	hdmi_off();
	run(HDMI_GONE_MS + 10u);
	EXPECT(in.held == 1u, "with HDMI selected the analog input never measures");
	vga_signal(true, E_POLICY);
	run(VGA_HOLD_MS + 1u);
	EXPECT(!posted(SVC_DISP, EV_IN_TIMING), "nor shows its refusal");
}

/* a select without a picture ends when the other input has a source (power.md D4) */
static void test_select_ends(void)
{
	start();
	EXPECT(svc_input_nopic() == 0u, "auto stays");
	svc_input_select(SVC_INPUT_HDMI);
	run(1u);
	in.status = IN_ST_CLOCK;
	EXPECT(svc_input_nopic() == 0u, "syncs alone are no source yet");
	in.status = IN_ST_LOCKED;
	EXPECT(svc_input_nopic() == 1u, "one that waits is");
	run(1u);
	EXPECT(svc_input_asked() == SVC_INPUT_AUTO && in.held == 0u, "auto, and it may measure");

	svc_input_select(SVC_INPUT_VGA);
	run(1u);
	in.status = IN_ST_NONE;
	EXPECT(svc_input_nopic() == 0u, "no HDMI source");
	(void)svc_input_hdmi_path();
	EXPECT(svc_input_nopic() == 1u, "one that waits");
	run(1u);
	EXPECT(svc_input_hdmi_path() == SVC_PATH_ANEW, "is measured");
	hdmi_on();
	EXPECT(posted(SVC_DISP, EV_IN_TIMING) && svc_input_nopic() == 0u, "and shown");
}

/* the receiver's sleep takes the group of the analog blocks away (power.md P9) */
static void test_sleep(void)
{
	start();
	in.away = true;
	run(1u);
	EXPECT(svc_vga_away == 1u, "no syncs: the receiver may sleep");
	svc_vga_rx_off();
	EXPECT(downs == 1u, "the analog blocks go first");
	svc_vga_rx_off();
	run(500u);
	EXPECT(downs == 1u && ups == 1u && svc_vga_away == 1u, "off, once");
	bandgaps = 0u;
	svc_vga_rx_up();
	run(1u);
	EXPECT(ups == 2u && edids == 1u, "up for a look, the EDID was there all the time");
	in.away = false;
	run(1u);
	EXPECT(svc_vga_away == 0u, "syncs: it stays awake");
}

/* the menu page of the analog input (spec/osd/README.md "Rows of the analog input") */
static void test_rows(void)
{
	static const uint8_t what[] = { IN_VGA_H, IN_VGA_V, IN_VGA_CLOCK, IN_VGA_PHASE };
	uint8_t i;
	uint8_t r;

	start();
	EXPECT(svc_vga_page() == 0u && svc_vga_row(SVC_VGA_ROW_H) == SV_NONE,
	       "no page without a picture");
	in.on = true;
	in.path = 1u;
	auto_end = IN_VGA_AUTO_DONE; /* an earlier one, over DDC/CI */
	EXPECT(svc_vga_page() == 1u, "its page");
	for (i = 0u; i < ARRAY_LEN(what); i++) {
		r = (uint8_t)(SVC_VGA_ROW_H + i);
		EXPECT(svc_vga_row_put(r, (uint8_t)(30u + i)) == E_OK &&
			       value[what[i]] == 30u + i && svc_vga_row(r) == 30u + i,
		       "row %u", r);
	}
	put_err = E_ARG;
	EXPECT(svc_vga_row_put(SVC_VGA_ROW_CLOCK, 99u) == E_ARG &&
		       svc_vga_row(SVC_VGA_ROW_CLOCK) == 32u,
	       "a clock that does not fit: told, the old one stays");
	EXPECT(svc_vga_row_put(SVC_VGA_ROW_AUTO, 1u) == E_ARG &&
		       svc_vga_row(SVC_VGA_ROW_AUTO) == IN_VGA_AUTO_NONE,
	       "not begun: nothing to tell");
	put_err = E_OK;
	EXPECT(svc_vga_row(SVC_VGA_ROW_AUTO) == IN_VGA_AUTO_NONE &&
		       svc_vga_row(SVC_VGA_ROW_COLOUR) == IN_VGA_AUTO_NONE,
	       "the end of one the page did not ask for is not shown");
	EXPECT(svc_vga_row_put(SVC_VGA_ROW_COLOUR, 1u) == E_OK && auto_asked == IN_VGA_COLOUR,
	       "the levels");
	EXPECT(svc_vga_row(SVC_VGA_ROW_COLOUR) == IN_VGA_AUTO_RUNS &&
		       svc_vga_row(SVC_VGA_ROW_AUTO) == IN_VGA_AUTO_NONE,
	       "the row that asked tells");
	EXPECT(svc_vga_row_put(SVC_VGA_ROW_AUTO, 1u) == E_BUSY && auto_asked == IN_VGA_COLOUR,
	       "one at a time");
	EXPECT(svc_vga_page() == 1u && svc_vga_row(SVC_VGA_ROW_COLOUR) == IN_VGA_AUTO_RUNS,
	       "a page opened again still tells that it runs");
	auto_end = IN_VGA_AUTO_DARK;
	EXPECT(svc_vga_row(SVC_VGA_ROW_COLOUR) == IN_VGA_AUTO_DARK, "and how it ended");
	EXPECT(svc_vga_row_put(SVC_VGA_ROW_AUTO, 1u) == E_OK && auto_asked == IN_VGA_PICTURE &&
		       svc_vga_row(SVC_VGA_ROW_COLOUR) == IN_VGA_AUTO_NONE,
	       "the next one takes the word away");
	auto_end = IN_VGA_AUTO_UNSURE;
	EXPECT(svc_vga_row(SVC_VGA_ROW_AUTO) == IN_VGA_AUTO_UNSURE, "its own end");
	(void)svc_vga_page();
	EXPECT(svc_vga_row(SVC_VGA_ROW_AUTO) == IN_VGA_AUTO_NONE, "gone when the page opens again");
	auto_end = 0u;
	auto_asked = 0u;
}

int main(void)
{
	test_rows();
	test_select();
	test_select_ends();
	test_sleep();
	test_vga_alone();
	test_hdmi_first();
	test_vga_first();
	test_refused();
	test_codes();
	return expect_summary("test_svc_vga");
}
