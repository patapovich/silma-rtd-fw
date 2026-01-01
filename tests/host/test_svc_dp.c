// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the DP build's DP receiver service (svc/svc_dp.c, compiled in with SILMA_DP) with
 * stubs for the input verbs, the USB-C port, the PD sink and the input service: the run-mode rule
 * and the power-up failure, the replies only after the HDMI receiver's init (HPD high then, no
 * training pulse for a path decision before it), the USB-C plug edge (only after a detach) and the
 * link ended by a detach, the
 * HPD pulse of a new training (low DP_HPD_LOW_MS, the high only once the low has reached the
 * source while DP Alt Mode is configured; a request while one runs or with a link up makes no
 * second pulse), the receive path given back when the source leaves or goes silent, a trained link
 * without a stream told as lost every DP_STREAM_MS, and the verdict
 * of a new description to the input service (accepted -> EV_IN_TIMING, refused -> EV_IN_LOST, a
 * stream without a description -> nothing).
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
#if SILMA_DEBUG
/*
 * the debug slave's peek gate TC (kernel/kshared.h; test_svc_dp_dbg, the DEBUG DP build) and the
 * INT1 mask of kernel/kirq.h: the bit is written only while INT1 is masked
 */
#define SILMA_KERNEL_KIRQ_H
static bool k_tc_up;
static bool int1_masked;
static unsigned int n_int1_off;
static void k_int1_off(void)
{
	int1_masked = true;
	n_int1_off++;
}

static void k_int1_on(void)
{
	int1_masked = false;
}
#endif

#include "svc/svc_dp.c"

/* the DP receiver's published timing (svc/svc_input.c in the image) */
#if SILMA_HDR_IN
/* the HDR step of the run phase has its own test (test_dp_path.c) */
void svc_dp_hdr(uint8_t st)
{
	(void)st;
}
#endif

struct svc_in_timing XDATA svc_in_dp;

/* ---- stub state */
static uint16_t now = 1000u;
static uint8_t mode = MODE_BOOT;
static uint8_t power_err = E_OK;
static bool rx_ready = true;
static uint8_t tc_st = TYPEC_DETACHED;
static uint8_t lock_st = IN_ST_NONE;
static uint8_t gen;
static uint8_t policy_verdict = E_OK;

/* the image's data of the panel are bad (svc/svc_panel_data.c) */
static uint8_t no_panel;

uint8_t svc_panel_none(void)
{
	return no_panel;
}

static uint8_t retrain; /* svc_input_dp_retrain() answers 1 once */
static bool awake = true;
static uint8_t fmt;        /* in_dp_fmt(): what the stream's pixels mean */
static bool deep;          /* in_dp_deep(): more than 8 bits a component */
static bool ref_known;     /* in_dp_refused(): the refused stream has a timing */
static uint8_t ref_shown;  /* svc_input_dp_refused() answer: the refused card is shown */
static unsigned int n_ref; /* its calls */
static unsigned int n_irq, n_glitch;
static uint8_t hpd; /* the level of the last pd_sink_hpd() */
static uint8_t hpd_told;
static uint8_t pd_dp = PD_DP_CONFIGURED;
static unsigned int n_quiet; /* svc_input_dp_quiet() calls */
static uint8_t path_idle;    /* in_dp_path_idle(): the path held by a silent source */
static unsigned int n_power, n_setup, n_answer, n_hpd, n_plug, n_release, n_timing, n_lost;

uint16_t k_now16(void)
{
	return now;
}

uint8_t k_get_mode(void)
{
	return mode;
}

uint8_t in_dp_power_up(void)
{
	n_power++;
	return power_err;
}

bool chip_dp_rx_ready(void)
{
	return rx_ready;
}

void in_dp_answer(void)
{
	n_answer++;
}

void in_dp_defer(void)
{
}

uint8_t in_dp_lock_step(void)
{
	return lock_st;
}

static unsigned int n_link_end; /* in_dp_link_end() calls */

void in_dp_link_end(void)
{
	n_link_end++;
}

void in_dp_path_release(void)
{
	n_release++;
}

uint8_t in_dp_path_idle(void)
{
	return path_idle;
}

bool in_dp_awake(void)
{
	return awake;
}

uint8_t in_dp_gen(void)
{
	return gen;
}

bool in_dp_info(struct in_info XDATA *i)
{
	memset(i, 0, sizeof(*i));
	return true;
}

uint8_t in_dp_policy_in(struct policy_in XDATA *p, struct mode_decision XDATA *d)
{
	memset(p, 0, sizeof(*p));
	if (policy_verdict != E_VIDEO)
		memset(d, 0, sizeof(*d));
	if (policy_verdict == E_POLICY)
		d->reason = POLICY_REASON_HT_COUNTER;
	return policy_verdict;
}

bool in_dp_timing(struct video_timing XDATA *t, struct video_window XDATA *w)
{
	memset(t, 0, sizeof(*t));
	memset(w, 0, sizeof(*w));
	return true;
}

bool in_dp_refused(struct video_timing XDATA *t)
{
	if (ref_known)
		t->h_total = 4400u;
	return ref_known;
}

uint8_t svc_input_dp_refused(void)
{
	n_ref++;
	if (ref_shown == 0u)
		n_lost++; /* the input service takes it as EV_IN_LOST */
	return ref_shown;
}

uint8_t in_dp_fmt(void)
{
	return fmt;
}

#if POLICY_BOB
uint8_t in_dp_field(void)
{
	return IN_FIELD_CAPTURE;
}
#endif

bool in_dp_deep(void)
{
	return deep;
}

void typec_setup(void)
{
	n_setup++;
}

void typec_pass(uint16_t t)
{
	(void)t;
}

uint8_t typec_state(void)
{
	return tc_st;
}

void pd_sink_hpd(bool high, bool irq)
{
	if (irq)
		n_irq++;
	hpd = high ? 1u : 0u;
	n_hpd++;
}

uint8_t pd_sink_hpd_told(void)
{
	return hpd_told;
}

uint8_t pd_sink_dp(uint8_t XDATA *pin)
{
	(void)pin;
	return pd_dp;
}

/* the chip's EDID read flag (ip/ddc/ddc_dp.c) */
static unsigned int n_forget;
void ddc_dp_edid_forget(void)
{
	n_forget++;
}

static uint8_t n_look; /* the HDMI receiver was asked to look (EV_IN_PWR) */
void k_post(uint8_t svc, uint8_t ev)
{
	if (svc == SVC_HDMI && ev == EV_IN_PWR)
		n_look++;
}

void svc_input_pass(void)
{
}

void svc_input_dp(uint8_t ev)
{
	if (ev == EV_IN_TIMING)
		n_timing++;
	else if (ev == EV_IN_LOST)
		n_lost++;
	else if (ev == EV_IN_GLITCH)
		n_glitch++;
}

void svc_input_dp_plug(void)
{
	n_plug++;
}

void svc_input_dp_quiet(void)
{
	n_quiet++;
}

void svc_input_dp_deaf(void)
{
	retrain = 1u;
}

uint8_t svc_input_dp_retrain(void)
{
	uint8_t r = retrain;

	retrain = 0u;
	return r;
}

static void reset(void)
{
	n_quiet = 0u;
	memset(&svc_dp, 0, sizeof(svc_dp));
	memset(&svc_mon_dp, 0, sizeof(svc_mon_dp));
	n_forget = 0u;
	svc_dp_away = 0u;
	now = 1000u;
	mode = MODE_BOOT;
	power_err = E_OK;
	rx_ready = true;
	tc_st = TYPEC_DETACHED;
	lock_st = IN_ST_NONE;
	gen = 0u;
	path_idle = 0u;
	policy_verdict = E_OK;
	retrain = 0u;
	hpd = 0u;
	hpd_told = 0u;
	pd_dp = PD_DP_CONFIGURED;
	n_power = 0u;
	n_setup = 0u;
	n_answer = 0u;
	n_hpd = 0u;
	n_plug = 0u;
	n_release = 0u;
	n_timing = 0u;
	n_lost = 0u;
	n_irq = 0u;
	n_glitch = 0u;
	awake = true;
	ref_known = false;
	ref_shown = 0u;
	n_ref = 0u;
}

/* boot to DP_RUN: port set up, HDMI receiver init done, replies on, HPD high told */
static void to_run(void)
{
	svc_dp_pass();
	svc_dp_rx_up();
	svc_dp_pass();
	hpd_told = 1u;
	n_hpd = 0u;
}

static void test_start(void)
{
	reset();
	mode = MODE_SAFE;
	svc_dp_pass();
	EXPECT(n_power == 0u && svc_dp.phase == DP_WAIT_RUN, "%s", "safe mode: nothing touched");
	mode = MODE_BOOT;
	svc_dp_pass();
	EXPECT(n_power == 1u && n_setup == 1u && svc_dp.phase == DP_WAIT_RX, "%s",
	       "boot mode: USB-C group, AUX and the port set up");
	retrain = 1u; /* a path decision before the replies */
	svc_dp_pass();
	EXPECT(n_answer == 0u && n_hpd == 0u, "%s", "no replies before the HDMI receiver's init");
	svc_dp_rx_up();
	rx_ready = false;
	svc_dp_pass();
	EXPECT(n_answer == 0u, "%s", "no replies before the PHY group is ready");
#if SILMA_DEBUG
	EXPECT(!k_tc_up, "%s", "gate TC closed while the PHY group is not ready");
#endif
	rx_ready = true;
	svc_dp_pass();
	EXPECT(n_answer == 1u && n_hpd == 1u && hpd == 1u && svc_dp.phase == DP_RUN &&
		       retrain == 0u,
	       "%s", "replies on, HPD high, the earlier path decision asks no training");
#if SILMA_DEBUG
	EXPECT(k_tc_up && n_int1_off == 1u && !int1_masked, "%s",
	       "gate TC open from the run phase on, written in one INT1-masked section");
	svc_dp_rx_off();
	EXPECT(!k_tc_up && n_int1_off == 2u && !int1_masked, "%s",
	       "the receiver goes to sleep: gate TC closed (page 1C has no power)");
	svc_dp_pass();
	EXPECT(!k_tc_up, "%s", "asleep: a pass does not open it");
	svc_dp_rx_up();
	EXPECT(k_tc_up && n_int1_off == 3u, "%s", "the groups are up again: gate TC open");
	k_tc_up = false;
#endif
	now += 500u;
	svc_dp_pass();
	EXPECT(n_hpd == 1u && svc_dp.hpd_low == 0u, "%s",
	       "no pulse for a decision before the replies");

	reset();
	power_err = E_PWR_FLAG;
	svc_dp_pass();
	svc_dp_rx_up();
	svc_dp_pass();
	EXPECT(svc_dp_away == 1u, "%s", "input off: the core may idle");
	EXPECT(svc_dp.phase == DP_FAIL && n_setup == 0u && n_answer == 0u, "%s",
	       "USB-C group failed: the input stays off");
#if SILMA_DEBUG
	EXPECT(!k_tc_up, "%s", "USB-C group failed: gate TC stays closed");
#endif
}

static void test_plug(void)
{
	reset();
	tc_st = TYPEC_ATTACHED; /* a partner from the boot on: no bar to end */
	to_run();
	svc_dp_pass();
	EXPECT(n_plug == 0u && n_forget == 0u, "%s", "attached from the boot: no plug edge");
	n_look = 0u;
	EXPECT(svc_dp_away == 0u, "%s", "a source attached: no idle");
	n_release = 0u;
	tc_st = TYPEC_DETACHED;
	svc_dp_pass();
	svc_dp_pass();
	EXPECT(n_release == 1u, "a detach gives the path back, once (%u)", n_release);
	EXPECT(n_look == 0u, "%s", "a detach asks for no look");
	tc_st = TYPEC_ATTACHED;
	svc_dp_pass();
	svc_dp_pass();
	EXPECT(n_plug == 1u && n_release == 1u, "%s", "detach then attach: one plug edge");
	EXPECT(n_forget == 1u, "%s", "and the EDID was not read by this source");
	EXPECT(n_look == 1u && svc_dp_away == 0u, "%s",
	       "an attach brings a sleeping receiver up (power.md P9)");
	tc_st = TYPEC_DETACHED;
	svc_dp_pass();
	tc_st = TYPEC_ATTACHED;
	svc_dp_pass();
	EXPECT(n_plug == 2u, "%s", "a second plug-in: a second edge");
}

static void test_pulse(void)
{
	reset();
	tc_st = TYPEC_ATTACHED;
	to_run();
	lock_st = IN_ST_CLOCK;
	retrain = 1u;
	svc_dp_pass();
	EXPECT(n_hpd == 1u && hpd == 0u && svc_dp.hpd_low == 1u, "%s",
	       "path given without a link: HPD low");
	now += DP_HPD_LOW_MS - 1u;
	retrain = 1u; /* a request while the pulse runs */
	svc_dp_pass();
	EXPECT(n_hpd == 1u && hpd == 0u && retrain == 0u, "%s",
	       "still low before DP_HPD_LOW_MS; the request is covered by this pulse");
	now += 1u;
	svc_dp_pass();
	EXPECT(n_hpd == 1u && hpd == 0u, "%s", "the low not told yet: the high waits");
	now += 300u;
	svc_dp_pass();
	EXPECT(n_hpd == 1u && hpd == 0u, "%s", "still not told: still low");
	hpd_told = 0u; /* the Attention with the low went out */
	svc_dp_pass();
	EXPECT(n_hpd == 2u && hpd == 1u && svc_dp.hpd_low == 0u, "%s", "low told: HPD high");
	now += 1000u;
	svc_dp_pass();
	EXPECT(n_hpd == 2u, "%s", "no second pulse for the covered request");

	/* DP Alt Mode not configured: nothing to tell, the high after DP_HPD_LOW_MS */
	reset();
	tc_st = TYPEC_ATTACHED;
	to_run();
	pd_dp = 0u;
	lock_st = IN_ST_NONE;
	retrain = 1u;
	svc_dp_pass();
	now += DP_HPD_LOW_MS;
	svc_dp_pass();
	EXPECT(n_hpd == 2u && hpd == 1u, "%s", "no DP Alt Mode: high after DP_HPD_LOW_MS");

	/* a link up: no pulse, the request is used up */
	reset();
	tc_st = TYPEC_ATTACHED;
	to_run();
	lock_st = IN_ST_LOCKED;
	retrain = 1u;
	svc_dp_pass();
	lock_st = IN_ST_CLOCK;
	svc_dp_pass();
	EXPECT(n_hpd == 0u && svc_dp.hpd_low == 0u, "%s", "a trained link: no pulse");
}

#if SILMA_DEBUG
/* a changed EDID (the setting Audio): a pulse also over a link that is up */
static void test_replug(void)
{
	reset();
	tc_st = TYPEC_ATTACHED;
	svc_dp_replug();
	EXPECT(n_hpd == 0u && svc_dp.hpd_low == 0u, "%s", "before the run phase: no pulse");
	to_run();
	lock_st = IN_ST_LOCKED;
	svc_dp_replug();
	EXPECT(n_hpd == 1u && hpd == 0u && svc_dp.hpd_low == 1u, "%s", "a trained link: HPD low");
	EXPECT(n_link_end == 1u && n_forget == 1u, "%s",
	       "and neither the link nor the EDID read counts any more");
	now += DP_HPD_LOW_MS - 1u;
	svc_dp_replug();
	EXPECT(n_hpd == 1u, "%s", "the pulse that runs is enough");
	svc_dp_pass();
	EXPECT(n_hpd == 1u, "%s", "still low before DP_HPD_LOW_MS");
	hpd_told = 0u;
	now += 1u;
	svc_dp_pass();
	EXPECT(n_hpd == 2u && hpd == 1u && svc_dp.hpd_low == 0u, "%s", "then high by the pass");
}
#else
static void test_replug(void)
{
}
#endif

static void test_path_and_verdict(void)
{
	reset();
	to_run();
	svc_dp_pass(); /* the port is seen empty: the path given back once */
	n_release = 0u;
	lock_st = IN_ST_CLOCK;
	svc_dp_pass();
	lock_st = IN_ST_NONE;
	svc_dp_pass();
	svc_dp_pass();
	EXPECT(n_release == 1u, "%s", "the source left: the path back to HDMI once");

	path_idle = 1u; /* a silent source holds the path; the status does not change */
	now += DP_PATH_MS - 1u;
	svc_dp_pass();
	EXPECT(n_release == 1u, "%s", "silent source: the path stays before DP_PATH_MS");
	now += 1u;
	svc_dp_pass();
	EXPECT(n_release == 2u, "%s", "silent source: the path back to HDMI after DP_PATH_MS");
	path_idle = 0u;
	svc_dp_pass();
	path_idle = 1u;
	now += DP_PATH_MS - 1u;
	svc_dp_pass();
	EXPECT(n_release == 2u, "%s", "a write between: the time starts again");
	path_idle = 0u;

	lock_st = IN_ST_VIDEO;
	gen++;
	fmt = SVC_FMT_LIMITED | SVC_FMT_YCC_709 | SVC_FMT_HALF;
	deep = true;
	svc_dp_pass();
	EXPECT(n_timing == 1u && n_lost == 0u && svc_dp.fed == 1u, "%s",
	       "accepted description: EV_IN_TIMING");
	EXPECT(svc_in_dp.fmt == (SVC_FMT_LIMITED | SVC_FMT_YCC_709 | SVC_FMT_HALF), "%s",
	       "the stream's pixel format is published");
	EXPECT(svc_in_dp.deep, "%s", "the stream's depth is published");
	EXPECT(svc_in_dp.field == (POLICY_BOB ? SVC_FIELD_CAPTURE : SVC_FIELD_NONE), "%s",
	       "who tells the fields apart is published, in an image with bob");
	fmt = 0u;
	deep = false;
	svc_dp_pass();
	EXPECT(n_timing == 1u, "%s", "same description: nothing new");
	policy_verdict = E_VIDEO;
	gen++;
	svc_dp_pass();
	EXPECT(n_lost == 1u && svc_dp.fed == 0u, "%s", "the fed stream gone: EV_IN_LOST");
	policy_verdict = E_POLICY;
	gen++;
	svc_dp_pass();
	EXPECT(n_lost == 2u && svc_dp.fed == 0u, "%s", "refused description: EV_IN_LOST");
	policy_verdict = E_VIDEO;
	gen++;
	svc_dp_pass();
	EXPECT(n_lost == 2u && n_timing == 1u, "%s",
	       "no stream after a refusal, nothing fed: nothing posted");
	policy_verdict = E_OK;
	no_panel = 1u;
	gen++;
	svc_dp_pass();
	no_panel = 0u;
	EXPECT(n_timing == 1u && svc_dp.fed == 0u, "%s", "no data of the panel: no timing goes on");
}

/* passes of 1 ms */
static void pass_ms(unsigned int ms)
{
	while (ms-- != 0u) {
		now++;
		svc_dp_pass();
	}
}

static void test_no_stream(void)
{
	reset();
	policy_verdict = E_VIDEO;
	to_run();
	svc_dp_pass(); /* the port is seen empty: the path given back once */
	n_release = 0u;
	lock_st = IN_ST_CLOCK;
	pass_ms(DP_STREAM_MS * 2u);
	EXPECT(n_lost == 0u, "%s", "a training under way: nothing told");
	now = (uint16_t)(0xFFFFu - 1000u); /* the link's time runs over the tick's wrap */
	pass_ms(1u);
	lock_st = IN_ST_LOCKED;
	pass_ms(DP_STREAM_MS - 1u);
	EXPECT(n_lost == 0u && svc_dp_idle() == 0u, "%s",
	       "a link without a stream: nothing told before DP_STREAM_MS");
	pass_ms(1u);
	EXPECT(n_lost == 1u && n_release == 0u && svc_dp_idle() == 1u, "%s",
	       "told as lost after DP_STREAM_MS; the path is the input service's decision");
	pass_ms(DP_STREAM_MS - 1u);
	EXPECT(n_lost == 1u && svc_dp_idle() == 1u, "%s", "told once in DP_STREAM_MS");
	pass_ms(1u);
	EXPECT(n_lost == 2u, "%s", "told again: a select may have ended the bar");

	pass_ms(DP_STREAM_MS - 1u);
	lock_st = IN_ST_VIDEO;
	policy_verdict = E_OK;
	gen++;
	pass_ms(DP_STREAM_MS * 2u);
	EXPECT(n_lost == 2u && n_timing == 1u && svc_dp_idle() == 0u, "%s",
	       "a stream: shown, nothing told");
	lock_st = IN_ST_LOCKED;
	policy_verdict = E_VIDEO;
	gen++;
	pass_ms(1u);
	EXPECT(n_lost == 3u, "%s", "the stream gone: told at once");
	pass_ms(DP_STREAM_MS - 2u);
	EXPECT(n_lost == 3u, "%s", "the time counts from the stream's last pass");
	lock_st = IN_ST_NONE;
	pass_ms(1u);
	lock_st = IN_ST_LOCKED;
	pass_ms(DP_STREAM_MS - 1u);
	EXPECT(n_lost == 3u, "%s", "a new link: the time starts again");
	pass_ms(1u);
	EXPECT(n_lost == 4u && svc_dp_idle() == 1u, "%s", "the new link is idle too");
	lock_st = IN_ST_CLOCK;
	pass_ms(1u);
	lock_st = IN_ST_LOCKED;
	pass_ms(1u);
	EXPECT(svc_dp_idle() == 0u, "%s", "its next training: not idle any more");
}

/* a refusal or a loss with the cable in is told after DP_HOLD_MS, not when a description follows */
static void test_hold(void)
{
	reset();
	tc_st = TYPEC_ATTACHED;
	policy_verdict = E_VIDEO;
	to_run();
	lock_st = IN_ST_VIDEO;
	policy_verdict = E_POLICY;
	gen++;
	pass_ms(DP_HOLD_MS - 1u);
	EXPECT(n_lost == 0u && n_glitch == 0u, "%s", "first refusal: not told before DP_HOLD_MS");
	policy_verdict = E_OK;
	gen++;
	pass_ms(DP_HOLD_MS * 2u);
	EXPECT(n_timing == 1u && n_lost == 0u, "%s", "accepted in time: the refusal is forgotten");

	lock_st = IN_ST_NONE;
	policy_verdict = E_VIDEO;
	gen++;
	pass_ms(DP_HOLD_MS / 2u);
	EXPECT(n_glitch == 1u && n_lost == 0u, "%s", "loss of a shown stream: parked, not lost");
	lock_st = IN_ST_VIDEO;
	policy_verdict = E_OK;
	gen++;
	pass_ms(DP_HOLD_MS * 2u);
	EXPECT(n_timing == 2u && n_lost == 0u, "%s", "back in time: planned again");

	policy_verdict = E_POLICY;
	gen++;
	pass_ms(DP_HOLD_MS / 2u);
	gen++; /* another refused one: the time goes on */
	pass_ms(DP_HOLD_MS / 2u);
	EXPECT(n_lost == 0u, "%s", "standing for just under DP_HOLD_MS");
	pass_ms(1u);
	EXPECT(n_lost == 1u && svc_dp.fed == 0u, "%s", "told once it has stood for DP_HOLD_MS");
	pass_ms(DP_HOLD_MS * 2u);
	EXPECT(n_lost == 1u, "%s", "told once");

	policy_verdict = E_OK;
	gen++;
	pass_ms(1u);
	policy_verdict = E_VIDEO;
	lock_st = IN_ST_NONE;
	gen++;
	pass_ms(2u);
	EXPECT(n_lost == 1u, "%s", "a loss with the cable in waits");
	tc_st = TYPEC_DETACHED;
	pass_ms(1u);
	EXPECT(n_lost == 2u, "%s", "the cable out ends the wait at once");
}

/* a refused description the input service shows stays told until it goes or changes */
static void test_refused(void)
{
	struct mode_decision XDATA d;

	reset();
	tc_st = TYPEC_ATTACHED;
	policy_verdict = E_VIDEO;
	to_run();
	n_release = 0u;
	ref_known = true;
	ref_shown = 1u;
	lock_st = IN_ST_VIDEO;
	policy_verdict = E_POLICY;
	gen++;
	pass_ms(DP_HOLD_MS - 1u);
	EXPECT(n_ref == 0u, "%s", "refused: not told before DP_HOLD_MS");
	pass_ms(2u);
	EXPECT(n_ref == 1u && n_lost == 0u && n_timing == 0u && svc_dp.fed == 1u, "%s",
	       "told as refused, no loss");
	EXPECT(svc_in_dp.known && svc_in_dp.t.h_total == 4400u && !svc_in_dp.avmute &&
		       svc_in_dp.pixel_rep == 1u,
	       "%s", "its timing is published");
	memset(&d, 0, sizeof(d));
	svc_dp_refusal(&d);
	EXPECT(d.reason == POLICY_REASON_HT_COUNTER, "refusal: reason %u", d.reason);
	pass_ms(DP_STREAM_MS * 2u);
	EXPECT(n_ref == 1u && n_lost == 0u && n_glitch == 0u && n_release == 0u, "%s",
	       "it stands: told once, the path stays");

	policy_verdict = E_VIDEO; /* the source sets another mode */
	gen++;
	pass_ms(DP_HOLD_MS / 2u);
	EXPECT(n_glitch == 1u && n_lost == 0u, "%s", "gone: a loss begins to stand");
	svc_dp_refusal(&d);
	EXPECT(d.reason == POLICY_REASON_HT_COUNTER, "%s", "the reason stays meanwhile");
	policy_verdict = E_OK;
	gen++;
	pass_ms(DP_HOLD_MS * 2u);
	EXPECT(n_timing == 1u && n_lost == 0u && n_ref == 1u, "%s", "the next mode is accepted");

	ref_known = false;
	policy_verdict = E_POLICY;
	gen++;
	pass_ms(DP_HOLD_MS + 1u);
	EXPECT(n_ref == 2u && !svc_in_dp.known && svc_dp.fed == 1u, "%s",
	       "refused without a timing: told, none published");
	policy_verdict = E_VIDEO;
	lock_st = IN_ST_NONE;
	gen++;
	pass_ms(DP_HOLD_MS + 1u);
	EXPECT(n_lost == 1u && svc_dp.fed == 0u, "%s", "the source left: a loss");

	/* the cable out while a refusal waits: a loss, no card */
	lock_st = IN_ST_VIDEO;
	policy_verdict = E_OK;
	gen++;
	pass_ms(1u);
	policy_verdict = E_POLICY;
	gen++;
	pass_ms(2u);
	tc_st = TYPEC_DETACHED;
	pass_ms(1u);
	EXPECT(n_ref == 2u && n_lost == 2u, "%s", "the cable out: no card");
}

/* a lost link keeps the path for DP_PATH_MS and its source gets one HPD interrupt */
static void test_link_lost(void)
{
	reset();
	tc_st = TYPEC_ATTACHED;
	to_run();
	lock_st = IN_ST_LOCKED;
	pass_ms(2u);
	lock_st = IN_ST_NONE;
	path_idle = 1u;
	pass_ms(DP_PATH_MS - 1u);
	EXPECT(n_irq == 1u && hpd == 1u && n_release == 0u, "%s",
	       "link lost: one HPD interrupt, the path stays");
	EXPECT(svc_mon_dp.links == 1u && svc_mon_dp.lost == 1u && svc_mon_dp.status == IN_ST_NONE,
	       "counts: %u trained, %u lost", svc_mon_dp.links, svc_mon_dp.lost);
	pass_ms(1u);
	EXPECT(n_irq == 1u && n_release == 1u, "%s", "still silent: the path back to HDMI");

	path_idle = 0u;
	lock_st = IN_ST_LOCKED;
	pass_ms(1u);
	lock_st = IN_ST_NONE; /* the source itself starts a new training */
	pass_ms(1u);
	lock_st = IN_ST_LOCKED;
	pass_ms(1u);
	EXPECT(n_irq == 1u, "%s", "a new training of the source: no interrupt");
	EXPECT(svc_mon_dp.links == 3u && svc_mon_dp.lost == 1u, "counts: %u trained, %u lost",
	       svc_mon_dp.links, svc_mon_dp.lost);

	awake = false;
	lock_st = IN_ST_NONE;
	path_idle = 1u;
	pass_ms(DP_PATH_MS);
	EXPECT(n_irq == 1u && n_release == 2u, "%s",
	       "a source that sleeps its display: none either");
	EXPECT(svc_mon_dp.lost == 1u, "%s", "and no lost link");
	svc_mon_dp.links = 254u;
	lock_st = IN_ST_VIDEO;
	pass_ms(2u);
	EXPECT(svc_mon_dp.links == 255u && svc_mon_dp.status == IN_ST_VIDEO, "%s", "one more");
	lock_st = IN_ST_CLOCK;
	pass_ms(1u);
	lock_st = IN_ST_LOCKED;
	pass_ms(1u);
	EXPECT(svc_mon_dp.links == 255u, "%s", "the count stays at its end");
}

/* the input service hears of a source that stopped training, on every pass until it writes again */
static void test_quiet(void)
{
	reset();
	to_run();
	path_idle = IN_PATH_WROTE;
	svc_dp_pass();
	n_quiet = 0u;
	path_idle = IN_PATH_QUIET;
	now += DP_QUIET_MS - 1u;
	svc_dp_pass();
	EXPECT(n_quiet == 0u, "%s", "a source between two trainings is not quiet");
	path_idle = IN_PATH_WROTE;
	svc_dp_pass();
	path_idle = IN_PATH_QUIET;
	now += DP_QUIET_MS - 1u;
	svc_dp_pass();
	EXPECT(n_quiet == 0u, "%s", "a training write starts the time again");
	now += 1u;
	svc_dp_pass();
	EXPECT(n_quiet == 1u && svc_dp_trains() == 0u, "%s", "quiet after DP_QUIET_MS");
	now += 0x10000u - DP_QUIET_MS;
	svc_dp_pass();
	EXPECT(n_quiet == 2u, "%s", "still quiet when the tick has wrapped");
	path_idle = IN_PATH_WROTE;
	svc_dp_pass();
	EXPECT(n_quiet == 2u && svc_dp_trains() == 1u, "%s", "a training write ends it");
	path_idle = 0u;
}

/* a display put to sleep as for a new mode: quiet at once; a retry of the link sleeps shorter */
static void test_quiet_sleep(void)
{
	reset();
	to_run();
	path_idle = IN_PATH_WROTE;
	svc_dp_pass();
	n_quiet = 0u;
	path_idle = IN_PATH_QUIET;
	now += 500u;
	svc_dp_pass();
	awake = false;
	now += 2u * DP_SLEEP_MS;
	svc_dp_pass();
	EXPECT(n_quiet == 0u, "%s", "a late pass inside a retry's power down is no sleep");
	now += DP_SLEEP_MS - 1u;
	svc_dp_pass();
	EXPECT(n_quiet == 0u, "%s", "a short sleep is a retry of the link");
	awake = true;
	svc_dp_pass();
	path_idle = IN_PATH_WROTE;
	svc_dp_pass();
	path_idle = IN_PATH_QUIET;
	awake = false;
	svc_dp_pass();
	now += DP_SLEEP_MS - 1u;
	svc_dp_pass();
	EXPECT(n_quiet == 0u, "%s", "being awake starts the time again");
	now += 1u;
	svc_dp_pass();
	EXPECT(n_quiet == 1u && svc_dp_trains() == 0u, "%s", "quiet after DP_SLEEP_MS asleep");
	awake = true;
	svc_dp_pass();
	EXPECT(n_quiet == 2u, "%s", "awake again: quiet until its training");
	path_idle = IN_PATH_WROTE;
	svc_dp_pass();
	EXPECT(n_quiet == 2u, "%s", "its training ends it");
	path_idle = 0u;
}

/* a source that trains again and again without a description is told as lost (DP_TRY_MS) */
static void test_tries(void)
{
	unsigned int i;

	reset();
	to_run();
	path_idle = IN_PATH_QUIET;
	now += DP_QUIET_MS;
	svc_dp_pass(); /* quiet: no try yet */
	n_lost = 0u;
	for (i = 0u; i < DP_TRY_MS / 250u - 1u; i++) { /* a training every 250 ms, every link lost
							*/
		path_idle = IN_PATH_WROTE;
		lock_st = IN_ST_LOCKED;
		svc_dp_pass();
		path_idle = IN_PATH_QUIET;
		lock_st = IN_ST_NONE;
		now += 250u;
		svc_dp_pass();
	}
	EXPECT(n_lost == 0u, "%s", "tries for less than DP_TRY_MS: not lost");
	path_idle = IN_PATH_WROTE;
	now += 250u;
	svc_dp_pass();
	EXPECT(n_lost == 1u, "%s", "tries for DP_TRY_MS: told as lost");
	path_idle = 0u;
}

int main(void)
{
	test_start();
	test_plug();
	test_pulse();
	test_replug();
	test_path_and_verdict();
	test_no_stream();
	test_hold();
	test_refused();
	test_link_lost();
	test_quiet();
	test_quiet_sleep();
	test_tries();
	return expect_summary("test_svc_dp");
}
