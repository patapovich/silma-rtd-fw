// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the receiver service (svc/svc_hdmi.c) against the fake block drivers: a scripted
 * source at 2048x1536 30 Hz (TMDS about 98.6 MHz) takes the normal path from EV_START to the
 * published timing, then one clock loss restarts the detector watch; beta-2: the glitch class
 * (bad pops park and return without a PHY write, escalation, timing change) and a rate change
 * (one band row). The test plays the kernel: it fires the service's one-shot timer (the last
 * k_timer_start of TMR_HDMI) after its time. Built twice: the DP build's part (SILMA_DP, the input
 * service as stubs) adds the look held while the DP input holds the receive path.
 */
#include <stddef.h>
#include <string.h>
#include "chip/chip.h"
#include "ip/hdmi_rx/mac.h"
#include "ip/hdmi_rx/mac_deep.h"
#include "kernel/k.h"
#include "lib/edid_feat.h"       /* EDID_FEAT_VRR */
#include "lib/settings_values.h" /* SV_FREESYNC */
#include "lib/cdr_learn.h"
#include "lib/lq_limits.h"
#include "lib/mode_policy.h" /* struct mode_decision */
#include "lib/mccs.h"
#include "lib/policy_limits.h" /* POLICY_BOB, POLICY_PIC_* */
#include "ip/hdmi_rx/port3.h"
#include "lib/tmds_rate.h"
#include "lib/video_timing.h"
#include "svc/hr2.h"
#include "svc/pwr_timing.h"
#include "svc/rx_timing.h"
#include "svc/avi_fields.h"
#include "svc/svc.h"
#include "svc/svc_vrr.h"
#include "svc/svc_hdmi_glitch.h" /* svc_hdmi_glitch_is_shown() */
#include "svc/svc_hdmi_learn.h"
#include "svc/svc_hdmi_lq.h"
#include "svc/svc_hdmi_pwr.h"
#include "tests/host/expect.h"
#include "tests/host/fake_ip/fake_ip.h"
#include "lib/vary_image.h"

#ifndef SILMA_DP
#define SILMA_DP 0 /* the Makefile builds this test twice: without and with the DP build's part */
#endif

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

/* a depth the image under test refuses */
#if HDMIRX_DEEP_IMAGE
#define T_BPC_REFUSED HDMIRX_BPC_16
#else
#define T_BPC_REFUSED HDMIRX_BPC_10
#endif

#define T_RATE_100KHZ 986u /* 98.6 MHz: the bench mode of alpha */
#define T_LANE_COUNT  1000u
#define T_H_TOTAL     2128u
#define T_V_TOTAL     1545u
#define T_H_ACTIVE    2048u
#define T_V_ACTIVE    1536u
#define T_H_START     72u
#define T_V_START     6u
#define T_MAX_EVENTS  400u
#define T_HPD_LOW_MS  200u /* RX_HPD_LOW_MS of svc_hdmi.c */
/* CED flag reads of a bad proxy window: three set samples, each cleared by its re-arm */
#define T_BAD_READS 7u
/* CED flag reads of the stuck-flag window: six re-armed samples in pairs, then clean */
#define T_STUCK_READS  13u
#define T_RATE2_100KHZ 1485u /* another rate (148.5 MHz): another band row */
#define T_RATE3_100KHZ 2093u /* 209.3 MHz: a row on the analog-CDR path (band_cols.tsv B4A) */
#define T_V_OTHER      1600u /* V total of another timing at the same line rate */
#define T_ESCALATE_MS  1000u /* GLITCH_ESCALATE_MS */
#define T_LOOK_MS      5u    /* RX_STEP_POLL_MS: the watch look period */
#define T_PARK_LOOK_MS 2u    /* RX_POLL_MS: the look period of a parked picture (RXS_GLITCH) */
#define T_HDMI_POLLS   130u /* RX_HDMI_MS 130, a look every tick: HDMI flag polls, the last final */
/* verify and measure set-up before the first result: HDMI flag, sync, packets (RX_*_MS) */
#define T_HDMI_STEPS_MS 400u
/* RX_CDR_RECHECKS and RX_CDR_RELOCKS of svc/svc_hdmi.c */
#define T_CDR_RECHECKS 2u
#define T_CDR_RELOCKS  3u
#define T_CODE_GONE_MS 200u /* RX_CODE_GONE_MS of svc/svc_hdmi.c */
#define T_SYNC_LOCKS   3u   /* RX_SYNC_LOCKS of svc/svc_hdmi.c */

#if SILMA_DP
uint8_t XDATA svc_dp_away; /* svc/svc_dp.c: 1 = no source at the USB-C port */
/*
 * the DP build's input service as the HDMI receiver sees it: its input is the shown one, its
 * events go to the display path, and the receive path is the scripted t_path
 */
struct svc_in_timing XDATA svc_in;
static uint8_t t_path = SVC_PATH_HDMI; /* SVC_PATH_BACK / KEEP are answered once, then HDMI */

void svc_input_hdmi(uint8_t ev)
{
	memcpy(&svc_in, &svc_in_hdmi, sizeof(svc_in));
	if (ev == EV_IN_LOST)
		svc_in.known = false; /* as show_none() of svc/svc_input.c */
	k_post(SVC_DISP, ev);
}

static uint8_t t_free; /* svc_input_hdmi_free() answer: 1 = the DP path's own clock */
static uint8_t t_idle_err;

void svc_input_hdmi_idle(uint8_t err)
{
	t_idle_err = err;
	if (err != E_VIDEO)
		t_free = 0u;
}

uint8_t svc_input_hdmi_free(void)
{
	return t_free;
}

static uint16_t t_held; /* the count svc_input_hdmi_still() was asked for */

uint8_t svc_input_hdmi_still(uint16_t held)
{
	t_held = held;
	return t_free;
}

static uint8_t t_shown; /* svc_input_nosig() answer: 1 = an input is shown */
static bool t_gone;     /* the next call hands the tick t_gone_at over, as after a select */
static uint16_t t_gone_at;

uint8_t svc_input_nosig(uint16_t XDATA *t_nosig)
{
	if (t_gone) {
		t_gone = false;
		*t_nosig = t_gone_at;
	}
	return t_shown;
}

static uint8_t t_counts = 1u; /* svc_input_hdmi_counts() answer: 0 = select DP */
static unsigned int t_nopics; /* svc_input_nopic() calls */
static uint8_t t_other;       /* its answer: 1 = the other input holds a picture */

uint8_t svc_input_nopic(void)
{
	t_nopics++;
	return t_other;
}

uint8_t svc_input_hdmi_counts(void)
{
	return t_counts;
}

uint8_t svc_input_hdmi_path(void)
{
	uint8_t p = t_path;

	if (p == SVC_PATH_BACK || p == SVC_PATH_KEEP)
		t_path = SVC_PATH_HDMI;
	return p;
}

static uint8_t t_park = 1u; /* svc_input_hdmi_park() answer: 0 = inside the grace */

uint8_t svc_input_hdmi_park(void)
{
	return t_park;
}

void svc_dp_rx_up(void)
{
}
#endif

static uint16_t h_period; /* a counting H period of the test mode (set_h_period()) */
static bool watched;      /* the service looked at the watch since the last pending_ms() */

static uint16_t seen; /* log entries already looked at by pending_ms() */

/* time of the service's timer started since the last look, -1 = none running */
static int pending_ms(void)
{
	int ms = -1;
	uint16_t n = fake_calls();
	uint16_t i;

	for (i = seen; i < n && i < FAKE_LOG_MAX; i++) {
		const struct fake_call *c = fake_call_at(i);

		if (strcmp(c->verb, "measure_watch_poll") == 0)
			watched = true;
		if (c->arg[0] != TMR_HDMI)
			continue;
		if (strcmp(c->verb, "k_timer_start") == 0)
			ms = c->arg[1];
		else if (strcmp(c->verb, "k_timer_stop") == 0)
			ms = -1;
	}
	seen = n;
	return ms;
}

/* RX_NOSIGNAL_MS of svc_hdmi.c: RXS_WAIT_CLK waits this long for the stable interrupt */
#define T_WAIT_CLK_MS 2500
/* RX_REARM_MAX and RX_POLL_MS of svc/svc_hdmi.c */
#define T_STORM_REARMS  50u /* design:rx-rules storm guard: re-arms before the service polls */
#define T_STORM_POLL_MS 2
#define T_FREE_POLL_MS  100 /* RX_FREE_POLL_MS of svc/svc_hdmi.c */
/* PWR_NOSIGNAL_MS (spec/power/pwr_timing.tsv nosignal): no signal this long -> power saving */
#define T_NOSIG_MS      2300
#define T_SLEEP_MS      500 /* RX_SLEEP_MS and RX_LOOK_MS of svc/svc_hdmi.c */
#define T_SLEEP_LOOK_MS 60
/* PWR_NOSIGNAL_CARD_MS (nosignal_card): no signal this long -> the OSD's no signal card */
#define T_CARD_MS 1000
/* spec/power/pwr_timing.tsv keywake; the key-wake test's times (ms) */
#define T_KW_MS           15000
#define T_KW_LIT_MS       450   /* the backlight after the key (emu2 wake: lit ~+420 ms) */
#define T_KW_LOOK_MS      21    /* RX_KEY_LOOK_MS and one tick */
#define T_KW_KEY2_MS      5000  /* the second key */
#define T_KW_LONG_MS      70000 /* saving longer than the 16-bit tick wraps */
#define T_RATE_OOR_100KHZ 3500u /* 350 MHz: above the top band row (review L1 refusal) */

/*
 * deliver one event, then fire the timer as long as the service keeps one running and is not
 * waiting for the clock (its WAIT_CLK timer restarts the detector each T_WAIT_CLK_MS)
 */
static int pump_max = T_CARD_MS; /* a wait this long ends pump() */
#define T_OOR_LOOK_MS 100        /* RX_OOR_LOOK_MS of svc/svc_hdmi.c: the look of RXS_OOR */

static unsigned int pump(uint8_t ev)
{
	unsigned int events = 1;
	int ms;

	watched = false;
	svc_hdmi_run(ev);
	while ((ms = pending_ms()) >= 0 && ms < pump_max && events < T_MAX_EVENTS && !watched) {
		fake_now = (uint16_t)(fake_now + ms);
		svc_hdmi_run(EV_TIMER);
		events++;
	}
	return events;
}

static void fill_timing(struct video_timing XDATA *t)
{
	memset(t, 0, sizeof(*t));
	t->h_total = T_H_TOTAL;
	t->v_total = T_V_TOTAL;
	t->h_active = T_H_ACTIVE;
	t->v_active = T_V_ACTIVE;
	t->h_period = h_period;
	t->v_period = T_V_TOTAL;
}

/* a pop that does not count (garbled: no H period) */
static void fill_bad(struct video_timing XDATA *t)
{
	fill_timing(t);
	t->h_period = 0u;
}

/* a counting pop on another timing */
static void fill_other(struct video_timing XDATA *t)
{
	fill_timing(t);
	t->v_total = T_V_OTHER;
	t->v_period = T_V_OTHER;
}

static void fill_window(struct video_window XDATA *w)
{
	w->h_start = T_H_START;
	w->h_end = T_H_START + T_H_ACTIVE - 1u;
	w->v_start = T_V_START;
	w->v_end = T_V_START + T_V_ACTIVE - 1u;
}

/* smallest detector count that gives the rate */
static uint16_t count_of(uint16_t rate_100khz)
{
	uint16_t c;

	for (c = 1u; c < 0xFFFFu; c++)
		if (tmds_rate_100khz(c) == rate_100khz)
			return c;
	return 0u;
}

static uint16_t count_for_rate(void)
{
	return count_of(T_RATE_100KHZ);
}

/* an H period the lib takes as counting at the test rate (video_timing_counting()) */
static void set_h_period(void)
{
	struct video_timing t;

	h_period = 1u;
	fill_timing(&t);
	for (h_period = 1u; h_period < 0xFFFFu; h_period++) {
		t.h_period = h_period;
		if (video_timing_counting(&t, count_for_rate(), POP_CLK_TOL_SHIFT))
			return;
	}
}

static void script_source(uint16_t count)
{
	static const uint16_t mode[] = { MODE_RUN };
	static const uint16_t one[] = { 1u };
	static const uint16_t pwr[] = { 5u, STEP_DONE };
	static const uint16_t lock[] = { 3u, 3u, STEP_DONE };
	static const uint16_t signal[] = { HDMIRX_SIGNAL_HDMI };
	static const uint16_t sync[] = { HDMIRX_SEEN_DATA | HDMIRX_SEEN_SYNCS };
	static const uint16_t bpc[] = { 8u };
	static const uint16_t lane[] = { T_LANE_COUNT };
	const uint16_t cnt[] = { count };

	fake_script("k_get_mode", mode, 1u);
	fake_script("k_display_up", one, 1u);
	fake_script("chip_pwr_up_step", pwr, 2u);
	fake_script("hdmirx_clkdet_count", cnt, 1u);
	fake_script("hdmirx_phy_lock_step", lock, 3u);
	fake_script("hdmirx_mac_lane_count", lane, 1u);
	fake_script("hdmirx_mac_signal", signal, 1u);
	fake_script("hdmirx_mac_sync_seen", sync, 1u);
	fake_script("hdmirx_mac_avi", one, 1u); /* data byte 1 stays 0: RGB */
	fake_script("hdmirx_mac_colour_depth", bpc, 1u);
	fake_script("measure_active_read", one, 1u);
	fake_measure_read_fill = fill_timing;
	fake_measure_active_fill = fill_window;
}

/* a and b are recorded, a before b */
static bool before(const char *a, const char *b)
{
	int ia = fake_find(a, 0);
	int ib = fake_find(b, 0);

	return ia >= 0 && ib >= 0 && ia < ib;
}

/*
 * key P02.AF.hs_inv / vs_inv (seq/rx_mac_init.tsv step 32 note): the MAC set-up leaves the
 * sync invert bits alone, so every measure_start needs its own hdmirx_mac_sync_invert call with
 * the board values since the measure before. Return: the number of measures checked, -1 on a miss.
 */
static int invert_before_each_measure(void)
{
	int m, prev = -1, inv, n = 0;

	for (m = fake_find("measure_start", 0); m >= 0;
	     m = fake_find("measure_start", (uint16_t)(m + 1))) {
		inv = fake_find("hdmirx_mac_sync_invert", (uint16_t)(prev + 1));
		if (inv < 0 || inv > m || fake_call_at((uint16_t)inv)->arg[0] != RX_SYNC_INVERT_H ||
		    fake_call_at((uint16_t)inv)->arg[1] != RX_SYNC_INVERT_V)
			return -1;
		prev = m;
		n++;
	}
	return n;
}

static void test_normal_path(void)
{
	uint16_t lines;
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	uint16_t count = count_for_rate();
	int i;

	fake_reset();
	seen = 0u;
	EXPECT(count != 0u, "a detector count gives %u x 100 kHz", T_RATE_100KHZ);
	script_source(count);

	pump(EV_START);
	EXPECT(fake_count("board_hdmi_hpd") == 1u, "HPD raised once before the clock");
	i = fake_find("chip_hdmi_irq_route", 0);
	EXPECT(i >= 0 && fake_find("k_timer_start", (uint16_t)i) >= 0 &&
		       fake_call_at((uint16_t)fake_find("k_timer_start", (uint16_t)i))->arg[1] ==
			       T_HPD_LOW_MS,
	       "HPD low time after the interrupt routing");
	EXPECT(fake_find("hdmirx_phy_lock_begin", 0) == -1, "no PHY lock before a stable clock");

	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);

	EXPECT(before("chip_pwr_up_step", "hdmirx_phy_init"), "power group before the PHY");
	EXPECT(before("hdmirx_phy_init", "hdmirx_mac_init"), "PHY before MAC");
	EXPECT(before("hdmirx_clkdet_init", "chip_hdmi_irq_route"), "detector before the routing");
	EXPECT(before("hdmirx_phy_term", "board_hdmi_hpd"), "terminations before HPD");
	i = fake_find("hdmirx_phy_lock_begin", 0);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == tmds_band(T_RATE_100KHZ),
	       "PHY lock with the band of the rate");
	EXPECT(fake_count("hdmirx_phy_lock_step") == 3u, "lock steps until done");
	EXPECT(before("hdmirx_phy_lock_step", "hdmirx_mac_input_restart"),
	       "MAC restart after lock");
	/* design:cdr-learning: a clean first lock costs nothing, no CDR learning cell is tried */
	EXPECT(fake_count("hdmirx_phy_retrig_cell") == 0u &&
		       fake_count("hdmirx_phy_retrig_step") == 0u,
	       "no CDR learning on a clean lock");
	i = fake_find("hdmirx_mac_lane_count", 0);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[1] == T_RATE_100KHZ,
	       "lane count at the rate");
	EXPECT(fake_count("hdmirx_mac_lane_count") == 4u, "clock lane and three data lanes");
	EXPECT(before("hdmirx_mac_avi", "hdmirx_mac_video_out"), "AVI before video out");
	i = fake_find("hdmirx_mac_video_out", 0);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == 1u, "video out on");
	/* key P02.A7.de_only (rx_mac_verify #53): sync from DE once accepted, before the measure */
	EXPECT(before("hdmirx_mac_video_out", "hdmirx_mac_de_only") &&
		       before("hdmirx_mac_de_only", "measure_start"),
	       "de_only after video out, before the measure");
	i = fake_find("hdmirx_mac_de_only", 0);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == 1u, "syncs made from DE");
	i = fake_find("measure_start", 0);
	EXPECT(i >= 0 && (fake_call_at((uint16_t)i)->arg[0] & MEASURE_SRC_PORT) == MEASURE_SRC_HDMI,
	       "measure on port D1");
	EXPECT(invert_before_each_measure() == 1, "sync invert bits set before the measure");
	EXPECT(fake_count("measure_read") == 3u, "three equal measures, got %u",
	       fake_count("measure_read"));
	EXPECT(before("measure_read", "measure_active_start"), "active window after the measures");
	i = fake_find("measure_active_read", 0);
	EXPECT(i >= 0 && fake_find("measure_watch_start", (uint16_t)i) > i,
	       "published: the on-line watch starts");
	EXPECT(SVC_IN_HDMI.known, "published: the record holds a timing");
	EXPECT(svc_hdmi_ddcci_state() == 0u, "published: DDC/CI state %02X",
	       svc_hdmi_ddcci_state());
	/* the mode policy refuses it (no size, svc/svc_disp.c is the real one): the timing stays */
	lines = svc_in.t.v_active;
	svc_in.t.v_active = 0u;
	svc_disp_run(EV_IN_TIMING);
	for (i = 0; i < 64 && !svc_disp_refused(); i++)
		svc_disp_run(EV_DISP_PLAN);
	EXPECT(svc_hdmi_ddcci_state() == MCCS_TIMING_OUT_OF_RANGE, "refused: DDC/CI state %02X",
	       svc_hdmi_ddcci_state());
	svc_in.t.v_active = lines;
	svc_disp_run(EV_IN_LOST);
	EXPECT(svc_hdmi_ddcci_state() == 0u, "refusal over: DDC/CI state %02X",
	       svc_hdmi_ddcci_state());
	EXPECT(fake_find("hdmirx_mac_video_out",
			 (uint16_t)(fake_find("hdmirx_mac_video_out", 0) + 1)) == -1,
	       "video stays on");
	i = fake_find("hdmirx_mac_signal", 0);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == 0u &&
		       fake_count("hdmirx_mac_signal") == 1u,
	       "HDMI flag at once: one signal call, not the final one");
}

/* AVI data byte 2 of the picture-aspect test (M1:M0 in bits 5:4) */
static uint8_t avi_byte2;

static void fill_avi(uint8_t XDATA *pb5)
{
	pb5[AVI_PIC_BYTE] = avi_byte2;
}

/*
 * design:aspect: the published picture aspect is the AVI M1:M0 field (01 4:3, 10 16:9, 00 none,
 * 11 kept for the policy to ignore); the active-format bits (3:0) do not change it
 */
static void test_pic_aspect(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t none[] = { HDMIRX_SIGNAL_NONE };
	static const uint8_t byte2[] = { 0x10u, 0x2Au, 0x00u, 0x30u, 0x18u };
	static const uint8_t pic[] = { POLICY_PIC_4_3, POLICY_PIC_16_9, POLICY_PIC_NONE,
				       AVI_PIC_MASK, POLICY_PIC_4_3 };
	uint8_t i;

	for (i = 0u; i < sizeof(byte2); i++) {
		fake_reset();
		seen = 0u;
		script_source(count_for_rate());
		avi_byte2 = byte2[i];
		fake_avi_fill = fill_avi;
		pump(EV_START);
		fake_script("k_tmds_take", stable, 2u);
		pump(EV_IRQ);
		EXPECT(fake_find("measure_watch_start", 0) >= 0, "AVI %02X: published", byte2[i]);
		EXPECT(svc_in.pic_aspect == pic[i], "AVI byte 2 %02X: picture aspect %u, got %u",
		       byte2[i], pic[i], svc_in.pic_aspect);
	}
	/* a DVI source after that HDMI one: no AVI, so none (not the bytes of the source before) */
	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_mac_signal", none, 1u);
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(fake_find("measure_watch_start", 0) >= 0, "DVI after HDMI: published");
	EXPECT(svc_in.pic_aspect == POLICY_PIC_NONE && svc_in.pixel_rep == POLICY_PIXEL_REP_NONE,
	       "DVI after HDMI: picture aspect %u, repetition %u", svc_in.pic_aspect,
	       svc_in.pixel_rep);
}

/*
 * the published source polarity is the MAC's view of the stream's syncs (hdmirx_mac_sync_signs()),
 * read at each publish (signs 0 = both low-going: the fake's default, so the read itself is
 * checked too)
 */
static void test_src_polarity(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	uint16_t signs;

	for (signs = 0u; signs <= (VIDEO_HSYNC_POSITIVE | VIDEO_VSYNC_POSITIVE); signs++) {
		fake_reset();
		seen = 0u;
		script_source(count_for_rate());
		fake_script("hdmirx_mac_sync_signs", &signs, 1u);
		pump(EV_START);
		fake_script("k_tmds_take", stable, 2u);
		pump(EV_IRQ);
		EXPECT(fake_find("measure_watch_start", 0) >= 0, "signs %u: published", signs);
		EXPECT(svc_in.src_polarity == signs, "signs %u: source polarity %u", signs,
		       svc_in.src_polarity);
		EXPECT(fake_find("hdmirx_mac_sync_signs", 0) >= 0, "signs %u: read at the publish",
		       signs);
	}
}

/* AVI data bytes 1-5 of the source in test_ycc() and test_avi_change() */
static uint8_t avi_src[HDMIRX_AVI_BYTES];

static void fill_avi_src(uint8_t XDATA *pb5)
{
	memcpy(pb5, avi_src, HDMIRX_AVI_BYTES);
}

static uint8_t avi_byte3;
static uint8_t avi_byte4;

static void fill_avi_range(uint8_t XDATA *pb5)
{
	pb5[AVI_QUANT_BYTE] = avi_byte3;
	pb5[AVI_VIC_BYTE] = avi_byte4;
}

/*
 * design:range: the published range is the AVI Q1:Q0 field when it says limited (01) or full (10),
 * else the default of the VIC (CTA-861: 0 and 1 full, every other VIC limited); the other bits of
 * byte 3 (colorimetry extension, IT content, scaling) do not change it; a DVI input is full
 */
static void test_range(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t none[] = { HDMIRX_SIGNAL_NONE };
	static const uint8_t byte3[] = { 0x04u, 0x08u, 0x00u, 0x00u, 0x00u, 0x00u,
					 0x0Cu, 0x88u, 0xF3u, 0x0Cu, 0x04u };
	static const uint8_t byte4[] = { 0x00u, 0x10u, 0x00u, 0x01u, 0x10u, 0x04u,
					 0x00u, 0x10u, 0x10u, 0x10u, 0x01u };
	static const bool lim[] = { true,  false, false, false, true, true,
				    false, false, true,  true,  true };
	uint8_t i;

	for (i = 0u; i < sizeof(byte3); i++) {
		fake_reset();
		seen = 0u;
		script_source(count_for_rate());
		avi_byte3 = byte3[i];
		avi_byte4 = byte4[i];
		fake_avi_fill = fill_avi_range;
		pump(EV_START);
		fake_script("k_tmds_take", stable, 2u);
		pump(EV_IRQ);
		EXPECT(fake_find("measure_watch_start", 0) >= 0, "AVI %02X %02X: published",
		       byte3[i], byte4[i]);
		EXPECT(svc_in.fmt == (lim[i] ? SVC_FMT_LIMITED : 0u),
		       "AVI byte 3 %02X, VIC %u: limited %u, got %u", byte3[i], byte4[i], lim[i],
		       svc_in.fmt);
	}
	/* a DVI source after a limited HDMI one: full (not the bytes of the source before) */
	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_mac_signal", none, 1u);
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(fake_find("measure_watch_start", 0) >= 0, "DVI after HDMI: published");
	EXPECT(svc_in.fmt == 0u, "DVI after a limited HDMI source: full");
}

/*
 * design:ycc: YCbCr 4:4:4 and 4:2:2 are published with their matrix and range, and the porch gets
 * their black; without a colorimetry the lines of the picture say the matrix (this one has more
 * than 576). A DVI source after it is RGB again
 */
static void test_ycc(void)
{
	static const struct {
		uint8_t avi[HDMIRX_AVI_BYTES];
		uint8_t fmt;
	} c[] = {
		{ { 0x50u, 0x68u, 0x00u, 0u, 0x00u }, SVC_FMT_YCC_601 | SVC_FMT_LIMITED },
		{ { 0x50u, 0xA8u, 0x08u, 4u, 0x00u }, SVC_FMT_YCC_709 | SVC_FMT_LIMITED },
		{ { 0x50u, 0x68u, 0x04u, 4u, 0x40u }, SVC_FMT_YCC_601 }, /* YQ full */
		{ { 0x50u, 0x68u, 0x00u, 0u, 0x80u }, SVC_FMT_YCC_601 | SVC_FMT_LIMITED },
		{ { 0x30u, 0xA8u, 0x00u, 0u, 0x40u }, SVC_FMT_YCC_709 | SVC_FMT_HALF },
		{ { 0x30u, 0x28u, 0x00u, 0u, 0x00u },
		  SVC_FMT_YCC_709 | SVC_FMT_LIMITED | SVC_FMT_HALF },
		{ { 0x50u, 0xE8u, 0x00u, 0u, 0x00u }, SVC_FMT_YCC_601 | SVC_FMT_LIMITED },
		{ { 0x50u, 0xE8u, 0x10u, 0u, 0x00u }, SVC_FMT_YCC_709 | SVC_FMT_LIMITED },
		{ { 0x50u, 0xE8u, 0x20u, 0u, 0x40u }, SVC_FMT_YCC_601 },
		{ { 0x50u, 0xE8u, 0x50u, 0u, 0x00u }, SVC_FMT_YCC_2020 | SVC_FMT_LIMITED },
		{ { 0x50u, 0xE8u, 0xE0u, 0u, 0x40u }, SVC_FMT_YCC_2020 },
		{ { 0x10u, 0xE8u, 0x50u, 0u, 0x00u }, 0u }, /* RGB in BT.2020: no matrix */
		/* 7.3: RGB ignores YQ; the reserved Q and YQ mean the default */
		{ { 0x10u, 0x28u, 0x04u, 0u, 0x40u }, SVC_FMT_LIMITED },
		{ { 0x10u, 0x28u, 0x08u, 4u, 0x00u }, 0u },
		{ { 0x10u, 0x28u, 0x0Cu, 4u, 0x40u }, SVC_FMT_LIMITED },
		{ { 0x10u, 0x28u, 0x0Cu, 0u, 0x40u }, 0u },
		{ { 0x50u, 0xA8u, 0x00u, 4u, 0xC0u }, SVC_FMT_YCC_709 | SVC_FMT_LIMITED },
	};
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t none[] = { HDMIRX_SIGNAL_NONE };
	bool ycc;
	uint8_t i;

	for (i = 0u; i <= ARRAY_SIZE(c); i++) {
		fake_reset();
		seen = 0u;
		script_source(count_for_rate());
		if (i < ARRAY_SIZE(c))
			memcpy(avi_src, c[i].avi, sizeof(avi_src));
		else
			fake_script("hdmirx_mac_signal", none, 1u); /* DVI after 4:4:4 */
		fake_avi_fill = fill_avi_src;
		pump(EV_START);
		fake_script("k_tmds_take", stable, 2u);
		pump(EV_IRQ);
		EXPECT(fake_find("measure_watch_start", 0) >= 0, "format case %u: published", i);
		EXPECT(svc_in.fmt == (i < ARRAY_SIZE(c) ? c[i].fmt : 0u),
		       "format case %u: %02X published", i, svc_in.fmt);
		ycc = i < ARRAY_SIZE(c) &&
		      (c[i].avi[AVI_COLOUR_BYTE] & AVI_COLOUR_MASK) != AVI_COLOUR_RGB;
		EXPECT((fake_find("hdmirx_mac_porch_ycc", 0) >= 0) == ycc,
		       "format case %u: the porch colour of YCbCr", i);
	}
	fake_avi_fill = NULL;
}

/*
 * key P02.AF.dvi (seq/rx_mac_verify.tsv): a DVI source (no HDMI flag) polls without the final
 * flag until 130 ms, then one final call writes the DVI mode bit; the DVI path skips the packets
 */
static void test_dvi(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t none[] = { HDMIRX_SIGNAL_NONE };
	uint16_t i;
	uint16_t finals = 0u;
	int last = -1;
	int at;

	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_mac_signal", none, 1u);
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);

	for (i = 0u; i < fake_count("hdmirx_mac_signal"); i++) {
		at = fake_find("hdmirx_mac_signal", (uint16_t)(last + 1));
		if (at < 0)
			break;
		last = at;
		finals = (uint16_t)(finals + fake_call_at((uint16_t)at)->arg[0]);
	}
	EXPECT(fake_count("hdmirx_mac_signal") == T_HDMI_POLLS,
	       "the service polls the HDMI flag each poll period up to its time, %u calls",
	       fake_count("hdmirx_mac_signal"));
	EXPECT(finals == 1u && last >= 0 && fake_call_at((uint16_t)last)->arg[0] == 1u,
	       "exactly one final call, the last one (finals %u)", finals);
	EXPECT(fake_count("hdmirx_mac_avi") == 0u, "DVI: no AVI read");
	at = fake_find("hdmirx_mac_video_out", 0);
	EXPECT(at > last && fake_call_at((uint16_t)at)->arg[0] == 1u,
	       "DVI: video out after the kind");
	EXPECT(fake_find("measure_start", 0) > at, "DVI: the measure runs");
}

/*
 * key P02.AF.dvi (seq/rx_mac_verify.tsv steps 16a-16b): after a DVI source the link goes and
 * an HDMI source comes; the service calls the detection restart before the first HDMI flag poll of
 * the new source, and the new source takes the HDMI path. The bit write itself is the driver's
 * (ip/hdmi_rx/mac.c), not checked here: the fake records the call only. Runs on the state
 * test_dvi() leaves (DVI source published).
 */
static void test_dvi_to_hdmi(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };
	uint16_t mark;
	int restart;
	int poll;

	EXPECT(fake_count("hdmirx_mac_detect_restart") == 1u, "DVI source: one detection restart");

	mark = fake_calls();
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	EXPECT(fake_find("hdmirx_mac_detect_restart", mark) == -1 &&
		       fake_find("hdmirx_mac_signal", mark) == -1,
	       "loss: no detection without a link");

	mark = fake_calls();
	script_source(count_for_rate());
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	restart = fake_find("hdmirx_mac_detect_restart", mark);
	poll = fake_find("hdmirx_mac_signal", mark);
	EXPECT(restart >= 0 && poll > restart,
	       "swap: detection restart before the first HDMI flag poll (%d, %d)", restart, poll);
	EXPECT(poll >= 0 && fake_call_at((uint16_t)poll)->arg[0] == 0u &&
		       fake_find("hdmirx_mac_signal", (uint16_t)(poll + 1)) == -1,
	       "swap: HDMI flag at once, one signal call, not the final one");
	EXPECT(fake_find("hdmirx_mac_avi", mark) > poll, "swap: the HDMI path reads the AVI");
}

static void test_loss(void)
{
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };
	const uint16_t back[] = { count_for_rate() };
	uint16_t mark = fake_calls();
	int i;

	/* the count is still inside its window: false alarm */
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	EXPECT(fake_find("hdmirx_clkdet_init", mark) == -1, "false alarm: no detector restart");
	i = fake_find("hdmirx_clkdet_watch", mark);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == CLKDET_WATCH_UNSTABLE,
	       "false alarm: unstable watch armed again");

	mark = fake_calls();
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	i = fake_find("hdmirx_mac_video_out", mark);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == 0u, "loss: video out off");
	EXPECT(fake_find("hdmirx_clkdet_init", mark) > i, "loss: detector restarted");
	i = fake_find("hdmirx_clkdet_watch", mark);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == CLKDET_WATCH_STABLE,
	       "loss: watch for a stable clock again");
	EXPECT(fake_find("k_int0_arm", mark) > i, "loss: INT0 armed again");
	EXPECT(!SVC_IN_HDMI.known && SVC_IN_HDMI.t.v_total == T_V_TOTAL,
	       "loss: the record holds no timing (V total %u kept)", SVC_IN_HDMI.t.v_total);
	EXPECT(svc_hdmi_ddcci_state() == MCCS_TIMING_UNSTABLE, "loss: DDC/CI state %02X",
	       svc_hdmi_ddcci_state());
	i = fake_count("hdmirx_clkdet_init");
	fake_now = (uint16_t)(fake_now + T_WAIT_CLK_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_count("hdmirx_clkdet_init") == (uint16_t)(i + 1),
	       "no stable clock in WAIT_CLK: detector restarted");
	EXPECT(fake_find("hdmirx_phy_lock_begin", mark) == -1, "loss: no lock without a clock");

	/* the clock is back but no interrupt comes: the WAIT_CLK timer takes the count */
	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_now = (uint16_t)(fake_now + T_WAIT_CLK_MS);
	svc_hdmi_run(EV_TIMER);
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("hdmirx_phy_lock_begin", mark) >= 0,
	       "count in a band without the interrupt: PHY lock begins");
}

/* service svc got event ev after the mark */
static bool posted_to(uint8_t svc, uint8_t ev, uint16_t mark)
{
	uint16_t i;

	for (i = mark; i < fake_calls() && i < FAKE_LOG_MAX; i++) {
		const struct fake_call *c = fake_call_at(i);

		if (strcmp(c->verb, "k_post") == 0 && c->arg[0] == svc && c->arg[1] == ev)
			return true;
	}
	return false;
}

/* ms of the newest TMR_HDMI start after the mark, -1 = none */
static int timer_ms_since(uint16_t mark)
{
	int ms = -1;
	uint16_t i;

	for (i = mark; i < fake_calls() && i < FAKE_LOG_MAX; i++) {
		const struct fake_call *c = fake_call_at(i);

		if (strcmp(c->verb, "k_timer_start") == 0 && c->arg[0] == TMR_HDMI)
			ms = c->arg[1];
	}
	return ms;
}

/*
 * A source the handler cannot name keeps INT0 low: each re-arm brings the interrupt back. The storm
 * guard must leave RXS_WAIT_CLK polling, not asleep on the interrupt-driven wait
 */
static void test_storm(void)
{
	static const uint16_t none[] = { 0u };
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	uint16_t mark;
	uint8_t n;

	test_normal_path();
	fake_script("hdmirx_clkdet_count", none, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	svc_hdmi_run(EV_IRQ);
	fake_script("k_tmds_take", none, 1u);
	for (n = 0u; n < T_STORM_REARMS; n++)
		svc_hdmi_run(EV_IRQ);
	fake_forget();
	mark = 0u;
	svc_hdmi_run(EV_IRQ);
	EXPECT(fake_find("hdmirx_mac_irq_ack", mark) >= 0, "unknown source: MAC pending cleared");
	EXPECT(fake_find("k_int0_arm", mark) == -1, "storm: INT0 stays off");
	EXPECT(timer_ms_since(mark) == T_STORM_POLL_MS, "storm: the clock wait polls, got %d ms",
	       timer_ms_since(mark));
}

/* the clock wait without the interrupt: its full time ends and the service looks at the count */
static void full_wait(void)
{
	(void)pending_ms();
	fake_now = (uint16_t)(fake_now + T_WAIT_CLK_MS);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_TIMER);
}

/*
 * The detector keeps the count of a clock that is gone, the clock lane counter reads 0 then
 *. A clock without its interrupt still locks
 */
static void test_held_count(void)
{
	static const uint16_t none[] = { 0u };
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t lane[] = { T_LANE_COUNT };
	const uint16_t back[] = { count_for_rate() };
	uint8_t n;

	test_normal_path();
	fake_script("hdmirx_clkdet_count", none, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	fake_script("k_tmds_take", none, 1u);

	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_script("hdmirx_mac_lane_count", none, 1u);
	for (n = 0u; n < 2u; n++) {
		full_wait();
		EXPECT(fake_find("hdmirx_clkdet_init", 0u) >= 0, "a held count: no clock, restart");
		pump(EV_TIMER);
		EXPECT(fake_find("hdmirx_phy_lock_begin", 0u) == -1, "a held count: no lock tried");
	}

	fake_script("hdmirx_mac_lane_count", lane, 1u);
	full_wait();
	pump(EV_TIMER);
	EXPECT(fake_find("hdmirx_clkdet_init", 0u) == -1, "a clock without its interrupt: kept");
	EXPECT(fake_find("measure_watch_start", 0u) >= 0, "a clock without its interrupt: locked");

	/* the same in the storm guard's poll */
	fake_script("hdmirx_clkdet_count", none, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	svc_hdmi_run(EV_IRQ);
	fake_script("k_tmds_take", none, 1u);
	for (n = 0u; n < T_STORM_REARMS; n++) {
		fake_forget();
		svc_hdmi_run(EV_IRQ);
	}
	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_script("hdmirx_mac_lane_count", none, 1u);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_TIMER);
	EXPECT(timer_ms_since(0u) == T_STORM_POLL_MS, "storm: a held count, the poll goes on");
	fake_script("hdmirx_mac_lane_count", lane, 1u);
	pump(EV_TIMER);
	EXPECT(fake_find("hdmirx_phy_lock_begin", 0u) >= 0, "storm: a clock is taken");
}

/* RX_GA_POLL_MS and RX_OFF_POLL_MS of svc/svc_hdmi.c */
#define T_GA_POLL_MS  5
#define T_OFF_POLL_MS 500

/*
 * BL-166 boot check: the first board check runs at once after EV_START (it waited 500 ms, the
 * receiver started ~513 ms after the MCU start); while the boot clock steps run (MODE_BOOT) and
 * in MODE_RUN with display group A not yet up the check polls every RX_GA_POLL_MS, in the other
 * modes (safe mode, DEBUG hold-off) every 500 ms
 */
static void test_boot_check(void)
{
	static const uint16_t run[] = { MODE_BOOT, MODE_RUN };
	static const uint16_t hold[] = { MODE_HOLDOFF };
	static const uint16_t ga[] = { 0u, 0u, 1u };
	static const uint16_t pwr[] = { 5u };
	uint16_t mark;

	fake_reset();
	seen = 0u;
	fake_script("k_get_mode", run, 2u);
	fake_script("k_display_up", ga, 3u);
	fake_script("chip_pwr_up_step", pwr, 1u);
	svc_hdmi_run(EV_START);
	EXPECT(pending_ms() == 1, "EV_START: the first board check in the next pass");
	EXPECT(fake_count("chip_pwr_up_step") == 0u, "no power step at EV_START");
	svc_hdmi_run(EV_TIMER);
	EXPECT(pending_ms() == T_GA_POLL_MS && fake_count("k_display_up") == 0u,
	       "MODE_BOOT: the next check in %d ms", T_GA_POLL_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(pending_ms() == T_OFF_POLL_MS, "RUN, group A down: the next check in %d ms",
	       T_OFF_POLL_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(pending_ms() == T_OFF_POLL_MS && fake_count("chip_pwr_up_step") == 0u,
	       "still down: polls again, no power step");
	mark = fake_calls();
	svc_hdmi_run(EV_TIMER);
	EXPECT(pending_ms() == 1 && fake_find("chip_pwr_up_step", mark) == -1,
	       "group A up: RXS_PWR in the next pass");
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("chip_pwr_up_step", mark) >= 0, "then the receiver power step");

	fake_reset();
	seen = 0u;
	fake_script("k_get_mode", hold, 1u);
	fake_script("k_display_up", ga, 3u);
	svc_hdmi_run(EV_START);
	EXPECT(pending_ms() == 1, "hold-off: the first check also at once");
	svc_hdmi_run(EV_TIMER);
	EXPECT(pending_ms() == T_OFF_POLL_MS, "not RUN: checks every %d ms", T_OFF_POLL_MS);
	EXPECT(fake_count("k_display_up") == 0u, "not RUN: group A not asked");
}

/* RX_TRIES, RX_RETRY_MS and RX_PWR_BACKOFF_MS of svc/svc_hdmi.c */
#define T_PWR_TRIES      3u
#define T_PWR_RETRY_MS   1000
#define T_PWR_BACKOFF_MS 10000

/*
 * The receiver's power group never comes up: three tries, then a slow one every 10 s. The
 * no-signal steps keep their times in between (spec/power/power.md P2a, P2): the card and the
 * power saving at most one check period late, not together at the next try; a key wake is seen too
 */
static void test_power_fail(void)
{
	static const uint16_t run[] = { MODE_RUN };
	static const uint16_t ga[] = { 1u };
	static const uint16_t fail[] = { STEP_FAIL };
	long t = 0, t_card = -1, t_save = -1, t_third = -1, t_fourth = -1;
	uint8_t n, tries = 0u;
	int ms;

	fake_reset();
	seen = 0u;
	fake_now = 0u;
	rxp.t_nosig = 0u; /* as crt0 leaves it */
	fake_script("k_get_mode", run, 1u);
	fake_script("k_display_up", ga, 1u);
	fake_script("chip_pwr_up_step", fail, 1u);
	svc_hdmi_run(EV_START);
	for (n = 0u; n < 60u && t_fourth < 0; n++) {
		ms = pending_ms();
		EXPECT(ms > 0 && ms <= T_PWR_RETRY_MS, "a look at least every %d ms, got %d",
		       T_PWR_RETRY_MS, ms);
		if (ms <= 0)
			break;
		t += ms;
		fake_now = (uint16_t)t;
		fake_forget();
		seen = 0u;
		svc_hdmi_run(EV_TIMER);
		if (fake_count("chip_pwr_up_step") != 0u && ++tries == T_PWR_TRIES)
			t_third = t;
		else if (tries > T_PWR_TRIES)
			t_fourth = t;
		if (t_card < 0 && posted_to(SVC_OSD, EV_OSD_NOSIG, 0u))
			t_card = t;
		if (t_save < 0 && posted_to(SVC_PANEL, EV_PNL_SAVE, 0u))
			t_save = t;
	}
	EXPECT(t_card >= T_CARD_MS && t_card <= t_third + T_OFF_POLL_MS,
	       "the card's step at the first look after the tries, got %ld ms", t_card);
	EXPECT(t_save >= T_NOSIG_MS && t_save <= T_NOSIG_MS + T_OFF_POLL_MS,
	       "power saving at its time, got %ld ms", t_save);
	EXPECT(t_fourth - t_third >= T_PWR_BACKOFF_MS &&
		       t_fourth - t_third <= T_PWR_BACKOFF_MS + T_OFF_POLL_MS + 1,
	       "the slow try keeps its period, got %ld ms", t_fourth - t_third);

	/* back in the slow wait: a key wake, its card at the next check */
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_KEY);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_KEYWAKE, 0u), "slow wait: a key wakes the panel");
	fake_now = (uint16_t)(fake_now + T_OFF_POLL_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted_to(SVC_OSD, EV_OSD_KEYWAKE, 0u), "its card within %d ms", T_OFF_POLL_MS);
	EXPECT(fake_count("chip_pwr_up_step") == 0u, "the key wake brings no power try");
}

/*
 * M2 power (spec/power/power.md P1-P4): a loss, PWR_NOSIGNAL_MS without a clock -> power saving
 * once, then a stable clock wakes the panel and the lock goes on; ends locked as before
 */
static void test_power(void)
{
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t gone[] = { 0u };
	const uint16_t back[] = { count_for_rate() };
	uint16_t mark = fake_calls();
	uint16_t t_loss;

	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	t_loss = fake_now;
	EXPECT(posted_to(SVC_LED, EV_RUN, mark), "loss: LED searching");
	EXPECT(timer_ms_since(mark) == T_CARD_MS,
	       "loss: the first clock wait ends at the no signal card's time");
	EXPECT(!posted_to(SVC_OSD, EV_OSD_NOSIG, mark), "no card at the loss");

	mark = fake_calls();
	fake_now = (uint16_t)(t_loss + T_CARD_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted_to(SVC_OSD, EV_OSD_NOSIG, mark), "no signal %u ms: the card", T_CARD_MS);
	EXPECT(timer_ms_since(mark) == T_NOSIG_MS - T_CARD_MS,
	       "the next wait ends at the power saving time");
	EXPECT(!posted_to(SVC_PANEL, EV_PNL_SAVE, mark), "no power saving at the card");

	mark = fake_calls();
	fake_now = (uint16_t)(t_loss + T_NOSIG_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_SAVE, mark), "no signal %u ms: power saving",
	       T_NOSIG_MS);
	EXPECT(!posted_to(SVC_OSD, EV_OSD_NOSIG, mark), "one card per loss");
	EXPECT(posted_to(SVC_LED, EV_LED_SAVE, mark), "power saving: red LED");
	EXPECT(fake_find("hdmirx_clkdet_init", mark) == -1,
	       "the detector restart keeps its own period");
	EXPECT(timer_ms_since(mark) == T_WAIT_CLK_MS - T_NOSIG_MS, "the rest of the clock wait");

	mark = fake_calls();
	fake_now = (uint16_t)(t_loss + T_WAIT_CLK_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_count("hdmirx_clkdet_init") > 0u && fake_find("hdmirx_clkdet_init", mark) >= 0,
	       "no clock at the full wait: detector restarted");
	(void)pending_ms();
	fake_now = (uint16_t)(fake_now + T_WAIT_CLK_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(!posted_to(SVC_PANEL, EV_PNL_SAVE, mark), "power saving asked once");

	mark = fake_calls();
	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_WAKE, mark), "a stable clock wakes the panel");
	EXPECT(posted_to(SVC_LED, EV_RUN, mark) && !posted_to(SVC_LED, EV_LED_ACTIVE, mark), "%s",
	       "P4: LED searching until the picture is on (it may be refused)");
	EXPECT(fake_find("hdmirx_phy_lock_begin", mark) >= 0, "wake: the PHY lock goes on");
	EXPECT(fake_find("measure_watch_start", mark) >= 0, "wake: locked again");

	mark = fake_calls();
	svc_hdmi_run(EV_DISP_ARMED);
	EXPECT(posted_to(SVC_LED, EV_LED_ACTIVE, mark), "picture on: LED active");

	/* a second loss has its own card */
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	mark = fake_calls();
	fake_now = (uint16_t)(fake_now + T_CARD_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted_to(SVC_OSD, EV_OSD_NOSIG, mark), "the next loss: a card again");
	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	svc_hdmi_run(EV_DISP_ARMED);
}

/* SVC_DISP got this event after the mark */
static bool posted(uint8_t ev, uint16_t mark)
{
	uint16_t i;

	for (i = mark; i < fake_calls() && i < FAKE_LOG_MAX; i++) {
		const struct fake_call *c = fake_call_at(i);

		if (strcmp(c->verb, "k_post") == 0 && c->arg[0] == SVC_DISP && c->arg[1] == ev)
			return true;
	}
	return false;
}

/* calls after the mark that write the link or the display path (the glitch class allows none) */
static uint16_t link_writes(uint16_t mark)
{
	static const char *const prefix[] = {
		"hdmirx_phy",           "board_hdmi_hpd",     "dpll_", "scaler_",
		"hdmirx_mac_video_out", "hdmirx_clkdet_init", NULL
	};
	uint16_t n = 0u;
	uint16_t i;
	uint8_t p;

	for (i = mark; i < fake_calls() && i < FAKE_LOG_MAX; i++) {
		const char *v = fake_call_at(i)->verb;

		if (strcmp(v, "scaler_faults") == 0 || strcmp(v, "scaler_watchdog_tripped") == 0)
			continue;
		for (p = 0u; prefix[p]; p++)
			if (strncmp(v, prefix[p], strlen(prefix[p])) == 0)
				n++;
	}
	return n;
}

/* the normal path from a fresh fake to RXS_LOCKED with the watch running */
static void bring_up(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };

	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
}

/* index of the first k_post of svc / ev after the mark, -1 = none */
static int first_post(uint8_t svc, uint8_t ev, uint16_t mark)
{
	uint16_t i;

	for (i = mark; i < fake_calls() && i < FAKE_LOG_MAX; i++) {
		const struct fake_call *c = fake_call_at(i);

		if (strcmp(c->verb, "k_post") == 0 && c->arg[0] == svc && c->arg[1] == ev)
			return (int)i;
	}
	return -1;
}

/*
 * spec/power/power.md P4a: video on the data lanes wakes a saving panel at the measure start,
 * before any timing is published; a measure that then fails keeps the panel on for the full card
 * and no-signal times counted from the wake (no quick power cycle)
 */
static void test_power_wake_early(void)
{
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t gone[] = { 0u };
	static const uint16_t err[] = { MEASURE_ERROR };
	const uint16_t back[] = { count_for_rate() };
	int32_t t_wake = -1;
	int32_t t_card = -1;
	int32_t t_save = -1;
	int32_t t = 0;
	int ms;
	int w;
	int m;
	uint16_t steps;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	fake_now = (uint16_t)(fake_now + T_NOSIG_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_SAVE, 0u), "test set-up: power saving");

	fake_script("measure_poll", err, 1u);
	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_script("k_tmds_take", stable, 2u);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_IRQ);
	for (steps = 0u; steps < T_MAX_EVENTS; steps++) {
		ms = pending_ms();
		w = first_post(SVC_PANEL, EV_PNL_WAKE, 0u);
		if (w >= 0 && t_wake < 0) {
			t_wake = t;
			m = fake_find("measure_start", 0u);
			EXPECT(m >= 0 && m < w,
			       "the wake comes right after the measure start (%d, %d)", m, w);
			EXPECT(fake_find("measure_watch_start", 0u) == -1,
			       "the wake before any publish");
		}
		if (t_card < 0 && first_post(SVC_OSD, EV_OSD_NOSIG, 0u) >= 0)
			t_card = t;
		if (t_save < 0 && first_post(SVC_PANEL, EV_PNL_SAVE, 0u) >= 0)
			t_save = t;
		if (ms < 0 || t_save >= 0)
			break;
		fake_forget();
		seen = 0u;
		fake_now = (uint16_t)(fake_now + ms);
		t += ms;
		svc_hdmi_run(EV_TIMER);
	}
	EXPECT(t_wake >= 0, "a failing measure still woke the panel at its start");
	EXPECT(t_card >= t_wake + T_CARD_MS, "the card %ld ms after the wake (>= %u)",
	       (long)(t_card - t_wake), T_CARD_MS);
	EXPECT(t_save >= t_wake + T_NOSIG_MS, "saving again %ld ms after the wake (>= %u)",
	       (long)(t_save - t_wake), T_NOSIG_MS);
	EXPECT(t_save <= t_wake + T_NOSIG_MS + T_WAIT_CLK_MS,
	       "saving again within its look (%ld ms)", (long)(t_save - t_wake));
}

/* the backlight as svc_panel_bl_lit() gives it (the fake's weak one says lit) */
static bool bl_lit = true;

bool svc_panel_bl_lit(void)
{
	return bl_lit;
}

/* KW: tick of the first post of svc / ev at or after @from while the timers run @span ms */
struct kw_seen {
	int32_t card;
	int32_t save;
	int32_t wake;
	int32_t kwake;
	uint16_t cards;
};

static uint16_t kw_led; /* looks of kw_run() that posted EV_RUN to the LED */

static void kw_run(struct kw_seen *k, int32_t *t, int32_t span, int32_t lit_at)
{
	int32_t end = *t + span;
	int ms;
	uint16_t steps;

	for (steps = 0u; steps < T_MAX_EVENTS && *t < end; steps++) {
		if (first_post(SVC_OSD, EV_OSD_KEYWAKE, 0u) >= 0) {
			k->cards++;
			if (k->card < 0)
				k->card = *t;
		}
		if (first_post(SVC_LED, EV_RUN, 0u) >= 0)
			kw_led++;
		if (k->save < 0 && first_post(SVC_PANEL, EV_PNL_SAVE, 0u) >= 0)
			k->save = *t;
		if (k->wake < 0 && first_post(SVC_PANEL, EV_PNL_WAKE, 0u) >= 0)
			k->wake = *t;
		if (k->kwake < 0 && first_post(SVC_PANEL, EV_PNL_KEYWAKE, 0u) >= 0)
			k->kwake = *t;
		ms = pending_ms();
		if (ms < 0)
			break;
		if (lit_at >= 0 && *t < lit_at && *t + ms > lit_at)
			ms = (int)(lit_at - *t); /* the light comes between two looks */
		fake_forget();
		seen = 0u;
		fake_now = (uint16_t)(fake_now + ms);
		*t += ms;
		bl_lit = lit_at >= 0 && *t >= lit_at;
		svc_hdmi_run(EV_TIMER);
	}
}

/*
 * spec/power/power.md P7, P8: every look of the saving asks for the display clock stop, none before
 * it; a key wake starts the clock before it asks the panel for its power-on
 */
static void test_power_clock_stop(void)
{
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };
	int wake;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	fake_forget();
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("svc_disp_sleep", 0u) == -1, "%s", "P7: no stop before the saving");
	fake_now = (uint16_t)(fake_now + T_NOSIG_MS);
	fake_forget();
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_SAVE, 0u), "%s", "test set-up: power saving");
	fake_forget();
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("svc_disp_sleep", 0u) >= 0, "%s", "P7: a look while saving asks for it");
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_KEY);
	wake = fake_find("svc_disp_wake", 0u);
	EXPECT(wake >= 0 && wake < fake_find("k_post", 0u), "%s",
	       "P8: the clock before the panel's power-on");
}

/* a loss into the power saving with the display clock stopped: the receiver sleeps (P9) */
static void rx_to_sleep(void)
{
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };
	static const uint16_t dark[] = { 1u };
	uint8_t i;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
#if HDMI2_IMAGE
	/* the turns of two connectors come between: the end alone (test_port_auto()) */
	fake_script("svc_disp_sleep", dark, 1u);
	seen = 0u;
	for (i = 0u; i < T_MAX_EVENTS / 2u && fake_find("svc_clk_sleep", 0u) < 0; i++) {
		fake_now = (uint16_t)(fake_now + pending_ms());
		fake_forget();
		seen = 0u;
		svc_hdmi_run(EV_TIMER);
	}
	EXPECT(before("chip_pwr_down", "svc_clk_sleep") && pending_ms() == T_SLEEP_MS, "%s",
	       "P9, P10: asleep, with the next look");
	return;
#endif
	fake_now = (uint16_t)(fake_now + T_NOSIG_MS);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_SAVE, 0u), "%s", "test set-up: power saving");
	for (i = 0u; i < 2u; i++) {
		fake_now = (uint16_t)(fake_now + T_WAIT_CLK_MS);
		fake_forget();
		seen = 0u;
		svc_hdmi_run(EV_TIMER);
		EXPECT(fake_find("chip_pwr_down", 0u) == -1, "%s",
		       "P9: groups on while the display clock runs");
	}
	fake_script("svc_disp_sleep", dark, 1u);
	fake_now = (uint16_t)(fake_now + T_WAIT_CLK_MS);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_TIMER);
#if SILMA_DP
	if (svc_dp_away == 0u) {
		EXPECT(fake_find("chip_pwr_down", 0u) == -1 && pending_ms() == T_WAIT_CLK_MS, "%s",
		       "P9: a source at the USB-C port keeps the groups on, the looks go on");
		return;
	}
#endif
	EXPECT(fake_find("chip_pwr_down", 0u) >= 0, "%s",
	       "P9: display clock stopped: the receiver's groups go off");
	EXPECT(before("chip_pwr_down", "svc_clk_sleep"), "%s",
	       "P10: the M2PLL stops after the groups that use it");
	EXPECT(fake_find("hdmirx_clkdet_watch", (uint16_t)fake_find("chip_pwr_down", 0u)) == -1,
	       "%s", "P9: no detector watch without the groups");
	EXPECT(pending_ms() == T_SLEEP_MS, "%s", "P9: the next look");
}

/* the newest detector watch is the one for a stable clock */
static bool det_watched_stable(void)
{
	int i = -1;
	int n = fake_find("hdmirx_clkdet_watch", 0u);

	while (n >= 0) {
		i = n;
		n = fake_find("hdmirx_clkdet_watch", (uint16_t)(n + 1));
	}
	return i >= 0 && fake_call_at((uint16_t)i)->arg[0] == CLKDET_WATCH_STABLE;
}

/* the groups are up and the look waits for a stable clock */
static void rx_to_look(void)
{
	static const uint16_t pwr[] = { 5u, STEP_DONE };
	static const uint16_t none[] = { 0u };
	uint8_t i;

	fake_script("k_tmds_take", none, 1u);
	fake_script("chip_pwr_up_step", pwr, 2u);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_TIMER);
	for (i = 0u; i < 4u && pending_ms() != T_SLEEP_LOOK_MS; i++)
		svc_hdmi_run(EV_TIMER);
	EXPECT(before("svc_clk_wake", "chip_pwr_up_step"), "%s", "P10: a look starts the M2PLL");
	EXPECT(before("chip_pwr_up_step", "hdmirx_phy_init") &&
		       before("hdmirx_phy_init", "hdmirx_mac_init") &&
		       before("hdmirx_mac_init", "hdmirx_phy_term") &&
		       before("hdmirx_phy_term", "hdmirx_clkdet_watch"),
	       "%s", "a look: groups, every receiver block, then the clock watch");
	EXPECT(fake_find("board_hdmi_hpd", 0u) == -1, "%s", "a look keeps HPD");
	EXPECT(fake_find("hdmirx_phy_lock_begin", 0u) == -1, "%s", "no lock before the clock");
	fake_forget();
	seen = 0u;
}

/*
 * spec/power/power.md P9: asleep, a look brings the groups and every receiver block up again and
 * keeps HPD. No clock, a part count, a clock without video: asleep again for the same time. The
 * source back: the look publishes and wakes. A key: awake. A group that fails: the next look
 */
static void test_power_rx_sleep(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t none[] = { 0u };
	static const uint16_t part[] = { 100u }; /* below the lowest band */
	static const uint16_t fail[] = { STEP_FAIL };
	static const uint16_t no_lane[] = { T_LANE_COUNT, 0u };
	static const uint16_t lane[] = { T_LANE_COUNT };
	const uint16_t back[] = { count_for_rate() };

#if SILMA_DP
	svc_dp_away = 0u;
	rx_to_sleep();
	svc_dp_away = 1u;
#endif
	rx_to_sleep();
	pump_max = T_SLEEP_MS;
	svc_hdmi_run(EV_IRQ);
	EXPECT(fake_find("chip_pwr_up_step", 0u) == -1, "%s", "asleep: no interrupt counts");

	rx_to_look();
	pump(EV_TIMER);
	EXPECT(fake_find("chip_pwr_down", 0u) >= 0 && timer_ms_since(0u) == T_SLEEP_MS, "%s",
	       "no clock: asleep again");
	EXPECT(!posted_to(SVC_PANEL, EV_PNL_WAKE, 0u), "%s", "no clock: no wake");

	fake_script("hdmirx_clkdet_count", part, 1u);
	rx_to_look();
	svc_hdmi_run(EV_IRQ);
	EXPECT(det_watched_stable() && fake_find("hdmirx_phy_lock_begin", 0u) == -1, "%s",
	       "a part count and no stable clock: the look waits on");
	pump(EV_TIMER);
	EXPECT(fake_find("chip_pwr_down", 0u) >= 0 && timer_ms_since(0u) == T_SLEEP_MS, "%s",
	       "a part count: asleep again, not outside the bands");

	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_script("hdmirx_mac_lane_count", none, 1u);
	rx_to_look();
	pump(EV_TIMER);
	EXPECT(fake_find("hdmirx_phy_lock_begin", 0u) == -1 &&
		       fake_find("chip_pwr_down", 0u) >= 0 && timer_ms_since(0u) == T_SLEEP_MS,
	       "%s", "a kept count, the clock lane still: no lock tried, asleep again");

	{
		static const uint16_t bad_pll[] = { 1u, 0u };

		fake_script("svc_clk_wake", bad_pll, 2u);
		fake_forget();
		seen = 0u;
		svc_hdmi_run(EV_TIMER);
		EXPECT(fake_find("chip_pwr_up_step", 0u) == -1 && pending_ms() == T_SLEEP_MS, "%s",
		       "no RUN clock: no look, the next one tries again");
	}

	fake_script("chip_pwr_up_step", fail, 1u);
	fake_forget();
	seen = 0u;
	pump(EV_TIMER);
	EXPECT(fake_find("hdmirx_phy_init", 0u) == -1 && timer_ms_since(0u) == T_SLEEP_MS, "%s",
	       "a group that fails: no receiver access, the next look tries again");

	rx_to_look();
	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_script("hdmirx_mac_lane_count", no_lane, 2u);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(fake_find("hdmirx_phy_lock_begin", 0u) >= 0 && fake_find("chip_pwr_down", 0u) >= 0 &&
		       timer_ms_since(0u) == T_SLEEP_MS,
	       "%s", "a clock without video: tried, asleep again");
	EXPECT(!posted_to(SVC_PANEL, EV_PNL_WAKE, 0u), "%s", "a clock without video: no wake");

	rx_to_look();
	fake_script("hdmirx_mac_lane_count", lane, 1u);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_WAKE, 0u) && SVC_IN_HDMI.known, "%s",
	       "the source is back: awake and published");
	EXPECT(fake_find("chip_pwr_down", 0u) == -1, "%s", "awake: the groups stay on");

	rx_to_sleep();
	rx_to_look();
	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_script("hdmirx_mac_lane_count", lane, 1u);
	pump(EV_TIMER);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_WAKE, 0u), "%s",
	       "a count in a band without the interrupt: awake too");

	rx_to_sleep();
	fake_script("k_tmds_take", none, 1u);
	fake_script("hdmirx_clkdet_count", none, 1u);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_KEY);
	EXPECT(pending_ms() == 1, "%s", "a key: the look comes at once");
	rx_to_look();
	pump(EV_TIMER);
	EXPECT(fake_find("chip_pwr_down", 0u) == -1, "%s", "awake by a key: the groups stay on");

	rx_to_sleep();
	svc_hdmi_run(EV_KEY);
	fake_script("chip_pwr_up_step", fail, 1u);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_TIMER);
	EXPECT(pending_ms() == T_SLEEP_MS && fake_find("hdmirx_clkdet_watch", 0u) >= 0 &&
		       !det_watched_stable() && fake_find("svc_clk_sleep", 0u) == -1,
	       "%s", "awake by a key, a group that fails: no watch, the RUN clock stays, a retry");
#if SILMA_DP
	rx_to_sleep();
	svc_dp_away = 0u;
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_IN_PWR);
	EXPECT(pending_ms() == 1, "%s", "a source at the USB-C port: the groups come up at once");
	EXPECT(!posted_to(SVC_PANEL, EV_PNL_WAKE, 0u), "%s", "a source alone wakes no panel");
	fake_script("chip_pwr_up_step", fail, 1u);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("svc_clk_wake", 0u) >= 0 && fake_find("svc_clk_sleep", 0u) == -1 &&
		       pending_ms() == T_SLEEP_MS,
	       "%s", "a source at the USB-C port, a group that fails: the RUN clock stays");
	rx_to_look();
	pump(EV_TIMER);
	EXPECT(fake_find("chip_pwr_down", 0u) == -1 && det_watched_stable(), "%s",
	       "a source at the USB-C port: the groups stay on");
	svc_dp_away = 1u;
	fake_now = (uint16_t)(fake_now + T_WAIT_CLK_MS);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("chip_pwr_down", 0u) >= 0, "%s", "it left: asleep again");
	svc_dp_away = 0u;
#endif
	pump_max = T_CARD_MS;
}

#if SVC_CEC_IMAGE
struct cec_svc XDATA cec_svc; /* svc_cec_sleep(): what EV_CEC asks for */

/* the wish of the other devices reaches the receiver */
static void cec_says(uint8_t sleep)
{
	fake_forget();
	seen = 0u;
	cec_svc.sleep = sleep;
	svc_hdmi_run(EV_CEC);
}
#endif

#if SVC_STANDBY_IMAGE
/* the order to go dark: a CEC Standby, in the image without CEC the POWER key */
static void order_off(void)
{
#if SVC_CEC_IMAGE
	cec_says(1u);
#else
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_POWER_KEY);
#endif
}

/* the timers run for @ms; true = the panel was asked to wake */
static bool woken_within(int32_t ms)
{
	uint16_t steps;
	int next;

	for (steps = 0u; steps < T_MAX_EVENTS && ms > 0; steps++) {
		if (posted_to(SVC_PANEL, EV_PNL_WAKE, 0u) ||
		    posted_to(SVC_PANEL, EV_PNL_KEYWAKE, 0u))
			return true;
		next = pending_ms();
		if (next < 0)
			break;
		fake_forget();
		seen = 0u;
		fake_now = (uint16_t)(fake_now + next);
		ms -= next;
		svc_hdmi_run(EV_TIMER);
	}
	return posted_to(SVC_PANEL, EV_PNL_WAKE, 0u) || posted_to(SVC_PANEL, EV_PNL_KEYWAKE, 0u);
}

/* a picture, then Standby; @dark: the panel is off and the receiver sleeps between its looks */
static void to_standby(bool dark)
{
	static const uint16_t yes[] = { 1u };
	uint8_t i;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	order_off();
	if (dark) {
		fake_script("svc_disp_sleep", yes, 1u);
		EXPECT(!woken_within(T_SLEEP_MS * 3), "%s", "test set-up: dark");
		/* to the end of a look */
		for (i = 0u; i < 100u && timer_ms_since(0u) != T_SLEEP_MS; i++)
			EXPECT(!woken_within(1), "%s", "test set-up: dark");
	}
}

/* C1, OF1: the order counts with the setting Power saving Off too */
static void test_order_no_saving(void)
{
	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	fake_power_saving = 0u;
	order_off();
	EXPECT(posted_to(SVC_PANEL, EV_PNL_SAVE, 0u) &&
		       (rxp.st & (RXPW_STANDBY | RXPW_SAVING)) == (RXPW_STANDBY | RXPW_SAVING),
	       "Power saving Off: the order counts, st %02X", rxp.st);
	EXPECT(!woken_within(T_KW_LONG_MS), "%s", "Power saving Off: it stays dark");
	fake_power_saving = 1u;
}
#endif

#if SVC_POWER_KEY && !SVC_CEC_IMAGE
/*
 * spec/power/power.md OF1-OF3: the POWER key takes the picture away and saves at once; no source
 * wakes the display, neither the one that sends on nor one that goes and comes back; a key does
 */
static void test_key_off(void)
{
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };
	const uint16_t back[] = { count_for_rate() };
	const uint8_t off = RXPW_STANDBY | RXPW_KEYOFF | RXPW_SAVING;
	unsigned int dark;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	order_off();
	EXPECT(posted_to(SVC_PANEL, EV_PNL_SAVE, 0u) && posted_to(SVC_LED, EV_LED_SAVE, 0u) &&
		       posted_to(SVC_DISP, EV_IN_LOST, 0u) && !SVC_IN_HDMI.known,
	       "%s", "OF1: the picture goes, the panel and the LED save");
	EXPECT(!posted_to(SVC_OSD, EV_OSD_NOSIG, 0u), "%s", "OF1: no card");

	for (dark = 0u; dark < 2u; dark++) {
		to_standby(dark != 0u);
		EXPECT(!woken_within(T_KW_LONG_MS), "OF2: the source sends on, no wake (dark %u)",
		       dark);
		fake_script("hdmirx_clkdet_count", gone, 1u);
		EXPECT(!woken_within(T_KW_LONG_MS), "OF2: the source gone (dark %u)", dark);
		fake_script("hdmirx_clkdet_count", back, 1u);
		EXPECT(!woken_within(T_KW_LONG_MS), "OF2: it is back, no wake (dark %u)", dark);
		EXPECT((rxp.st & off) == off, "OF2: still off by the key, st %02X", rxp.st);

		fake_forget();
		seen = 0u;
		svc_hdmi_run(EV_KEY);
		/* at any moment of a look, so its own timer may run (C5 has the look at once) */
		EXPECT(posted_to(SVC_PANEL, EV_PNL_WAKE, 0u) &&
			       !posted_to(SVC_PANEL, EV_PNL_KEYWAKE, 0u) &&
			       pending_ms() <= T_SLEEP_MS,
		       "OF3: a key wakes for the picture that is there, next step in %d ms",
		       pending_ms());
		(void)pump(EV_TIMER);
		EXPECT(SVC_IN_HDMI.known && rxp.st == 0u, "OF3: the picture is back (dark %u)",
		       dark);
	}

	/* no source, the saving asked but the panel still lit: the key makes it an off */
	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	fake_now = (uint16_t)(fake_now + T_NOSIG_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_SAVE, 0u), "%s", "test set-up: power saving");
	order_off();
	EXPECT((rxp.st & off) == off, "OF1 while saving: st %02X", rxp.st);
	EXPECT(!woken_within(T_NOSIG_MS * 3), "%s", "OF1 while saving: dark");
	fake_script("hdmirx_clkdet_count", back, 1u);
	EXPECT(!woken_within(T_KW_LONG_MS), "%s", "OF2: a source comes, no wake");

	/* awake by a key without a source (KW2): the key switches it off again */
	fake_script("hdmirx_clkdet_count", gone, 1u);
	EXPECT(!woken_within(T_SLEEP_MS * 3), "%s", "the source gone again");
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_KEY);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_WAKE, 0u) && rxp.st == RXPW_KEYED, "OF3: st %02X",
	       rxp.st);
	order_off();
	EXPECT(posted_to(SVC_PANEL, EV_PNL_SAVE, 0u) && (rxp.st & off) == off,
	       "OF1 in a key wake: st %02X", rxp.st);
}
#endif

#if SVC_CEC_IMAGE
/*
 * spec/power/power.md C1-C5: a CEC Standby takes the picture away and saves at once; the source may
 * go on sending. A source that goes and comes back, View On or a key wakes
 */
static void test_cec_standby(void)
{
	static const uint16_t gone[] = { 0u };
	const uint16_t back[] = { count_for_rate() };
	unsigned int dark;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	cec_says(1u);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_SAVE, 0u) && posted_to(SVC_LED, EV_LED_SAVE, 0u) &&
		       posted_to(SVC_DISP, EV_IN_LOST, 0u) && !SVC_IN_HDMI.known,
	       "%s", "C1: the picture goes, the panel and the LED save");
	EXPECT(!posted_to(SVC_OSD, EV_OSD_NOSIG, 0u), "%s", "C1: no card");
	EXPECT(pending_ms() == T_SLEEP_MS, "%s", "C2: the next look");
	cec_says(1u);
	EXPECT(fake_find("k_post", 0u) == -1, "%s", "a second Standby: nothing");

	for (dark = 0u; dark < 2u; dark++) {
		to_standby(dark != 0u);
		EXPECT(!woken_within(T_KW_LONG_MS), "C2: the source sends on, no wake (dark %u)",
		       dark);
		EXPECT((rxp.st & RXPW_STANDBY) != 0u, "%s", "C2: still the CEC standby");

		/* one look without the source: a mode change, not the end */
		fake_script("hdmirx_clkdet_count", gone, 1u);
		EXPECT(!woken_within(T_SLEEP_MS * 2), "%s", "C3: a short gap");
		fake_script("hdmirx_clkdet_count", back, 1u);
		EXPECT(!woken_within(T_NOSIG_MS * 3), "C3: the source again, no wake (dark %u)",
		       dark);

		fake_script("hdmirx_clkdet_count", gone, 1u);
		EXPECT(!woken_within(T_NOSIG_MS + T_SLEEP_MS * 3), "%s", "C3: the source gone");
		EXPECT((rxp.st & (RXPW_STANDBY | RXPW_SAVING)) == RXPW_SAVING, "%s",
		       "C3: the ordinary power saving");
		fake_script("hdmirx_clkdet_count", back, 1u);
		EXPECT(woken_within(T_WAIT_CLK_MS + T_SLEEP_MS * 2), "C3: it is back: awake (%u)",
		       dark);

		/* C4, C5: View On, a key */
		to_standby(dark != 0u);
		cec_says(0u);
		EXPECT(posted_to(SVC_PANEL, EV_PNL_WAKE, 0u) && pending_ms() == 1, "%s",
		       "C4: View On wakes, the look comes at once");
		(void)pump(EV_TIMER);
		EXPECT(SVC_IN_HDMI.known && rxp.st == 0u, "C4: the picture is back (dark %u)",
		       dark);
		to_standby(dark != 0u);
		fake_forget();
		seen = 0u;
		svc_hdmi_run(EV_KEY);
		EXPECT(posted_to(SVC_PANEL, EV_PNL_WAKE, 0u) &&
			       !posted_to(SVC_PANEL, EV_PNL_KEYWAKE, 0u) && pending_ms() == 1,
		       "%s", "C5: a key wakes for the picture that is there");
		(void)pump(EV_TIMER);
		EXPECT(SVC_IN_HDMI.known && rxp.st == 0u, "C5: the picture is back (dark %u)",
		       dark);
	}
}

/* C4 without a signal: the panel on for keywake, the card once lit; awake: the time runs anew */
static void test_cec_view(void)
{
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };
	struct kw_seen k = { -1, -1, -1, -1, 0u };
	int32_t t = 0;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	cec_says(0u);
	EXPECT(fake_find("k_post", 0u) == -1 && SVC_IN_HDMI.known, "%s",
	       "View On with a picture: nothing");
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	fake_now = (uint16_t)(fake_now + T_NOSIG_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_SAVE, 0u), "%s", "test set-up: power saving");
	bl_lit = false;
	cec_says(1u);
	EXPECT(fake_find("k_post", 0u) == -1 && (rxp.st & RXPW_STANDBY) == 0u, "%s",
	       "a Standby while saving: nothing");
	cec_says(0u);
	kw_run(&k, &t, T_KW_MS + T_KW_LOOK_MS, T_KW_LIT_MS);
	EXPECT(k.wake == 0 && k.kwake < 0 && k.card >= T_KW_LIT_MS && k.cards == 1u,
	       "awake at %ld, the card at %ld, once (%u)", (long)k.wake, (long)k.card, k.cards);
	EXPECT(k.save >= T_KW_MS && k.save <= T_KW_MS + T_KW_LOOK_MS, "saving again at %ld",
	       (long)k.save);
	bl_lit = true;
}
#endif

/*
 * spec/power/power.md KW1-KW7: a key in power saving wakes the panel without the boot backlight
 * hold (EV_PNL_KEYWAKE, not EV_PNL_WAKE), the card once the backlight is on (whatever the
 * setting), each key keeps it on, saving again keywake after the newest key; a key while awake
 * with a picture does nothing; a picture during a key wake ends it (the next loss saves after
 * nosignal, not keywake)
 */
static void test_power_key_wake(void)
{
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t gone[] = { 0u };
	const uint16_t back[] = { count_for_rate() };
	const uint16_t oor[] = { count_of(T_RATE_OOR_100KHZ) };
	struct kw_seen k = { -1, -1, -1, -1, 0u };
	int32_t t = 0;
	int32_t lit_at = T_KW_LIT_MS;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_KEY);
	EXPECT(fake_find("k_post", 0u) == -1 && fake_find("k_timer_start", 0u) == -1, "%s",
	       "a key with a picture: nothing");

	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	fake_now = (uint16_t)(fake_now + T_NOSIG_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_SAVE, 0u), "%s", "test set-up: power saving");
	kw_run(&k, &t, T_KW_LONG_MS, -1); /* a long saving: past the 16-bit tick */

	bl_lit = false;
	fake_forget();
	seen = 0u;
	t = 0;
	svc_hdmi_run(EV_KEY);
	k = (struct kw_seen){ -1, -1, -1, -1, 0u };
	kw_led = 0u;
	kw_run(&k, &t, T_KW_KEY2_MS, lit_at);
	EXPECT(k.kwake == 0 && k.wake < 0, "key wake: EV_PNL_KEYWAKE at once (%ld), no WAKE (%ld)",
	       (long)k.kwake, (long)k.wake);
	EXPECT(k.card >= lit_at && k.card <= lit_at + T_KW_LOOK_MS,
	       "the card %ld ms after the key, the backlight at %ld", (long)k.card, (long)lit_at);
	EXPECT(k.cards == 1u && k.save < 0, "one card (%u), no saving before the next key (%ld)",
	       k.cards, (long)k.save);
	EXPECT(kw_led == 0u, "the LED keeps the no-signal look (%u posts)", kw_led);

	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_KEY); /* KW5 at T_KW_KEY2_MS */
	EXPECT(fake_find("k_post", 0u) == -1, "%s", "a key while awake by a key posts nothing");
	k = (struct kw_seen){ -1, -1, -1, -1, 0u };
	kw_run(&k, &t, T_KW_MS + T_KW_LOOK_MS, lit_at);
	EXPECT(k.save >= T_KW_KEY2_MS + T_KW_MS && k.save <= T_KW_KEY2_MS + T_KW_MS + 1,
	       "saving again %ld ms after the second key (keywake %u)",
	       (long)(k.save - T_KW_KEY2_MS), T_KW_MS);
	EXPECT(k.cards == 0u, "no second card (%u)", k.cards);

	/* KW7: a picture during a key wake ends it */
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_KEY);
	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(fake_find("measure_watch_start", 0u) >= 0, "%s", "key wake, then a picture");
	EXPECT(first_post(SVC_PANEL, EV_PNL_WAKE, 0u) < 0, "%s", "the picture wakes nothing more");
	EXPECT(posted_to(SVC_LED, EV_RUN, 0u), "%s", "KW7: LED searching until the picture is on");
	svc_hdmi_run(EV_DISP_ARMED);
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	fake_forget();
	fake_now = (uint16_t)(fake_now + T_NOSIG_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(first_post(SVC_PANEL, EV_PNL_SAVE, 0u) >= 0, "%s",
	       "the loss after the picture saves after nosignal, not keywake");

	/* KW7: an input outside the mode list (RXS_OOR) during a key wake */
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_KEY);
	EXPECT(!posted_to(SVC_LED, EV_RUN, 0u), "%s", "the key alone: the LED stays");
	fake_script("hdmirx_clkdet_count", oor, 1u);
	fake_script("k_tmds_take", stable, 2u);
	pump_max = T_OOR_LOOK_MS;
	pump(EV_IRQ);
	pump_max = T_CARD_MS;
	EXPECT(fake_st[ST_RX_ERR] == E_RATE && posted_to(SVC_LED, EV_RUN, 0u), "%s",
	       "KW7: LED searching at an input outside the mode list");
	bl_lit = true;
}

/*
 * spec/power/power.md P2b: the setting Power saving Off: no saving however long the source is gone
 * (past the 16-bit tick), one card, no wake; the setting back On saves keywake after the last key,
 * not at once; a dark panel (a start without a source) gets its card once it is lit
 */
static void test_power_saving_off(void)
{
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };
	struct kw_seen k = { -1, -1, -1, -1, 0u };
	int32_t t = 0;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	fake_power_saving = 0u;
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	fake_now = (uint16_t)(fake_now + T_NOSIG_MS);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_TIMER);
	kw_run(&k, &t, T_KW_LONG_MS, 0);
	EXPECT(t >= T_KW_LONG_MS, "Off: the receiver looks on (%ld)", (long)t);
	EXPECT(k.save < 0 && k.wake < 0 && k.kwake < 0, "Off: saving %ld, wakes %ld / %ld",
	       (long)k.save, (long)k.wake, (long)k.kwake);
	EXPECT(k.cards == 0u, "no second card (%u)", k.cards);

	svc_hdmi_run(EV_KEY); /* the press that sets it On */
	fake_power_saving = 1u;
	k = (struct kw_seen){ -1, -1, -1, -1, 0u };
	t = 0;
	kw_run(&k, &t, T_KW_MS + T_KW_LOOK_MS, 0);
	EXPECT(k.save >= T_KW_MS && k.save <= T_KW_MS + 1, "On again: saving %ld ms after the key",
	       (long)k.save);

	/* no source since the start, the panel dark until T_KW_LIT_MS after the no-signal time */
	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	fake_power_saving = 0u;
	bl_lit = false;
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_TIMER);
	k = (struct kw_seen){ -1, -1, -1, -1, 0u };
	t = 0;
	kw_run(&k, &t, T_NOSIG_MS + 2 * T_KW_LIT_MS, T_NOSIG_MS + T_KW_LIT_MS);
	EXPECT(k.save < 0 && k.card >= T_NOSIG_MS + T_KW_LIT_MS &&
		       k.card <= T_NOSIG_MS + T_KW_LIT_MS + T_KW_LOOK_MS && k.cards == 1u,
	       "dark start: %u cards, at %ld, saving %ld", k.cards, (long)k.card, (long)k.save);
	bl_lit = true;
	fake_power_saving = 1u;
}

/* n watch looks of the service, each one after its own timer */
static void look(uint8_t n, void (*fill)(struct video_timing XDATA *t))
{
	static const uint16_t pop[] = { MEASURE_WATCH_POP };
	int ms;

	fake_measure_watch_fill = fill;
	fake_script("measure_watch_poll", pop, 1u);
	while (n--) {
		ms = pending_ms();
		fake_now = (uint16_t)(fake_now + (ms > 0 ? ms : 1));
		svc_hdmi_run(EV_TIMER);
	}
}

/*
 * design:link-watch DVI look (seq/rx_pkt_watch.tsv step 13): a shown DVI source changes to
 * HDMI with no clock loss. The look reads the HDMI flag only (no packet-watch clears); the flag up
 * parks the picture (trigger (f)) and holds it parked, and at the second look in a row the format
 * is verified again: the detection restart comes before the HDMI flag poll, the HDMI path follows.
 */
static void test_dvi_to_hdmi_no_loss(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t none[] = { HDMIRX_SIGNAL_NONE };
	static const uint16_t hdmi[] = { HDMIRX_SIGNAL_HDMI };
	static const uint16_t up[] = { 1u };
	uint16_t mark;
	uint16_t start;
	uint8_t i;
	int restart;
	int poll;

	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_mac_signal", none, 1u);
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	svc_hdmi_run(EV_DISP_ARMED);
	mark = fake_calls();
	for (i = 0u; i < 3u; i++) {
		fake_now = (uint16_t)(fake_now + PKT_WATCH_MS);
		look(1u, fill_timing);
	}
	EXPECT(fake_count("hdmirx_mac_hdmi_flag") == 3u,
	       "DVI shown: one HDMI flag read per PKT_WATCH_MS, %u reads",
	       fake_count("hdmirx_mac_hdmi_flag"));
	EXPECT(fake_find("hdmirx_mac_packet_watch", mark) == -1 &&
		       fake_find("hdmirx_mac_avi", mark) == -1,
	       "DVI look: no packet-watch clears, no AVI read");
	EXPECT(!posted(EV_IN_GLITCH, mark), "DVI look, flag low: the picture stays");
	EXPECT(!posted(EV_IN_AVMUTE, mark) && !svc_in.avmute, "DVI look: no AV mute");

	fake_script("hdmirx_mac_hdmi_flag", up, 1u);
	fake_now = (uint16_t)(fake_now + PKT_WATCH_MS);
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_GLITCH, mark), "HDMI flag up in DVI: EV_IN_GLITCH");
	start = fake_now;
	look(1u, fill_timing);
	EXPECT(!posted(EV_IN_RESUME, mark), "flag still up: no return on the held timing");
	EXPECT(!posted(EV_IN_LOST, mark), "one look with the flag up: no new verify yet");
	fake_now = (uint16_t)(start + PKT_WATCH_MS);
	mark = fake_calls();
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_LOST, mark) && !posted(EV_IN_RESUME, mark),
	       "the second look with the flag up: EV_IN_LOST, the format again");

	fake_script("hdmirx_mac_signal", hdmi, 1u);
	(void)pending_ms(); /* forget the escalation look's watch poll */
	pump(EV_TIMER);
	restart = fake_find("hdmirx_mac_detect_restart", mark);
	poll = fake_find("hdmirx_mac_signal", mark);
	EXPECT(restart >= 0 && poll > restart,
	       "re-verify: detection restart before the HDMI flag poll (%d, %d)", restart, poll);
	EXPECT(poll >= 0 && fake_call_at((uint16_t)poll)->arg[0] == 0u,
	       "re-verify: HDMI flag at once, not the final call");
	EXPECT(fake_find("hdmirx_mac_avi", mark) > poll, "re-verify: the HDMI path reads the AVI");
	EXPECT(fake_find("hdmirx_phy_lock_begin", mark) == -1, "re-verify: no PHY lock");
}

static void test_glitch(void)
{
	uint16_t mark;

	bring_up();
	mark = fake_calls();
	look(1u, fill_bad);
	EXPECT(posted(EV_IN_GLITCH, mark), "bad pop: EV_IN_GLITCH");
	look(1u, fill_bad);
	EXPECT(!posted(EV_IN_RESUME, mark), "no return on a bad pop");
	look(1u, fill_timing); /* 30 Hz: N_ok = GLITCH_NOK_SLOW_FRAMES = 1 */
	EXPECT(posted(EV_IN_RESUME, mark), "a pop on the held timing: EV_IN_RESUME");
	EXPECT(fake_find("measure_watch_start", mark) >= 0,
	       "return: the on-line measure starts again (a V sync timeout stops it)");
	EXPECT(link_writes(mark) == 0u, "glitch and return: no PHY / HPD / DPLL / scaler write");
	EXPECT(!posted(EV_IN_LOST, mark), "glitch: no loss path");
}

/*
 * the source turns its signs 13 s after the mode change, on a timing that stays: the
 * next good look has them, without a loss or a new publish
 */
static void test_src_polarity_turns(void)
{
	static const uint16_t turned[] = { VIDEO_VSYNC_POSITIVE };
	uint16_t mark;

	bring_up();
	EXPECT(svc_in.src_polarity == 0u, "the signs at the publish: %u", svc_in.src_polarity);
	mark = fake_calls();
	fake_script("hdmirx_mac_sync_signs", turned, 1u);
	look(1u, fill_timing);
	EXPECT(svc_in.src_polarity == VIDEO_VSYNC_POSITIVE, "turned signs: %u at the next look",
	       svc_in.src_polarity);
	EXPECT(!posted(EV_IN_LOST, mark) && !posted(EV_IN_TIMING, mark),
	       "turned signs: no loss, no new timing");
}

/*
 * an on-line range bit before EV_DISP_ARMED is set-up history (svc_disp's
 * tune judges it); it becomes the baseline, and only a new bit after the arm is the range trigger
 */
static void test_range_before_arm(void)
{
	static const uint16_t v[] = { MEASURE_RANGE_V };
	static const uint16_t vh[] = { MEASURE_RANGE_V | MEASURE_RANGE_H };
	uint16_t mark;

	bring_up();
	mark = fake_calls();
	fake_script("measure_range_flags", v, 1u);
	look(1u, fill_timing);
	EXPECT(fake_find("measure_range_flags", mark) >= 0,
	       "the range flags are read before the arm");
	EXPECT(!posted(EV_IN_GLITCH, mark), "range bit before EV_DISP_ARMED: no glitch");
	svc_hdmi_run(EV_DISP_ARMED);
	fake_script("measure_range_flags", v, 1u);
	look(1u, fill_timing);
	EXPECT(!posted(EV_IN_GLITCH, mark),
	       "shown, the bit seen before the arm: baseline, no glitch");
	fake_script("measure_range_flags", vh, 1u);
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_GLITCH, mark), "shown, a new range bit: EV_IN_GLITCH");
}

/* argument of the newest chip_hdmi_irq_watch() after the mark, -1 = none */
static int watch_arg(uint16_t mark)
{
	int arg = -1;
	uint16_t i;

	for (i = mark; i < fake_calls() && i < FAKE_LOG_MAX; i++) {
		const struct fake_call *c = fake_call_at(i);

		if (strcmp(c->verb, "chip_hdmi_irq_watch") == 0)
			arg = c->arg[0];
	}
	return arg;
}

/*
 * design:events E1: the INT0 on-line timing watch runs only while the picture is shown in
 * RXS_LOCKED; EV_MEAS re-arms INT0, runs the look of the poll at once (a new range bit parks the
 * picture without a timer) and arms the watch again only while the picture stays shown
 */
static void test_meas_irq(void)
{
	static const uint16_t v[] = { MEASURE_RANGE_V };
	static const uint16_t pop[] = { MEASURE_WATCH_POP };
	uint16_t mark;

	bring_up();
	mark = fake_calls();
	svc_hdmi_run(EV_MEAS);
	EXPECT(fake_find("measure_watch_poll", mark) == -1, "EV_MEAS before the arm: no look");
	EXPECT(watch_arg(mark) == 0, "EV_MEAS before the arm: the watch stays masked");
	EXPECT(fake_find("k_int0_arm", mark) >= 0, "EV_MEAS: INT0 on again");
	mark = fake_calls();
	svc_hdmi_run(EV_DISP_ARMED);
	EXPECT(watch_arg(mark) == 1, "EV_DISP_ARMED shown: the watch armed");
	mark = fake_calls();
	fake_measure_watch_fill = fill_timing;
	fake_script("measure_watch_poll", pop, 1u);
	svc_hdmi_run(EV_MEAS);
	EXPECT(fake_find("measure_watch_poll", mark) >= 0, "EV_MEAS shown: the look runs now");
	EXPECT(fake_find("k_int0_arm", mark) >= 0, "EV_MEAS shown: INT0 on again");
	EXPECT(!posted(EV_IN_GLITCH, mark), "EV_MEAS, no new trigger: the picture stays");
	EXPECT(watch_arg(mark) == 1, "EV_MEAS, still shown: the watch armed again");
	mark = fake_calls();
	fake_script("measure_range_flags", v, 1u);
	fake_script("measure_watch_poll", pop, 1u);
	svc_hdmi_run(EV_MEAS);
	EXPECT(posted(EV_IN_GLITCH, mark), "EV_MEAS, a new range bit: EV_IN_GLITCH at once");
	EXPECT(watch_arg(mark) == 0, "glitch: the watch masked");
	mark = fake_calls();
	svc_hdmi_run(EV_MEAS);
	EXPECT(fake_find("measure_watch_poll", mark) == -1, "EV_MEAS in RXS_GLITCH: no extra look");
	EXPECT(watch_arg(mark) == 0, "EV_MEAS in RXS_GLITCH: the watch stays masked");
}

/*
 * EV_DISP_ARMED in RXS_GLITCH (the display's hold retry showed the picture first) arms nothing, and
 * the return alone does not either: a scaler fault then parks no picture. The EV_DISP_ARMED that
 * svc_disp sends at the return of a shown picture (test_svc_disp.c test_glitch_in_hold()) arms it.
 */
static void test_arm_in_glitch(void)
{
	static const uint16_t fault[] = { 1u, 0u };
	uint16_t mark;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	look(1u, fill_bad);
	mark = fake_calls();
	svc_hdmi_run(EV_DISP_ARMED);
	EXPECT(watch_arg(mark) == 0, "EV_DISP_ARMED in RXS_GLITCH: the watch stays masked");
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_RESUME, mark), "a pop on the held timing: EV_IN_RESUME");
	fake_script("scaler_faults", fault, 2u);
	look(1u, fill_timing);
	EXPECT(!posted(EV_IN_GLITCH, mark), "returned, not armed: a scaler fault is no trigger");
	mark = fake_calls();
	svc_hdmi_run(EV_DISP_ARMED);
	EXPECT(watch_arg(mark) == 1, "EV_DISP_ARMED after the return: the watch armed");
	fake_script("scaler_faults", fault, 2u);
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_GLITCH, mark), "armed again: a scaler fault parks the picture");
}

/* one packet-watch look (PKT_WATCH_MS later) with the AV mute flag @mute of the source */
static void pkt_look(uint16_t mute)
{
	const uint16_t bits[] = { mute ? HDMIRX_PKT_AVMUTE : 0u }; /* XOR with HDMI, AVI, GCP */

	fake_script("hdmirx_mac_packet_watch", bits, 1u);
	fake_now = (uint16_t)(fake_now + PKT_WATCH_MS);
	look(1u, fill_timing);
}

/*
 * The source AV mute stays in svc_in.avmute over a glitch park / resume (no new EV_IN_AVMUTE
 * at the return: svc_disp shows the returning picture black from that state), ends after
 * AVMUTE_CLEAR_CHECKS clear looks, and a loss forgets it
 */
static void test_avmute_kept(void)
{
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };
	static const uint16_t none[] = { 0u };
	uint16_t mark;

	bring_up();
	fake_script("hdmirx_mac_avi", none, 1u); /* no AVI in the windows: no format trigger */
	svc_hdmi_run(EV_DISP_ARMED);
	mark = fake_calls();
	pkt_look(1u);
	EXPECT(posted(EV_IN_AVMUTE, mark) && svc_in.avmute,
	       "AV mute seen: EV_IN_AVMUTE, avmute on");
	look(1u, fill_bad);
	EXPECT(posted(EV_IN_GLITCH, mark), "bad pop: EV_IN_GLITCH");
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_RESUME, mark), "a pop on the held timing: EV_IN_RESUME");
	EXPECT(svc_in.avmute, "AV mute kept over the park / resume");
	svc_hdmi_run(EV_DISP_ARMED);
	mark = fake_calls();
	pkt_look(1u);
	EXPECT(!posted(EV_IN_AVMUTE, mark) && svc_in.avmute,
	       "still muted after the return: no event");
	pkt_look(0u);
	EXPECT(!posted(EV_IN_AVMUTE, mark), "one clear look: mute stays");
	pkt_look(0u);
	EXPECT(posted(EV_IN_AVMUTE, mark) && !svc_in.avmute,
	       "AVMUTE_CLEAR_CHECKS clear: mute ends");
	pkt_look(1u);
	EXPECT(svc_in.avmute, "AV mute again");
	mark = fake_calls();
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	EXPECT(posted(EV_IN_LOST, mark) && !svc_in.avmute, "a loss forgets the AV mute");
}

/* EV_SET_PICTURE went to the settings service since @mark */
static bool picture_told(uint16_t mark)
{
	int at;

	for (at = fake_find("k_post", mark); at >= 0; at = fake_find("k_post", (uint16_t)(at + 1)))
		if (fake_call_at((uint16_t)at)->arg[0] == SVC_SET &&
		    fake_call_at((uint16_t)at)->arg[1] == EV_SET_PICTURE)
			return true;
	return false;
}

/* one packet look with the setting HDR @on; @eotf: 0 = no packet, else HDMIRX_HDR_* + 1 */
static uint16_t hdr_look(uint16_t on, uint16_t eotf)
{
	uint16_t mark = fake_calls();

	fake_script("svc_set_get", &on, 1u);
	fake_script("hdmirx_mac_hdr", &eotf, 1u);
	pkt_look(0u);
	EXPECT(!posted(EV_IN_GLITCH, mark), "HDR: no glitch");
	return mark;
}

/* design:hdr: the transfer function follows the DRM InfoFrame, only with the setting On */
static void test_hdr(void)
{
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };
	static const uint16_t none[] = { 0u };
	static const uint8_t want[] = { SVC_HDR_NONE, SVC_HDR_PQ, SVC_HDR_HLG };
	uint16_t mark;
	uint8_t i;

	bring_up();
	fake_script("hdmirx_mac_avi", none, 1u);
	svc_hdmi_run(EV_DISP_ARMED);
	mark = hdr_look(0u, HDMIRX_HDR_PQ + 1u);
	EXPECT(fake_find("hdmirx_mac_hdr", mark) == -1 && svc_in.hdr == SVC_HDR_NONE,
	       "HDR Off: the receiver is left alone");
	for (i = 0u; i < ARRAY_SIZE(want); i++) {
		(void)hdr_look(1u, HDMIRX_HDR_PQ + 1u);
		mark = hdr_look(1u, (uint16_t)(i + 1u));
		EXPECT(svc_in.hdr == want[i], "function %u: %u", i, svc_in.hdr);
		EXPECT(picture_told(mark) == (want[i] != SVC_HDR_PQ),
		       "function %u: the picture service told", i);
	}
	/* no packet: kept for HDR_KEEP_MS */
	(void)hdr_look(1u, HDMIRX_HDR_HLG + 1u);
	for (i = 0u; i < HDR_KEEP_MS / PKT_WATCH_MS; i++)
		(void)hdr_look(1u, 0u);
	EXPECT(svc_in.hdr == SVC_HDR_HLG, "kept while the packets are missing");
	(void)hdr_look(1u, 0u);
	EXPECT(svc_in.hdr == SVC_HDR_NONE, "then SDR");
	/* the setting Off, then a loss */
	(void)hdr_look(1u, HDMIRX_HDR_PQ + 1u);
	(void)hdr_look(0u, HDMIRX_HDR_PQ + 1u);
	EXPECT(svc_in.hdr == SVC_HDR_NONE, "setting Off: SDR at the next look");
	(void)hdr_look(1u, HDMIRX_HDR_PQ + 1u);
	EXPECT(svc_in.hdr == SVC_HDR_PQ, "On again");
	fake_script("svc_set_get", none, 1u);
	mark = fake_calls();
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	EXPECT(posted(EV_IN_LOST, mark) && SVC_IN_HDMI.hdr == SVC_HDR_NONE, "a loss forgets it");
}

#if HDMIRX_VARY_IMAGE
/* one packet look with the settings of variable refresh @on; the driver gives @byte */
static int vary_look(uint16_t on, uint16_t byte)
{
	uint16_t mark = fake_calls();
	int at;

	fake_script("svc_set_get", &on, 1u);
	fake_script("hdmirx_vary_look", &byte, 1u);
	pkt_look(0u);
	EXPECT(!posted(EV_IN_GLITCH, mark), "%s", "the source's word: no glitch");
	at = fake_find("hdmirx_vary_look", mark);
	if (at < 0)
		return -1;
	EXPECT(at < fake_find("hdmirx_mac_packet_watch", mark), "%s",
	       "the look comes before the clears of the watch");
	return fake_call_at((uint16_t)at)->arg[0];
}

/* design:vrr "What the source says": only with a setting On, kept from look to look, forgotten */
static void test_vary_word(void)
{
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };
	static const uint16_t none[] = { 0u };
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };

	bring_up();
	fake_script("hdmirx_mac_avi", none, 1u);
	svc_hdmi_run(EV_DISP_ARMED);
	EXPECT(vary_look(0u, 0x0Fu) == -1, "%s", "Off: the receiver is left alone");
	EXPECT(vary_look(1u, 0x0Fu) == 0, "%s", "On: starts with nothing");
	EXPECT(vary_look(1u, 0xFBu) == 0x0F, "%s", "the last byte goes to the next look");
	EXPECT(vary_look(0u, 0u) == -1, "%s", "Off again");
	EXPECT(vary_look(1u, 0xFFu) == 0, "%s", "Off forgets it");

	fake_script("svc_set_get", none, 1u);
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	script_source(count_for_rate());
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	fake_script("hdmirx_mac_avi", none, 1u);
	svc_hdmi_run(EV_DISP_ARMED);
	EXPECT(vary_look(1u, 0u) == 0, "%s", "a loss forgets it");
}

/* the row VRR of the menu: the packets of either kind say On, "it comes" alone does not */
static void test_varies_word(void)
{
	static const uint16_t none[] = { 0u };

	bring_up();
	fake_script("hdmirx_mac_avi", none, 1u);
	svc_hdmi_run(EV_DISP_ARMED);
	EXPECT(svc_hdmi_varies() == 0u, "%s", "no word yet");
	(void)vary_look(1u, HDMIRX_VARY_SEEN | HDMIRX_VARY_AGE);
	EXPECT(svc_hdmi_varies() == 0u, "%s", "the AMD packet says: not now");
	(void)vary_look(1u, HDMIRX_VARY_SEEN | HDMIRX_VARY_ON | HDMIRX_VARY_AGE);
	EXPECT(svc_hdmi_varies() == 1u, "%s", "the AMD packet says it");
	(void)vary_look(1u, (HDMIRX_VARY_SEEN | HDMIRX_VARY_AGE) << HDMIRX_VARY_HALF);
	EXPECT(svc_hdmi_varies() == 0u, "%s", "the HDMI 2.1 packet says: not now");
	(void)vary_look(1u, (HDMIRX_VARY_SEEN | HDMIRX_VARY_ON) << HDMIRX_VARY_HALF);
	EXPECT(svc_hdmi_varies() == 1u, "%s", "the HDMI 2.1 packet says it");
	(void)vary_look(0u, 0u);
	EXPECT(svc_hdmi_varies() == 0u, "%s", "both settings Off");
}
#endif

/*
 * Trigger (f) of design:glitch by the AVI: the source changes one byte while the picture is shown.
 * Another colour format, picture aspect, range or repetition parks the picture; another VIC with
 * the same range and the bits nobody reads change nothing
 */
static void test_avi_change(void)
{
	static const struct {
		uint8_t from[HDMIRX_AVI_BYTES];
		uint8_t byte;
		uint8_t to;
		bool parks;
	} c[] = {
		{ { 0x10u, 0x28u, 0x04u, 4u, 0u }, AVI_VIC_BYTE, 19u, false },
		{ { 0x10u, 0x28u, 0x08u, 4u, 0u }, AVI_VIC_BYTE, 0u, false },  /* Q says full */
		{ { 0x10u, 0x28u, 0x00u, 4u, 0u }, AVI_VIC_BYTE, 19u, false }, /* both limited */
		{ { 0x10u, 0x28u, 0x00u, 0u, 0u }, AVI_VIC_BYTE, 1u, false },  /* both full */
		{ { 0x10u, 0x28u, 0x00u, 4u, 0u }, AVI_VIC_BYTE, 0u, true },
		{ { 0x10u, 0x28u, 0x00u, 1u, 0u }, AVI_VIC_BYTE, 4u, true },
		{ { 0x10u, 0x28u, 0x00u, 4u, 0u }, AVI_QUANT_BYTE, 0x04u, false }, /* limited */
		{ { 0x10u, 0x28u, 0x00u, 4u, 0u }, AVI_QUANT_BYTE, 0x08u, true },
		{ { 0x10u, 0x28u, 0x04u, 4u, 0u }, AVI_QUANT_BYTE, 0x08u, true },
		{ { 0x10u, 0x28u, 0x04u, 4u, 0u }, AVI_QUANT_BYTE, 0x84u, false }, /* IT content */
		{ { 0x10u, 0x28u, 0x04u, 4u, 0u }, AVI_PIC_BYTE, 0x18u, true },    /* 16:9 to 4:3 */
		{ { 0x10u, 0x28u, 0x04u, 4u, 0u }, AVI_PIC_BYTE, 0xA8u, false },   /* colorimetry */
		{ { 0x10u, 0x28u, 0x04u, 4u, 0u }, AVI_COLOUR_BYTE, 0x50u, true }, /* YCbCr 4:4:4 */
		{ { 0x50u, 0xA8u, 0x04u, 4u, 0u }, AVI_COLOUR_BYTE, 0x10u, true }, /* back to RGB */
		{ { 0x50u, 0xA8u, 0x04u, 4u, 0u }, AVI_COLOUR_BYTE, 0x30u, true }, /* to 4:2:2 */
		{ { 0x50u, 0xA8u, 0x04u, 4u, 0u }, AVI_COLOUR_BYTE, 0x70u, true }, /* to 4:2:0 */
		{ { 0x50u, 0xA8u, 0x04u, 4u, 0u }, AVI_PIC_BYTE, 0x68u, true },    /* 709 to 601 */
		{ { 0x50u, 0xA8u, 0x04u, 4u, 0u }, AVI_REPEAT_BYTE, 0x40u, true }, /* YQ full */
		{ { 0x50u, 0xA8u, 0x04u, 4u, 0u }, AVI_QUANT_BYTE, 0x08u, false }, /* Q: RGB only */
		{ { 0x10u, 0x28u, 0x04u, 4u, 0u }, AVI_COLOUR_BYTE, 0x12u, false }, /* scan */
		{ { 0x10u, 0x28u, 0x04u, 4u, 0u }, AVI_REPEAT_BYTE, 0x01u, true },
		{ { 0x10u, 0x28u, 0x04u, 4u, 0u }, AVI_REPEAT_BYTE, 0x10u, false }, /* content */
	};
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	uint16_t mark;
	uint8_t i;

	for (i = 0u; i < ARRAY_SIZE(c); i++) {
		fake_reset();
		seen = 0u;
		script_source(count_for_rate());
		memcpy(avi_src, c[i].from, sizeof(avi_src));
		fake_avi_fill = fill_avi_src;
		pump(EV_START);
		fake_script("k_tmds_take", stable, 2u);
		pump(EV_IRQ);
		svc_hdmi_run(EV_DISP_ARMED);
		mark = fake_calls();
		pkt_look(0u);
		EXPECT(fake_find("hdmirx_mac_avi", mark) >= 0 && !posted(EV_IN_GLITCH, mark),
		       "AVI case %u: the same AVI, no glitch", i);
		avi_src[c[i].byte] = c[i].to;
		mark = fake_calls();
		pkt_look(0u);
		pkt_look(0u);
		EXPECT(posted(EV_IN_GLITCH, mark) == c[i].parks,
		       "AVI case %u: byte %u %02X to %02X: parked %u, got %u", i, c[i].byte + 1u,
		       c[i].from[c[i].byte], c[i].to, c[i].parks, !c[i].parks);
	}
	fake_avi_fill = NULL;
}

/*
 * A source that sends every pixel twice (480i, 240p): the receiver takes the copies out, so the
 * measure counts the pixels of the picture and half the TMDS clock is their clock; the later looks
 * count, so the picture stays. A measure that still has the copies is published as sent, with
 * SVC_REP_KEPT; an odd or unlikely factor the same
 */
static void test_pixel_repeat(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const struct {
		uint8_t avi;   /* PR field */
		uint16_t rate; /* 100 kHz on the wire */
		uint8_t rep;   /* published */
		uint8_t div;   /* TMDS clock over the published pixel clock */
	} c[] = {
		{ 0u, T_RATE_100KHZ, 1u, 1u },
		{ 1u, T_RATE_100KHZ * 2u, 2u, 2u },
		{ 1u, T_RATE_100KHZ, 2u | SVC_REP_KEPT, 1u },
		{ 3u, T_RATE_100KHZ, 4u | SVC_REP_KEPT, 1u },
	};
	uint32_t khz, want;
	uint16_t mark;
	uint8_t i;

	for (i = 0u; i < ARRAY_SIZE(c); i++) {
		fake_reset();
		seen = 0u;
		script_source(count_of(c[i].rate));
		memset(avi_src, 0, sizeof(avi_src));
		avi_src[AVI_REPEAT_BYTE] = c[i].avi;
		fake_avi_fill = fill_avi_src;
		pump(EV_START);
		fake_script("k_tmds_take", stable, 2u);
		pump(EV_IRQ);
		EXPECT(posted(EV_IN_TIMING, 0), "repetition case %u: published", i);
		EXPECT(svc_in.pixel_rep == c[i].rep, "repetition case %u: %02X, got %02X", i,
		       c[i].rep, svc_in.pixel_rep);
		khz = svc_in.t.pixel_khz;
		want = tmds_rate_khz(count_of(c[i].rate), (uint8_t)(8u * c[i].div));
		EXPECT(khz == want, "repetition case %u: %lu kHz, got %lu", i, (unsigned long)want,
		       (unsigned long)khz);
		svc_hdmi_run(EV_DISP_ARMED);
		mark = fake_calls();
		pkt_look(0u);
		pkt_look(0u);
		EXPECT(!posted(EV_IN_GLITCH, mark), "repetition case %u: the picture stays", i);
	}
	fake_avi_fill = NULL;
}

/* the same mode with every pixel twice: what the measure has while the AVI names no repetition */
static void fill_twice(struct video_timing XDATA *t)
{
	fill_timing(t);
	t->h_total *= 2u;
	t->h_active *= 2u;
}

static void window_twice(struct video_window XDATA *w)
{
	fill_window(w);
	w->h_end = w->h_start + 2u * T_H_ACTIVE - 1u;
}

/*
 * the source names the repetition while its picture is on: the receiver takes the copies out at
 * once, the pops no longer count and the timing is measured again with the factor of now
 */
static void test_repeat_late(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	uint16_t start;

	fake_reset();
	seen = 0u;
	script_source(count_of(T_RATE_100KHZ * 2u));
	memset(avi_src, 0, sizeof(avi_src));
	fake_avi_fill = fill_avi_src;
	fake_measure_read_fill = fill_twice;
	fake_measure_active_fill = window_twice;
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(posted(EV_IN_TIMING, 0) && svc_in.pixel_rep == 1u &&
		       svc_in.t.h_total == 2u * T_H_TOTAL,
	       "%s", "no factor named: as sent");
	svc_hdmi_run(EV_DISP_ARMED);
	avi_src[AVI_REPEAT_BYTE] = 1u;
	fake_measure_active_fill = fill_window;
	look(1u, fill_timing);
	start = fake_now;
	fake_now = (uint16_t)(start + T_ESCALATE_MS);
	look(1u, fill_timing);
	fake_measure_read_fill = fill_timing;
	pump(EV_TIMER);
	pump(EV_TIMER);
	EXPECT(svc_in.pixel_rep == 2u && svc_in.t.h_total == T_H_TOTAL,
	       "the factor came: %02X, H total %u", svc_in.pixel_rep, svc_in.t.h_total);
	EXPECT(svc_in.t.pixel_khz == tmds_rate_khz(count_of(T_RATE_100KHZ * 2u), 16u),
	       "the factor came: %lu kHz", (unsigned long)svc_in.t.pixel_khz);
	fake_avi_fill = NULL;
}

/* the AVI of avi_src[] comes with the first result of the measure */
static void fill_avi_comes(struct video_timing XDATA *t)
{
	static const uint16_t one[] = { 1u };

	fill_timing(t);
	fake_avi_fill = fill_avi_src;
	fake_script("hdmirx_mac_avi", one, 1u);
}

/* a source with the HDMI flag and without an AVI InfoFrame, to the published timing */
static void no_avi_up(void (*fill)(struct video_timing XDATA *t))
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t none[] = { 0u };

	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_mac_avi", none, 1u);
	fake_avi_fill = NULL;
	fake_measure_read_fill = fill;
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
}

/*
 * design:range: an HDMI source that sends no AVI InfoFrame is RGB in full range with every pixel
 * once, whatever the source before it was, and its picture stays. An AVI that comes later: before
 * the picture is shown the format is verified again; under a shown picture one that says the same
 * changes nothing and another one parks the picture, which comes back in the new format
 */
static void test_no_avi(void)
{
	static const uint8_t ycc[HDMIRX_AVI_BYTES] = { 0x30u, 0xA8u, 0x00u, 4u, 0x01u };
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t one[] = { 1u };
	uint16_t mark;
	uint16_t start;

	/* the source before: YCbCr 4:2:2, 16:9, a repetition factor */
	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	memcpy(avi_src, ycc, sizeof(avi_src));
	fake_avi_fill = fill_avi_src;
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(svc_in.fmt != 0u && svc_in.pic_aspect != 0u, "%s", "test set-up: YCbCr first");
	EXPECT(fake_count("hdmirx_mac_avi_none") == 0u, "%s", "an AVI: by the packet");

	no_avi_up(fill_timing);
	EXPECT(posted(EV_IN_TIMING, 0) && !posted(EV_IN_LOST, 0), "%s", "no AVI: published");
	EXPECT(svc_in.fmt == 0u && svc_in.pic_aspect == 0u && svc_in.pixel_rep == 1u,
	       "no AVI: RGB in full range, got %02X, aspect %02X, repetition %02X", svc_in.fmt,
	       svc_in.pic_aspect, svc_in.pixel_rep);
	EXPECT(fake_count("hdmirx_mac_avi_none") == 1u &&
		       before("hdmirx_mac_avi_none", "hdmirx_mac_video_out"),
	       "%s", "no AVI: the receiver told before the video goes out");
	EXPECT(fake_count("hdmirx_mac_avi") > 2u, "%s", "no AVI: waited for");
	svc_hdmi_run(EV_DISP_ARMED);
	mark = fake_calls();
	pkt_look(0u);
	pkt_look(0u);
	EXPECT(!posted(EV_IN_GLITCH, mark) && !posted(EV_IN_LOST, mark), "%s",
	       "no AVI: the picture stays");

	/* an AVI that says the same, then another one */
	memset(avi_src, 0, sizeof(avi_src));
	fake_avi_fill = fill_avi_src;
	fake_script("hdmirx_mac_avi", one, 1u);
	mark = fake_calls();
	pkt_look(0u);
	pkt_look(0u);
	EXPECT(!posted(EV_IN_GLITCH, mark) && !posted(EV_IN_LOST, mark), "%s",
	       "the same by a late AVI: the picture stays");
	memcpy(avi_src, ycc, sizeof(avi_src));
	avi_src[AVI_REPEAT_BYTE] = 0u;
	mark = fake_calls();
	pkt_look(0u);
	EXPECT(posted(EV_IN_GLITCH, mark), "%s", "YCbCr by a late AVI: parked");
	start = fake_now;
	fake_now = (uint16_t)(start + T_ESCALATE_MS);
	look(1u, fill_timing);
	fake_measure_read_fill = fill_timing;
	pump(EV_TIMER);
	pump(EV_TIMER);
	EXPECT(svc_in.fmt == (SVC_FMT_YCC_709 | SVC_FMT_LIMITED | SVC_FMT_HALF),
	       "YCbCr by a late AVI: taken over, got %02X", svc_in.fmt);

	/* during the measure */
	no_avi_up(fill_avi_comes);
	EXPECT(svc_in.fmt == (SVC_FMT_YCC_709 | SVC_FMT_LIMITED | SVC_FMT_HALF),
	       "an AVI during the measure: verified again, got %02X", svc_in.fmt);
	EXPECT(!posted(EV_IN_LOST, 0), "%s", "an AVI during the measure: nothing lost");

	/* published, not shown yet: sooner than the packet watch */
	no_avi_up(fill_timing);
	memset(avi_src, 0, sizeof(avi_src));
	fake_avi_fill = fill_avi_src;
	fake_script("hdmirx_mac_avi", one, 1u);
	mark = fake_calls();
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_LOST, mark), "%s", "an AVI before the picture: verified again");
	fake_avi_fill = NULL;
}

static void test_escalate(void)
{
	uint16_t mark;
	uint16_t start;

	bring_up();
	mark = fake_calls();
	look(1u, fill_bad);
	start = fake_now; /* the log keeps FAKE_LOG_MAX calls: jump instead of 200 looks */
	/* look() adds the look period before the look */
	fake_now = (uint16_t)(start + T_ESCALATE_MS - 2u * T_PARK_LOOK_MS);
	look(1u, fill_bad);
	EXPECT(!posted(EV_IN_LOST, mark), "no escalation before GLITCH_ESCALATE_MS");
	fake_now = (uint16_t)(start + T_ESCALATE_MS - T_PARK_LOOK_MS);
	look(1u, fill_bad);
	EXPECT(posted(EV_IN_LOST, mark), "bad pops for GLITCH_ESCALATE_MS: EV_IN_LOST");
	svc_hdmi_run(EV_TIMER); /* RXS_MEASURE from its first sub-step */
	EXPECT(fake_find("measure_start", mark) >= 0, "escalation: the timing is measured again");
	EXPECT(fake_find("hdmirx_phy_lock_begin", mark) == -1, "escalation: no PHY lock");
}

/* measures and pops of the 1545-line mode, one line of jitter */
#define JITTER_N 6u
static const uint16_t jitter_v[JITTER_N] = { 1546u, 1545u, 1544u, 1545u, 1545u, 1545u };
static uint8_t jitter_i;

static void fill_jitter(struct video_timing XDATA *t)
{
	fill_timing(t);
	t->v_total = jitter_v[jitter_i % JITTER_N];
	jitter_i++;
}

/*
 * the source goes off right after a pop that ended the glitch: no pop comes any more, the receiver
 * must not stay in RXS_LOCKED, and the no-signal time counts from the first glitch
 */
static void test_no_result(void)
{
	static const uint16_t none[] = { MEASURE_WATCH_NONE };
	uint16_t start;
	uint16_t left;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	look(1u, fill_bad);
	start = fake_now;
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_RESUME, 0u), "the last pop ends the glitch");
	fake_forget();
	seen = 0u;
	fake_script("measure_watch_poll", none, 1u);
	fake_now = (uint16_t)(fake_now + MEASURE_WAIT_MS - T_LOOK_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(!posted(EV_IN_GLITCH, 0u), "no pop inside the bound of one result: nothing");
	fake_now = (uint16_t)(fake_now + T_LOOK_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted(EV_IN_GLITCH, 0u), "no pop for MEASURE_WAIT_MS: glitch");
	fake_now = (uint16_t)(fake_now + T_ESCALATE_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted(EV_IN_LOST, 0u), "still no pop: the input is lost");
	EXPECT(!posted_to(SVC_OSD, EV_OSD_NOSIG, 0u), "no card before its time");
	left = (uint16_t)(start + T_NOSIG_MS - fake_now);
	EXPECT(left < T_NOSIG_MS, "test times: the no-signal time is not over yet");
	fake_now = (uint16_t)(fake_now + left - 1u);
	svc_hdmi_run(EV_TIMER);
	EXPECT(!posted_to(SVC_PANEL, EV_PNL_SAVE, 0u), "no power saving before the time");
	EXPECT(posted_to(SVC_OSD, EV_OSD_NOSIG, 0u), "the count held: the card comes too");
	fake_now = (uint16_t)(fake_now + 1u);
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_SAVE, 0u), "power saving counts from the first glitch");
}

/* the plan's timing is the stable (exact) V total; jittered pops stay on the held timing */
static void test_jitter(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	uint16_t mark;

	fake_reset();
	seen = 0u;
	jitter_i = 0u;
	script_source(count_for_rate());
	fake_measure_read_fill = fill_jitter;
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(fake_count("measure_read") == 6u, "jitter restarts the count, got %u",
	       fake_count("measure_read"));
	EXPECT(svc_in.t.v_total == T_V_TOTAL, "published V total %u, want %u", svc_in.t.v_total,
	       T_V_TOTAL);
	mark = fake_calls();
	jitter_i = 0u;
	look(6u, fill_jitter);
	EXPECT(!posted(EV_IN_GLITCH, mark), "pops one line off: no glitch");
	EXPECT(!posted(EV_IN_LOST, mark), "pops one line off: no timing change");
}

/* the held mode, its V total one line longer */
static void fill_line_more(struct video_timing XDATA *t)
{
	fill_timing(t);
	t->v_total = T_V_TOTAL + 1u;
	t->v_period = t->v_total;
}

/*
 * the source changes its V total by one line and stays there: the held plan
 * does not fit, so a parked picture never returns on it and a shown one is measured again
 */
static void test_v_step(void)
{
	uint16_t mark;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	mark = fake_calls();
	look(POP_STEP_SHOWN - 1u, fill_line_more);
	look(1u, fill_timing); /* jitter: the vote starts again */
	look(POP_STEP_SHOWN - 1u, fill_line_more);
	EXPECT(!posted(EV_IN_LOST, mark) && !posted(EV_IN_GLITCH, mark), "%s",
	       "shown, one line off for less than the bound: the picture stays");
	look(1u, fill_line_more);
	EXPECT(posted(EV_IN_LOST, mark) && !posted(EV_IN_GLITCH, mark), "%s",
	       "shown, one line off at the bound: a timing change");
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("measure_start", mark) >= 0, "one line off: the timing is measured again");

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	mark = fake_calls();
	look(1u, fill_bad);
	look(POP_AGREE - 1u, fill_line_more);
	EXPECT(!posted(EV_IN_RESUME, mark), "parked, one line off: no return on the held plan");
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_RESUME, mark), "parked, the held V total again: back");

	svc_hdmi_run(EV_DISP_ARMED);
	mark = fake_calls();
	look(1u, fill_bad);
	look(POP_AGREE, fill_line_more);
	EXPECT(!posted(EV_IN_RESUME, mark) && posted(EV_IN_LOST, mark), "%s",
	       "parked, one line off to stay: a timing change");
}

/* an input whose results never repeat: V total alternates on every read */
static uint8_t unsettled_i;

static void fill_unsettled(struct video_timing XDATA *t)
{
	fill_timing(t);
	t->v_total = (uint16_t)(T_V_TOTAL + (unsettled_i & 1u));
	unsettled_i++;
}

#if SILMA_VRR
/*
 * design:vrr: a source with another V total in every frame. The window of the test mode (46.3 kHz
 * lines, 2.3 ms of blank) ends at 1642 lines, the policy's tier 1 blank limit at 1628
 */
#define VARY_N     5u
#define VARY_HI    1642u
#define VARY_POL   1628u
#define T_OUT_POPS 9u  /* VRR_OUT_POPS of svc/svc_vrr.c */
#define T_STEADY   90u /* VRR_STEADY_POPS */
static uint16_t vary_v[VARY_N];
static uint8_t vary_i;
static uint16_t vary_signs;

static void vary_set(uint16_t a, uint16_t b, uint16_t c, uint16_t d, uint16_t e)
{
	vary_v[0] = a;
	vary_v[1] = b;
	vary_v[2] = c;
	vary_v[3] = d;
	vary_v[4] = e;
	vary_i = 0u;
}

static void fill_vary(struct video_timing XDATA *t)
{
	fill_timing(t);
	t->v_total = vary_v[vary_i % VARY_N];
	t->v_period = t->v_total;
	vary_i++;
}

/* HDMI mode: a frame whose V total is not the one before lacks its first line in the measure */
static void fill_vary_short(struct video_timing XDATA *t)
{
	uint16_t last = vary_v[(vary_i + VARY_N - 1u) % VARY_N];

	fill_vary(t);
	if (t->v_total != last)
		t->v_active--;
}

static void window_short(struct video_window XDATA *w)
{
	fill_window(w);
	w->v_start++;
}

static uint8_t vary_hdmi; /* 1 = vary_up() with the frames of fill_vary_short() */

static void vary_up(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t on[] = { 1u };

	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("svc_set_get", on, 1u);
	fake_script("hdmirx_mac_sync_signs", &vary_signs, 1u);
	fake_measure_read_fill = fill_vary;
	if (vary_hdmi) {
		fake_measure_read_fill = fill_vary_short;
		fake_measure_active_fill = window_short;
	}
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
}

/* the capture counts from the source's own syncs, turned high-going by @h and @v */
static void vary_syncs(uint16_t signs, uint16_t h, uint16_t v)
{
	int i, d;

	vary_signs = signs;
	vary_set(1545u, 1545u, 1545u, 1545u, 1545u);
	vary_up();
	d = fake_find("hdmirx_mac_de_only", 0);
	EXPECT(d >= 0 && fake_call_at((uint16_t)d)->arg[0] == 0u, "no sync made from DE");
	i = fake_find("hdmirx_mac_sync_invert", (uint16_t)d);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == h &&
		       fake_call_at((uint16_t)i)->arg[1] == v,
	       "signs %u: turned high-going", signs);
	EXPECT(i < fake_find("measure_start", 0), "before the measure");
}

static void test_vary(void)
{
	uint16_t mark;

	vary_syncs(0u, 1u, 1u);
	vary_syncs(VIDEO_HSYNC_POSITIVE, 0u, 1u);
	vary_syncs(VIDEO_VSYNC_POSITIVE, 1u, 0u);
	vary_syncs(VIDEO_HSYNC_POSITIVE | VIDEO_VSYNC_POSITIVE, 0u, 0u);

	/* locked on a source that already varies: the shortest of the three frames */
	vary_set(1600u, 1546u, 1642u, 1580u, 1545u);
	vary_up();
	EXPECT(svc_in.known && svc_in.t.v_total == 1546u, "varying source: V total %u",
	       svc_in.t.v_total);
	EXPECT(fake_count("measure_read") == 3u, "three results are enough, got %u",
	       fake_count("measure_read"));
	EXPECT(fake_count("measure_watch_follow") == 1u, "the on-line watch leaves V alone");
	svc_hdmi_run(EV_DISP_ARMED);
	mark = fake_calls();
	look(40u, fill_vary);
	EXPECT(!posted(EV_IN_GLITCH, mark) && !posted(EV_IN_LOST, mark),
	       "V totals inside the window: no glitch, no new measure");

	/* past the window and the line of jitter: parked, back with the next good frames */
	fake_forget();
	seen = 0u;
	vary_set(VARY_HI + 2u, VARY_HI, VARY_HI, VARY_HI, VARY_HI);
	look(3u, fill_vary);
	EXPECT(posted(EV_IN_GLITCH, 0u), "a frame past the window parks the picture");
	EXPECT(posted(EV_IN_RESUME, 0u), "frames inside end it");

	/* a source caught in a long frame gets the V total the policy takes */
	vary_set(VARY_HI, VARY_HI, VARY_HI, VARY_HI, VARY_HI);
	vary_up();
	EXPECT(svc_in.t.v_total == VARY_POL, "long frame: V total %u", svc_in.t.v_total);
}

#if HDMIRX_VARY_IMAGE
#define T_MOVED_POPS 60u /* VRR_MOVED_POPS */

/* the row VRR of the menu for a source that varies its rate and says nothing about it */
static void test_varies_measured(void)
{
	vary_set(1600u, 1600u, 1600u, 1600u, 1600u);
	vary_up();
	svc_hdmi_run(EV_DISP_ARMED);
	look(10u, fill_vary);
	EXPECT(svc_hdmi_varies() == 0u, "%s", "a fixed rate");
	vary_set(1600u, 1601u, 1600u, 1599u, 1600u);
	look(10u, fill_vary);
	EXPECT(svc_hdmi_varies() == 0u, "%s", "a line of jitter is no change");
	vary_set(1600u, 1546u, 1642u, 1580u, 1545u);
	look(10u, fill_vary);
	EXPECT(svc_hdmi_varies() == 1u, "%s", "the V total moves");
	vary_set(1545u, 1545u, 1545u, 1545u, 1545u);
	look(T_MOVED_POPS - 1u, fill_vary);
	EXPECT(svc_hdmi_varies() == 1u, "%s", "still at the last pop but one");
	look(1u, fill_vary);
	EXPECT(svc_hdmi_varies() == 0u, "%s", "a fixed rate again");
	vary_set(1600u, 1546u, 1642u, 1580u, 1545u);
	look(3u, fill_vary);
	vary_set(1600u, 1600u, 1600u, 1600u, 1600u);
	vary_up();
	EXPECT(svc_hdmi_varies() == 0u, "%s", "a new lock starts anew");
}
#endif

/* the first line missing in every frame that changed: published whole, and kept */
static void test_vary_lost_line(void)
{
	uint16_t mark;

	vary_hdmi = 1u;
	vary_set(1600u, 1546u, 1546u, 1580u, 1545u);
	vary_up();
	vary_hdmi = 0u;
	EXPECT(svc_in.t.v_active == T_V_ACTIVE && svc_in.w.v_start == T_V_START,
	       "first line missing: %u lines from %u", svc_in.t.v_active, svc_in.w.v_start);
	svc_hdmi_run(EV_DISP_ARMED);
	mark = fake_calls();
	look(40u, fill_vary_short);
	EXPECT(!posted(EV_IN_GLITCH, mark) && !posted(EV_IN_LOST, mark),
	       "first line missing: no glitch");
}

static void pops_bad(uint8_t n)
{
	look(n, fill_bad);
	look(1u, fill_vary_short);
}

/* a frame cut short: all right but the V total, three lines over the picture (the board: 771) */
static void fill_cut(struct video_timing XDATA *t)
{
	fill_timing(t);
	t->v_total = T_V_ACTIVE + 3u;
	t->v_period = T_V_ACTIVE + 3u;
}

#define T_ODD_RUN_MS  250u /* ODD_RUN_MS */
#define T_ODD_LOOK_MS 20u  /* more than one look */

/*
 * such a source brings up the flags of the syncs now and then: no trigger, while a stopped measure,
 * an overflow and a long run of pops that do not count still are. A source whose frames are whole
 * keeps them all
 */
static void test_vary_loose(void)
{
	static const uint16_t sync[] = { MEASURE_RANGE_H | MEASURE_RANGE_H_PULSE };
	static const uint16_t over[] = { MEASURE_RANGE_H | MEASURE_RANGE_OVERFLOW };
	static const uint16_t fault[] = { SCALER_FAULT_INPUT_SYNC };
	static const uint16_t none[] = { 0u };
	uint16_t mark;
	uint16_t start;
	uint8_t i;

	vary_hdmi = 1u;
	vary_set(1600u, 1546u, 1546u, 1580u, 1545u);
	vary_up();
	vary_hdmi = 0u;
	EXPECT(scaler_loose == 1u, "%s", "lines were lost before the lock");
	svc_hdmi_run(EV_DISP_ARMED);
	mark = fake_calls();
	fake_script("measure_range_flags", sync, 1u);
	fake_script("scaler_faults", fault, 1u);
	look(5u, fill_vary_short);
	EXPECT(!posted(EV_IN_GLITCH, mark), "%s", "the flags of the syncs do not count");
	pops_bad(1u);
	pops_bad(1u);
	EXPECT(!posted(EV_IN_GLITCH, mark), "%s", "one bad pop alone, twice");
	look(1u, fill_cut);
	look(1u, fill_vary_short);
	look(1u, fill_cut);
	look(1u, fill_bad);
	look(1u, fill_cut);
	look(1u, fill_vary_short);
	EXPECT(!posted(EV_IN_GLITCH, mark), "%s", "a cut frame, alone and among bad pops");
	EXPECT(svc_hdmi_glitch_is_shown(), "%s", "no timing change either");
	for (i = 0u; i < 2u; i++) { /* the second run has its own time */
		fake_forget();      /* the log holds one run, not all of them */
		seen = 0u;
		start = fake_now;
		while ((uint16_t)(fake_now - start) < T_ODD_RUN_MS - T_ODD_LOOK_MS)
			look(1u, fill_bad);
		look(1u, fill_vary_short);
		EXPECT(!posted(EV_IN_GLITCH, 0u) && fake_calls() < FAKE_LOG_MAX, "a run of %u ms",
		       (uint16_t)(fake_now - start));
	}
	fake_forget();
	seen = 0u;
	start = fake_now;
	while (!posted(EV_IN_GLITCH, 0u) && (uint16_t)(fake_now - start) < 2u * T_ODD_RUN_MS)
		look(1u, fill_bad);
	EXPECT(posted(EV_IN_GLITCH, 0u), "%s", "bad pops that do not end");
	EXPECT((uint16_t)(fake_now - start) <= T_ODD_RUN_MS + 2u * T_ODD_LOOK_MS,
	       "ended after %u ms", (uint16_t)(fake_now - start));
	look(1u, fill_vary_short);
	fake_script("scaler_faults", none, 1u);
	svc_hdmi_run(EV_DISP_ARMED);
	look(1u, fill_vary_short);
	mark = fake_calls();
	fake_script("measure_range_flags", over, 1u);
	look(1u, fill_vary_short);
	EXPECT(posted(EV_IN_GLITCH, mark), "%s", "a counter of the measure ran over");

	/* whole frames: nothing is left out, until the first line is lost */
	vary_set(1600u, 1546u, 1642u, 1580u, 1545u);
	vary_up();
	EXPECT(scaler_loose == 0u, "%s", "a new lock starts anew");
	svc_hdmi_run(EV_DISP_ARMED);
	look(5u, fill_vary);
	EXPECT(scaler_loose == 0u, "%s", "whole frames");
	mark = fake_calls();
	fake_script("measure_range_flags", sync, 1u);
	look(1u, fill_vary);
	EXPECT(posted(EV_IN_GLITCH, mark), "%s", "whole frames: the flag counts");
	vary_up();
	svc_hdmi_run(EV_DISP_ARMED);
	mark = fake_calls();
	look(2u, fill_vary_short);
	EXPECT(scaler_loose == 1u, "%s", "lost while it is shown");
	EXPECT(fake_find("scaler_watchdog_loosen", mark) >= 0, "%s", "the watchdog off at once");
	mark = fake_calls();
	look(2u, fill_cut);
	EXPECT(!posted(EV_IN_LOST, mark), "%s", "another timing twice");
	look(1u, fill_cut);
	EXPECT(posted(EV_IN_LOST, mark), "%s", "another timing that stays is a change");
	vary_set(1545u, 1545u, 1545u, 1545u, 1545u);
	vary_up();
	EXPECT(scaler_loose == 0u, "%s", "a fixed rate");
}

/* steps outside the window: one refusal, no picture until the source rests */
static void test_vary_storm(void)
{
	uint16_t i;

	vary_set(1545u, 1545u, 1545u, 1545u, 1545u);
	vary_up();
	svc_hdmi_run(EV_DISP_ARMED);
	fake_forget();
	seen = 0u;
	vary_set(1545u, 1700u, 1900u, 1545u, 1800u);
	look(T_OUT_POPS * 2u, fill_vary);
	EXPECT(posted(EV_IN_LOST, 0u), "a storm ends in the refusal");
	EXPECT(!SVC_IN_HDMI.known, "no timing is published");
	fake_forget();
	seen = 0u;
	for (i = 0u; i < 4u; i++)
		look(100u, fill_vary);
	EXPECT(!posted(EV_IN_TIMING, 0u) && !posted(EV_IN_LOST, 0u), "refused once, not again");
	fake_forget();
	seen = 0u;
	vary_set(1545u, 1600u, 1640u, 1550u, 1545u);
	look(T_STEADY - 1u, fill_vary);
	EXPECT(!posted(EV_IN_LOST, 0u), "not yet at rest");
	look(2u, fill_vary);
	EXPECT(posted(EV_IN_LOST, 0u), "at rest inside the window: measured again");
	pump(EV_TIMER);
	EXPECT(posted(EV_IN_TIMING, 0u), "and shown");
}
#endif

/*
 * MEAS_SETTLE_MS (bench1/DIAG-N60.md design gap): results that never settle end in the measure
 * fail (E_MEAS, the loss path) inside the settle window plus one poll, not in RXS_MEASURE forever
 */
static void test_unsettled(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	uint16_t start;
	uint16_t i;
	bool lost = false;

	fake_reset();
	seen = 0u;
	unsettled_i = 0u;
	script_source(count_for_rate());
	fake_measure_read_fill = fill_unsettled;
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_IRQ);
	start = fake_now;
	for (i = 0u; i < (MEAS_SETTLE_MS + T_WAIT_CLK_MS) / T_LOOK_MS && !lost; i++) {
		fake_forget();
		seen = 0u;
		fake_now = (uint16_t)(fake_now + T_LOOK_MS);
		svc_hdmi_run(EV_TIMER);
		lost = fake_find("hdmirx_clkdet_init", 0u) >= 0;
	}
	EXPECT(lost, "unsettled results: the measure fail (loss path) comes");
	EXPECT((uint16_t)(fake_now - start) <= MEAS_SETTLE_MS + T_HDMI_STEPS_MS,
	       "measure fail after %u ms, want <= %u", (unsigned int)(uint16_t)(fake_now - start),
	       (unsigned int)(MEAS_SETTLE_MS + T_HDMI_STEPS_MS));
	EXPECT((uint16_t)(fake_now - start) >= MEAS_SETTLE_MS, "no fail before the settle window");
	EXPECT(posted(EV_IN_LOST, 0u), "measure fail: EV_IN_LOST");
	EXPECT(!posted(EV_IN_TIMING, 0u), "unsettled: nothing published");
}

/*
 * design:interlace (spec/video/interlace.md D3, D6, R1): the fields of an interlaced input read N
 * and N + 1 lines; with bob (POLICY_BOB) and the MAC's field latch set after every clear the
 * measure settles on the shorter field and publishes it as SVC_FIELD_MAC. Without bob the
 * alternating totals stay unsettled (test_unsettled), and what the latches say is
 * test_interlace_told(). In a POLICY_BOB 0 build the bob half of the checks runs in a bob tree
 *.
 */
static void test_interlace(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t one[] = { 1u };
	uint16_t mark;

	fake_reset();
	seen = 0u;
	unsettled_i = 0u;
	script_source(count_for_rate());
	fake_measure_read_fill = fill_unsettled;
	fake_script("hdmirx_mac_field_toggled", one, 1u);
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	if (!POLICY_BOB)
		return;
	EXPECT(posted(EV_IN_TIMING, 0u), "interlaced: nothing published");
	EXPECT(svc_in.field == (SVC_FIELD_MAC | SVC_FIELD_FLIP),
	       "interlaced: field %u, want MAC, other sense", svc_in.field);
	EXPECT(svc_in.t.v_total == T_V_TOTAL, "interlaced: V total %u, want the shorter field %u",
	       svc_in.t.v_total, T_V_TOTAL);
	EXPECT(before("hdmirx_mac_field_clear", "measure_read"), "first pop read without a clear");
	/* the looks at the V start take the measure too, with no field check of their own */
	EXPECT(fake_count("hdmirx_mac_field_clear") + fake_count("measure_active_read") >=
		       fake_count("measure_read"),
	       "a pop without its clear: %u clears, %u looks, %u pops",
	       fake_count("hdmirx_mac_field_clear"), fake_count("measure_active_read"),
	       fake_count("measure_read"));
	/* shown: the watch sees both fields (N, N + 1) and keeps the picture */
	mark = fake_calls();
	unsettled_i = 0u;
	look(6u, fill_unsettled);
	EXPECT(!posted(EV_IN_GLITCH, mark), "interlaced shown: N / N + 1 fields glitch");
	EXPECT(!posted(EV_IN_LOST, mark), "interlaced shown: N / N + 1 fields lost");
	/* an even number of fields a pop: always the longer one, no other V total */
	svc_hdmi_run(EV_DISP_ARMED);
	look(POP_STEP_SHOWN + 1u, fill_line_more);
	EXPECT(!posted(EV_IN_LOST, mark), "interlaced shown: only the longer field lost");
}

/* RX_SAME_NEEDED of svc/svc_hdmi.c: equal measures before the timing is published */
#define T_SAME_NEEDED 3u

/*
 * an image without bob: the field check of every pop goes to the reader of the published timing
 * (the OSD) and to nothing else: a latch that says so at every look = SVC_FIELD_MAC, one look that
 * does not = progressive, and neither costs a pop or an event
 */
static void test_interlace_told(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t looks[][T_SAME_NEEDED] = {
		{ 1u, 1u, 1u }, { 0u, 0u, 0u }, { 1u, 0u, 0u }, { 0u, 1u, 1u }, { 1u, 1u, 0u },
	};
	uint8_t i;

	if (POLICY_BOB)
		return;
	for (i = 0u; i < ARRAY_LEN(looks); i++) {
		fake_reset();
		seen = 0u;
		script_source(count_for_rate());
		fake_script("hdmirx_mac_field_toggled", looks[i], T_SAME_NEEDED);
		pump(EV_START);
		fake_script("k_tmds_take", stable, 2u);
		pump(EV_IRQ);
		EXPECT(posted(EV_IN_TIMING, 0u), "looks %u: nothing published", i);
		EXPECT(svc_in.field == (i == 0u ? SVC_FIELD_MAC : SVC_FIELD_NONE),
		       "looks %u: field %u", i, svc_in.field);
		EXPECT(fake_count("measure_read") == T_SAME_NEEDED, "looks %u: %u pops", i,
		       fake_count("measure_read"));
		EXPECT(before("hdmirx_mac_field_clear", "measure_read"),
		       "looks %u: first pop read without a clear", i);
	}
}

/*
 * one stray latch on a progressive input (the first pop says interlaced, the next ones not):
 * the count restarts and the input is published progressive (design:interlace)
 */
static void test_interlace_stray(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t stray[] = { 1u, 0u };

	if (!POLICY_BOB)
		return;
	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_mac_field_toggled", stray, 2u);
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(posted(EV_IN_TIMING, 0u), "stray latch: nothing published");
	EXPECT(svc_in.field == SVC_FIELD_NONE, "stray latch: field %u, want NONE", svc_in.field);
	EXPECT(fake_count("measure_read") == T_SAME_NEEDED + 1u,
	       "stray latch: %u pops, want the count restarted once (%u)",
	       fake_count("measure_read"), (unsigned int)(T_SAME_NEEDED + 1u));
}

#if POLICY_BOB
/* argument of the last measure_field_delay(), MEASURE_LATE_OFF before the first */
static uint8_t last_delay(void)
{
	uint16_t n = fake_calls();
	const struct fake_call *c;

	while (n-- != 0u) {
		c = fake_call_at(n);
		if (strcmp(c->verb, "measure_field_delay") == 0)
			return (uint8_t)c->arg[0];
	}
	return MEASURE_LATE_OFF;
}

/* the fields' V starts: @starts_apart lines apart until the V sync of the right field is late */
static uint8_t starts_apart;
static uint8_t starts_right; /* the MEASURE_LATE_* that makes them equal, 0xFF = none does */
static uint8_t starts_i;

static void fill_long(struct video_timing XDATA *t)
{
	fill_timing(t);
	if (fake_count("measure_active_read") < 2)
		t->v_total++; /* every pop two V syncs apart is of the longer field */
}

static void fill_starts(struct video_window XDATA *w)
{
	uint8_t late = last_delay();

	fill_window(w);
	starts_i ^= 1u;
	if (late == starts_right)
		return;
	if (starts_i != 0u)
		w->v_start += starts_apart;
	if (late != MEASURE_LATE_OFF && starts_i == 0u)
		w->v_start--; /* the wrong field is late: two lines apart */
}

/*
 * design:interlace (spec/video/interlace.md D5): with syncs made from DE the fields' V starts are a
 * line apart: the V sync of one field is delayed, or of the other when that was the wrong one, and
 * the published window holds the start both then have; the sense of the compensation turns with it
 */
static void test_interlace_starts(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t one[] = { 1u };
	static const struct {
		const char *name;
		uint8_t apart;
		uint8_t right;
		uint8_t delays; /* calls of measure_field_delay(), the one that clears it too */
		uint8_t last;
		uint8_t flip;
	} c[] = {
		{ "equal", 0u, 0xFFu, 1u, MEASURE_LATE_OFF, SVC_FIELD_FLIP },
		{ "one field", 1u, MEASURE_LATE_FIELD, 2u, MEASURE_LATE_FIELD, SVC_FIELD_FLIP },
		{ "other field", 1u, MEASURE_LATE_OTHER, 3u, MEASURE_LATE_OTHER, SVC_FIELD_FLIP },
		{ "no delay helps", 1u, 0xFFu, 3u, MEASURE_LATE_OTHER, 0u },
		{ "no rule", 3u, 0xFFu, 1u, MEASURE_LATE_OFF, 0u },
	};
	uint8_t i;
	int n;

	for (i = 0u; i < ARRAY_SIZE(c); i++) {
		fake_reset();
		seen = 0u;
		unsettled_i = 0u;
		starts_i = 0u;
		starts_apart = c[i].apart;
		starts_right = c[i].right;
		script_source(count_for_rate());
		fake_measure_read_fill = fill_long;
		fake_measure_active_fill = fill_starts;
		fake_script("hdmirx_mac_field_toggled", one, 1u);
		pump(EV_START);
		fake_script("k_tmds_take", stable, 2u);
		pump(EV_IRQ);
		EXPECT(posted(EV_IN_TIMING, 0u), "starts, %s: nothing published", c[i].name);
		n = fake_count("measure_field_delay");
		EXPECT(n == c[i].delays, "starts, %s: %d delays, want %u", c[i].name, n,
		       c[i].delays);
		EXPECT(last_delay() == c[i].last, "starts, %s: delay %u, want %u", c[i].name,
		       last_delay(), c[i].last);
		EXPECT(svc_in.field == (uint8_t)(SVC_FIELD_MAC | c[i].flip), "starts, %s: field %u",
		       c[i].name, svc_in.field);
		EXPECT(svc_in.t.v_total == T_V_TOTAL, "starts, %s: V total %u, want the shorter %u",
		       c[i].name, svc_in.t.v_total, T_V_TOTAL);
		if (c[i].right != 0xFFu || c[i].apart == 0u)
			EXPECT(svc_in.w.v_start == T_V_START, "starts, %s: V start %u, want %u",
			       c[i].name, svc_in.w.v_start, T_V_START);
	}
}
#else
static void test_interlace_starts(void)
{
}
#endif

static void test_timing_change(void)
{
	uint16_t mark;

	bring_up();
	mark = fake_calls();
	look(1u, fill_other);
	EXPECT(posted(EV_IN_GLITCH, mark), "one pop on another timing: parked as a glitch");
	EXPECT(!posted(EV_IN_LOST, mark), "one pop on another timing is no change yet");
	look(2u, fill_other); /* POP_AGREE = 3 agreeing pops */
	EXPECT(posted(EV_IN_LOST, mark), "three agreeing pops: EV_IN_LOST, measure again");
	svc_hdmi_run(EV_TIMER); /* RXS_MEASURE from its first sub-step */
	EXPECT(fake_find("measure_start", mark) >= 0, "timing change: measure_start again");
	EXPECT(invert_before_each_measure() >= 2,
	       "timing change: sync invert bits set again before the new measure");
	EXPECT(fake_find("hdmirx_phy_lock_begin", mark) == -1, "timing change: no PHY lock");
}

static bool watch_off_before(int i);

/*
 * the clock moved inside the tracking window: a new measure begins with a new PHY lock on the count
 * of now, the detector watch off before it; a step of 1/512 or less does not
 */
static void test_clock_moved(void)
{
	const uint16_t good = count_for_rate();
	const uint16_t near[] = { (uint16_t)(good + good / 512u) };
	const uint16_t moved[] = { (uint16_t)(good + good / 100u) };
	uint16_t mark;
	int i;

	bring_up();
	mark = fake_calls();
	fake_script("hdmirx_clkdet_count", near, 1u);
	look(3u, fill_other);
	EXPECT(posted(EV_IN_LOST, mark), "small clock step: measured again");
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("hdmirx_phy_lock_begin", mark) == -1, "small clock step: no PHY lock");

	bring_up();
	mark = fake_calls();
	fake_script("hdmirx_clkdet_count", moved, 1u);
	look(3u, fill_other);
	EXPECT(posted(EV_IN_LOST, mark), "clock moved: measured again");
	svc_hdmi_run(EV_TIMER);
	i = fake_find("hdmirx_phy_lock_begin", mark);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[1] == moved[0],
	       "clock moved: a new PHY lock on the count of now");
	EXPECT(i >= 0 && watch_off_before(i), "clock moved: watch NONE before the lock");
}

static void test_rate_change(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	const uint16_t other[] = { count_of(T_RATE2_100KHZ) };
	uint16_t mark;
	int i;

	bring_up();
	mark = fake_calls();
	fake_script("hdmirx_clkdet_count", other, 1u);
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_LOST, mark), "count out of the window: loss path");
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(fake_count("hdmirx_phy_lock_begin") == 2u, "rate change: one band row (lock begin)");
	i = fake_find("hdmirx_phy_lock_begin", mark);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == tmds_band(T_RATE2_100KHZ),
	       "rate change: the band of the new rate");
}

/* a rate change onto the analog-CDR path: one lock begin (the whole row once) on that row */
static void test_rate_change_analog(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	const uint16_t other[] = { count_of(T_RATE3_100KHZ) };
	uint16_t mark;
	int i;

	bring_up();
	mark = fake_calls();
	fake_script("hdmirx_clkdet_count", other, 1u);
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_LOST, mark), "analog: count out of the window: loss path");
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(fake_count("hdmirx_phy_lock_begin") == 2u,
	       "analog: the whole row once (lock begin)");
	i = fake_find("hdmirx_phy_lock_begin", mark);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == tmds_band(T_RATE3_100KHZ),
	       "analog: the row of the new rate");
	EXPECT(tmds_band(T_RATE3_100KHZ) >= RXPHY_ROW_ANALOG_FIRST &&
		       tmds_band(T_RATE3_100KHZ) < CHIP_TMDS_BANDS,
	       "analog: the row is on the analog-CDR path");
}

/* index of the last kept call of a verb before an index, -1 when there is none */
static int last_before(const char *verb, int end)
{
	int i, found = -1;

	for (i = 0; i < end; i++) {
		i = fake_find(verb, (uint16_t)i);
		if (i < 0 || i >= end)
			break;
		found = i;
	}
	return found;
}

/* rx_watch_off() just before the lock begin at index @i: watch NONE, then a taken IRQ bit dropped
 */
static bool watch_off_before(int i)
{
	int w = last_before("hdmirx_clkdet_watch", i);
	const struct fake_call *t = fake_call_at((uint16_t)(w + 1));

	/* the take right after the watch: a later poll-path take does not count */
	return w >= 0 && fake_call_at((uint16_t)w)->arg[0] == CLKDET_WATCH_NONE && t &&
	       strcmp(t->verb, "k_tmds_take") == 0;
}

/* one link-quality window of looks, each one a proxy sample; @flags: the CED flag reads */
static void lq_window_of(const uint16_t *flags, uint8_t n)
{
	uint8_t i;

	fake_script("hdmirx_mac_ced_flags", flags, n);
	for (i = 0u; i < LQ_WINDOW_MS / LQ_POLL_MS; i++) {
		fake_now = (uint16_t)(fake_now + LQ_POLL_MS);
		look(1u, fill_timing);
	}
}

/* proxy BAD in two windows after INIT: level 2 = park, PHY of the same band, EV_IN_SHOW */
static void test_level2(void)
{
	static const uint16_t clean[] = { 0u };
	static const uint16_t bad[T_BAD_READS] = {
		HDMIRX_CED_FLAG_CH0, 0u, HDMIRX_CED_FLAG_CH0, 0u, HDMIRX_CED_FLAG_CH0, 0u, 0u
	};
	int i;
	uint8_t w;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	EXPECT(fake_count("hdmirx_mac_ced_start") == 1u, "ACTIVE entry: CED counting set up once");
	for (w = 0u; w + LQ_BAD_WINDOWS < LQ_INIT_S; w++)
		lq_window_of(clean, 1u);
	fake_forget();
	seen = 0u;
	lq_window_of(bad, T_BAD_READS);
	EXPECT(!posted(EV_IN_QUIET, 0u), "one bad window: no level 2");
	lq_window_of(bad, T_BAD_READS);
	EXPECT(posted(EV_IN_QUIET, 0u), "two bad proxy windows after INIT: EV_IN_QUIET");
	i = fake_find("hdmirx_phy_lock_begin", 0u);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == tmds_band(T_RATE_100KHZ),
	       "level 2: the PHY of the same band again");
	/* review 2026-12-13 defect 1: no armed unstable watch while procedure F counts the VCO */
	EXPECT(i >= 0 && watch_off_before(i), "level 2: watch NONE and the IRQ bit dropped first");
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[1] == count_for_rate(),
	       "level 2: procedure F gets the stable detector count");
	(void)pending_ms(); /* the last look is seen: pump() runs to the next watch look */
	pump(EV_TIMER);
	/* design:cdr-learning, design:readapt-timing: the lock after a level 2 searches the grid */
	EXPECT(fake_count("hdmirx_phy_retrig_cell") != 0u, "level 2: CDR learning search, %u cells",
	       fake_count("hdmirx_phy_retrig_cell"));
	EXPECT(posted(EV_IN_SHOW, 0u), "level 2 on the same timing: EV_IN_SHOW");
	EXPECT(!posted(EV_IN_TIMING, 0u) && !posted(EV_IN_LOST, 0u),
	       "level 2: no new plan, no loss");
}

/* lane counts of one lane check: clock lane, then the three data lanes */
#define T_LANE_BAD    (T_LANE_COUNT / 2u) /* far outside tmds_lane_ok() */
#define T_CHECK_READS 4u
#define T_BAD_ALWAYS  0xFFu /* script_analog(): every lane check bad */

static uint8_t bad_checks; /* lane checks left with the data lanes off the clock (0xFF: all) */
static bool check_bad;     /* the data lanes of this lane check are off the clock */

/* the clock lane is read first in a lane check (rx_verify_lanes()) */
static uint16_t lane_fill(uint8_t lane)
{
	if (lane == HDMIRX_LANE_CLOCK) {
		check_bad = bad_checks != 0u;
		if (bad_checks != 0u && bad_checks != T_BAD_ALWAYS)
			bad_checks--;
		return T_LANE_COUNT;
	}
	return check_bad ? T_LANE_BAD : T_LANE_COUNT;
}

/* the source on the analog-CDR path; @bad lane checks with the data lanes off the clock */
static void script_analog(uint8_t bad)
{
	static const uint16_t one[] = { 1u };
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };

	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_phy_on_analog", one, 1u);
	bad_checks = bad;
	fake_lane_count_fill = lane_fill;
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
}

/*
 * analog-CDR lane miss (f7d5893): RX_CDR_RECHECKS re-checks, then a relock of the row (procedure
 * F again) with the detector watch off and a taken IRQ bit dropped (review 2026-12-13, defect 2)
 */
static void test_cdr_relock(void)
{
	int i;

	script_analog(T_CDR_RECHECKS + 1u);
	EXPECT(fake_count("hdmirx_phy_lock_begin") == 2u, "analog lane miss: one relock, %u locks",
	       fake_count("hdmirx_phy_lock_begin"));
	EXPECT(fake_count("hdmirx_mac_lane_count") == (T_CDR_RECHECKS + 2u) * T_CHECK_READS,
	       "analog lane miss: re-checks before the relock, then one clean check");
	i = fake_find("hdmirx_phy_lock_begin",
		      (uint16_t)(fake_find("hdmirx_phy_lock_begin", 0) + 1));
	EXPECT(i >= 0 && watch_off_before(i), "relock: watch NONE and the IRQ bit dropped first");
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[1] == count_for_rate(),
	       "relock: procedure F gets the stable detector count");
	i = fake_find("hdmirx_mac_video_out", 0);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == 1u, "relock: video out on");
}

/* kept calls of a verb before an index */
static uint16_t count_before(const char *verb, int end)
{
	uint16_t n = 0u;
	int i = -1;

	while ((i = fake_find(verb, (uint16_t)(i + 1))) >= 0 && i < end)
		n++;
	return n;
}

/* lanes off the clock on every check: all re-checks and relocks, then the design:cdr-learning loss
 */
static void test_cdr_relock_bound(void)
{
	int loss;

	script_analog(T_BAD_ALWAYS);
	loss = fake_find("hdmirx_mac_video_out", 0); /* rx_lost(): video out off */
	EXPECT(loss >= 0 && fake_call_at((uint16_t)loss)->arg[0] == 0u,
	       "analog lane miss: lost in the end");
	EXPECT(count_before("hdmirx_phy_lock_begin", loss) == 1u + T_CDR_RELOCKS,
	       "analog lane miss: %u relocks before the loss, got %u locks", T_CDR_RELOCKS,
	       count_before("hdmirx_phy_lock_begin", loss));
	EXPECT(count_before("hdmirx_mac_lane_count", loss) ==
		       (1u + T_CDR_RECHECKS + T_CDR_RELOCKS) * T_CHECK_READS,
	       "analog lane miss: lane checks within the bound, got %u",
	       count_before("hdmirx_mac_lane_count", loss));
}

/* QUAL test gaps (M1b close review logic.md gap 4, qual/RESULT.md): RXS_OOR and the stale count */
#define T_COUNT_WAIT_MS   20u   /* RX_COUNT_WAIT_MS of svc/svc_hdmi.c */
#define T_AVI_YCBCR420    0x60u /* AVI data byte 1: YCbCr 4:2:0, refused */
#define T_STALE_STEPS_MAX 40u   /* timer steps the stale-count test allows */
#define T_RA_WAIT_MS      3u    /* a scripted level-1 step wait */

/* argument 0 of the newest call of a verb after the mark, -1 when there is none */
static int last_arg0(const char *verb, uint16_t mark)
{
	int i = fake_find(verb, mark), last = -1;

	while (i >= 0) {
		last = fake_call_at((uint16_t)i)->arg[0];
		i = fake_find(verb, (uint16_t)(i + 1));
	}
	return last;
}

/* a source at 350 MHz up to the stable interrupt: RXS_PHY finds no band row, RXS_OOR */
static uint16_t oor_source(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	uint16_t count = count_of(T_RATE_OOR_100KHZ);

	fake_reset();
	seen = 0u;
	script_source(count);
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump_max = T_OOR_LOOK_MS; /* RXS_OOR looks again and again */
	pump(EV_IRQ);
	pump_max = T_CARD_MS;
	return count;
}

/*
 * rx_oor(E_RATE) (gap 4): a rate outside every band row stays out of M1b: video off, EV_IN_LOST,
 * the tracking window of the count and an unstable watch, a slow look; the detector is not
 * restarted. A count inside the window is a false alarm; a count outside it is the loss, and the
 * next stable clock in a band row locks.
 */
static void test_oor_rate(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	uint16_t count = oor_source();
	const uint16_t back[] = { count_for_rate() };
	uint16_t mark;
	int i;

	EXPECT(count != 0u && tmds_band(T_RATE_OOR_100KHZ) == TMDS_BAND_NONE,
	       "OOR: %u x 100 kHz has a count and no band row", T_RATE_OOR_100KHZ);
	EXPECT(fake_st[ST_RX_ERR] == E_RATE, "OOR: state trail E_RATE, got %u", fake_st[ST_RX_ERR]);
	EXPECT(fake_find("hdmirx_phy_lock_begin", 0) == -1, "OOR: no PHY lock");
	EXPECT(posted(EV_IN_LOST, 0u), "OOR: EV_IN_LOST to the display");
	EXPECT(last_arg0("hdmirx_mac_video_out", 0u) == 0, "OOR: video out off");
	i = fake_find("hdmirx_clkdet_window", 0);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == tmds_window_lo(count) &&
		       fake_call_at((uint16_t)i)->arg[1] == tmds_window_hi(count),
	       "OOR: the tracking window of the count");
	EXPECT(last_arg0("hdmirx_clkdet_watch", 0u) == CLKDET_WATCH_UNSTABLE,
	       "OOR: unstable watch");
	EXPECT(fake_count("hdmirx_clkdet_init") == 1u, "OOR: the detector is not restarted");
	EXPECT(timer_ms_since(0u) == T_OOR_LOOK_MS, "OOR: a look every %d ms, got %d",
	       T_OOR_LOOK_MS, timer_ms_since(0u));
	svc_in.known = false; /* the fake kernel keeps it from the test before */
	EXPECT(svc_hdmi_ddcci_state() == (MCCS_TIMING_OUT_OF_RANGE | MCCS_TIMING_UNSTABLE),
	       "OOR: out of range, no timing: %02X", svc_hdmi_ddcci_state());

	/* the look of a source that is there changes nothing but asks for the card */
	mark = fake_calls();
	fake_now = (uint16_t)(fake_now + T_OOR_LOOK_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("hdmirx_clkdet_init", mark) == -1 && timer_ms_since(mark) == T_OOR_LOOK_MS,
	       "%s", "OOR: the source is there: stays, next look");

	mark = fake_calls();
	fake_script("k_tmds_take", unstable, 2u);
	svc_hdmi_run(EV_IRQ);
	EXPECT(fake_find("hdmirx_mac_video_out", mark) == -1 &&
		       last_arg0("hdmirx_clkdet_watch", mark) == CLKDET_WATCH_UNSTABLE,
	       "OOR: count still in its window: false alarm, unstable watch again");

	mark = fake_calls();
	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	svc_hdmi_run(EV_IRQ);
	EXPECT(fake_find("hdmirx_clkdet_init", mark) >= 0, "OOR left: detector restarted");
	EXPECT(last_arg0("hdmirx_clkdet_watch", mark) == CLKDET_WATCH_STABLE,
	       "OOR left: watch for a stable clock");
	EXPECT(fake_st[ST_RX_ERR] == E_OK, "OOR left: state trail E_OK, got %u",
	       fake_st[ST_RX_ERR]);
	EXPECT(svc_hdmi_ddcci_state() == MCCS_TIMING_UNSTABLE,
	       "OOR left: no timing, not out of range: %02X", svc_hdmi_ddcci_state());
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	i = fake_find("hdmirx_phy_lock_begin", mark);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == tmds_band(T_RATE_100KHZ),
	       "OOR left: the band of the new rate locks");
}

static unsigned int t_cards; /* refused cards asked for in relocks() */

/*
 * a steady clock whose lock gives no picture: every way out of it sets the PHY up again. @looks
 * service timers without a change of the source. Return: PHY locks begun in them
 */
static unsigned int relocks(uint16_t looks)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE };
	unsigned int n = 0u;
	int ms;

	while (looks-- != 0u) {
		ms = pending_ms();
		fake_forget();
		seen = 0u;
		fake_script("k_tmds_take", stable, 1u);
		if (ms >= T_CARD_MS) { /* the clock wait: the detector finds the clock again */
			svc_hdmi_run(EV_IRQ);
		} else {
			fake_now = (uint16_t)(fake_now + (ms > 0 ? ms : 1));
			svc_hdmi_run(EV_TIMER);
		}
		n += fake_count("hdmirx_phy_lock_begin");
		t_cards += posted_to(SVC_OSD, EV_OSD_UNSUPP, 0u) ? 1u : 0u;
	}
	return n;
}

/*
 * data without syncs is refused (E_FMT); the clock stays, the syncs come later: the format is
 * verified again and the picture comes without a change of the clock
 */
static void test_late_syncs(void)
{
	static const uint16_t none[] = { HDMIRX_SEEN_DATA };
	static const uint16_t both[] = { HDMIRX_SEEN_DATA | HDMIRX_SEEN_SYNCS };
	int keep = pump_max;
	uint16_t mark;
	uint16_t n;

	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_mac_sync_seen", none, 1u);
	svc_hdmi_run(EV_START);
	t_cards = 0u;
	bl_lit = true;
	for (n = 0u; n < 1000u && t_cards == 0u; n++)
		(void)relocks(1u); /* the locks before the refusal, then its card */
	pump_max = T_OOR_LOOK_MS;
	EXPECT(fake_st[ST_RX_ERR] == E_FMT && !posted(EV_IN_TIMING, 0), "no syncs: refused, %02X",
	       fake_st[ST_RX_ERR]);
	mark = fake_calls();
	for (n = 0u; n < 3u; n++) {
		fake_now = (uint16_t)(fake_now + T_OOR_LOOK_MS);
		svc_hdmi_run(EV_TIMER);
	}
	EXPECT(!posted(EV_IN_TIMING, mark), "%s", "still none: stays");
	fake_script("hdmirx_mac_sync_seen", both, 1u);
	pump(EV_TIMER);
	EXPECT(posted(EV_IN_TIMING, mark), "%s", "the syncs came: a picture on the same clock");
	pump_max = keep;
}

static void test_no_picture(void)
{
	static const uint16_t nothing[] = { 0u };
	static const uint16_t data[] = { HDMIRX_SEEN_DATA };
	static const uint16_t both[] = { HDMIRX_SEEN_DATA | HDMIRX_SEEN_SYNCS };
	static const uint16_t busy[] = { MEASURE_BUSY };
	unsigned int n;

	bl_lit = true;
	/* no video data on the lanes */
	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_mac_sync_seen", nothing, 1u);
	svc_hdmi_run(EV_START);
	n = relocks(1000u);
	EXPECT(n >= 3u, "no video data: %u PHY locks", n);

	/* data and syncs, but no frame is ever measured */
	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("measure_poll", busy, 1u);
	svc_hdmi_run(EV_START);
	n = relocks(3000u);
	EXPECT(n >= 3u, "no measure: %u PHY locks", n);

	/* data without syncs: as many locks as RX_SYNC_LOCKS, then the refusal and its card */
	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_mac_sync_seen", data, 1u);
	svc_hdmi_run(EV_START);
	t_cards = 0u;
	n = relocks(1000u);
	EXPECT(n == T_SYNC_LOCKS && fake_st[ST_RX_ERR] == E_FMT, "no syncs: %u PHY locks, error %u",
	       n, fake_st[ST_RX_ERR]);
	EXPECT(t_cards == 1u, "no syncs: %u cards", t_cards);

	/* a source with syncs begins the row again; the second lock of the next one is good */
	bring_up();
	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_mac_sync_seen", data, 1u);
	svc_hdmi_run(EV_START);
	t_cards = 0u;
	for (n = 0u; n < 1000u && relocks(1u) == 0u; n++)
		;
	for (n = 0u; n < 1000u && relocks(1u) == 0u; n++)
		;
	fake_script("hdmirx_mac_sync_seen", both, 1u);
	for (n = 0u; n < 1000u && !posted(EV_IN_TIMING, 0); n++)
		(void)relocks(1u);
	EXPECT(posted(EV_IN_TIMING, 0) && t_cards == 0u, "%s",
	       "no syncs at the first lock only: a picture, no card");
}

/* one look of RXS_OOR; the state is kept */
static uint16_t oor_look(void)
{
	uint16_t mark = fake_calls();

	fake_now = (uint16_t)(fake_now + T_OOR_LOOK_MS);
	svc_hdmi_run(EV_TIMER);
	return mark;
}

/*
 * power.md P4b, design:refusal-card: RXS_OOR shows the refused card once the backlight is on, one
 * time; the panel stays on while the source is there, a source that went with its count left in the
 * detector is a loss: the No signal card, then the saving, and the same input
 * wakes the panel again
 */
static void test_oor_card(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t once[] = { 0u, T_LANE_COUNT };
	static const uint16_t dead[] = { 0u };
	static const uint16_t live[] = { T_LANE_COUNT };
	uint16_t mark;
	uint8_t n;

	(void)oor_source();
	svc_disp_run(EV_START);
	bl_lit = false;
	mark = oor_look();
	EXPECT(!posted_to(SVC_OSD, EV_OSD_UNSUPP, mark), "%s", "OOR in the dark: no card yet");
	bl_lit = true;
	mark = oor_look();
	EXPECT(posted_to(SVC_OSD, EV_OSD_UNSUPP, mark), "%s", "OOR, lit: the refused card");
	EXPECT(svc_disp_refusal()->unit == POLICY_UNIT_NONE &&
		       svc_disp_refusal()->reason == POLICY_REASON_BAND,
	       "%s", "OOR: no range on the card");
	fake_forget();
	seen = 0u;
	for (n = 0u; n < 2u * (PWR_NOSIGNAL_MS / T_OOR_LOOK_MS); n++) {
		(void)oor_look();
		EXPECT(!posted_to(SVC_OSD, EV_OSD_UNSUPP, 0u) &&
			       !posted_to(SVC_PANEL, EV_PNL_SAVE, 0u),
		       "%s", "OOR: one card, the panel stays on");
		fake_forget();
	}
	fake_script("hdmirx_mac_lane_count", once, 2u);
	mark = oor_look();
	EXPECT(fake_find("hdmirx_clkdet_init", mark) == -1, "%s", "OOR: one count of 0 is no loss");
	fake_script("hdmirx_mac_lane_count", dead, 1u);
	mark = oor_look();
	EXPECT(fake_find("hdmirx_clkdet_init", mark) >= 0, "%s", "OOR, the clock gone: a loss");
	mark = fake_calls();
	pump_max = PWR_NOSIGNAL_MS + 1;
	fake_now = (uint16_t)(fake_now + T_CARD_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted_to(SVC_OSD, EV_OSD_NOSIG, mark) && !posted_to(SVC_PANEL, EV_PNL_SAVE, mark),
	       "%s", "then the No signal card, the full time after the input");
	fake_now = (uint16_t)(fake_now + PWR_NOSIGNAL_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_SAVE, mark), "%s", "then the power saving");

	bl_lit = false;
	fake_script("hdmirx_mac_lane_count", live, 1u);
	mark = fake_calls();
	fake_script("k_tmds_take", stable, 2u);
	pump_max = T_OOR_LOOK_MS;
	pump(EV_IRQ);
	pump_max = T_CARD_MS;
	EXPECT(posted_to(SVC_PANEL, EV_PNL_WAKE, mark) && posted_to(SVC_LED, EV_RUN, mark), "%s",
	       "OOR while saving: the panel wakes, LED searching (P4b)");
	bl_lit = true;
	mark = oor_look();
	EXPECT(posted_to(SVC_OSD, EV_OSD_UNSUPP, mark), "%s", "and the card comes with the light");
}

/* the AVI of a source in YCbCr 4:2:0 (CTA-861 data byte 1, bits 6:5) */
static void fill_ycc420(uint8_t XDATA *pb5)
{
	pb5[AVI_COLOUR_BYTE] = T_AVI_YCBCR420;
}

/* RXS_OOR by a format: the panel lit, the card shown; returns the mark of the source's change */
static uint16_t format_oor(uint8_t err)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t up[] = { 1u };
	uint16_t mark;

	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	fake_script("hdmirx_mac_hdmi_flag", up, 1u);
	pump_max = T_OOR_LOOK_MS;
	pump(EV_IRQ);
	EXPECT(fake_st[ST_RX_ERR] == err, "format OOR: state trail %u, got %u", err,
	       fake_st[ST_RX_ERR]);
	(void)oor_look();
	mark = oor_look();
	EXPECT(fake_find("hdmirx_mac_detect_restart", mark) == -1 &&
		       timer_ms_since(mark) == T_OOR_LOOK_MS,
	       "%s", "format OOR: the same format stays refused, next look");
	return fake_calls();
}

/* the next look verifies the format again on the locked link, and the timing is published */
static void format_taken(uint16_t mark, const char *what)
{
	fake_now = (uint16_t)(fake_now + T_OOR_LOOK_MS);
	pump_max = T_CARD_MS;
	pump(EV_TIMER);
	EXPECT(fake_find("hdmirx_mac_detect_restart", mark) >= 0, "%s: verified again", what);
	EXPECT(fake_find("hdmirx_phy_lock_begin", mark) == -1 &&
		       fake_find("hdmirx_clkdet_init", mark) == -1,
	       "%s: the link stays locked", what);
	EXPECT(last_arg0("hdmirx_mac_video_out", mark) == 1, "%s: video out on", what);
	EXPECT(posted(EV_IN_TIMING, mark), "%s: the timing is published", what);
}

/*
 * power.md P4b: a source refused for its pixel format or colour depth changes to RGB 8 bit, or to
 * DVI, on the same clock: no clock event comes, the look of RXS_OOR finds it
 */
static void test_oor_format(void)
{
	static const uint16_t bpc8[] = { HDMIRX_BPC_8 };
	static const uint16_t bpc_no[] = { T_BPC_REFUSED };
	static const uint16_t dvi[] = { HDMIRX_SIGNAL_DVI };
	static const uint16_t down[] = { 0u };
	uint16_t mark;

	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_avi_fill = fill_ycc420;
	(void)format_oor(E_FMT_CS);
	/* RGB, but in deep colour: still refused */
	fake_avi_fill = NULL;
	fake_script("hdmirx_mac_colour_depth", bpc_no, 1u);
	mark = oor_look();
	EXPECT(fake_find("hdmirx_mac_detect_restart", mark) == -1, "%s",
	       "RGB in deep colour: refused");
	fake_script("hdmirx_mac_colour_depth", bpc8, 1u);
	format_taken(fake_calls(), "YCbCr to RGB");

	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_mac_colour_depth", bpc_no, 1u);
	mark = format_oor(E_FMT_DEPTH);
	fake_script("hdmirx_mac_colour_depth", bpc8, 1u);
	format_taken(mark, "deep colour to 8 bit");

	/* no AVI InfoFrame (design:range): the depth has a packet of its own */
	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_mac_avi", down, 1u);
	fake_script("hdmirx_mac_colour_depth", bpc_no, 1u);
	mark = format_oor(E_FMT_DEPTH);
	fake_script("hdmirx_mac_colour_depth", bpc8, 1u);
	format_taken(mark, "deep colour to 8 bit without an AVI");

	/* DVI sends no AVI: the packet memory keeps the old one */
	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_avi_fill = fill_ycc420;
	mark = format_oor(E_FMT_CS);
	fake_script("hdmirx_mac_hdmi_flag", down, 1u);
	fake_script("hdmirx_mac_signal", dvi, 1u);
	format_taken(mark, "YCbCr to DVI");
	fake_avi_fill = NULL;

	/* a rate without a band row has no format to look at */
	(void)oor_source();
	mark = oor_look();
	EXPECT(fake_find("hdmirx_mac_avi", mark) == -1, "%s", "rate OOR: no AVI read");
}

/*
 * rx_phy_begin() E_RX_STALE (gap 4): a stable interrupt but no count ready within
 * RX_COUNT_WAIT_MS is a loss (detector restart, stable watch), never a lock
 */
static void test_rx_stale(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t none[] = { 0u };
	uint16_t t0, mark, loss_ms = 0u;
	uint8_t n;

	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_clkdet_count", none, 1u);
	pump(EV_START);
	mark = fake_calls();
	fake_script("k_tmds_take", stable, 2u);
	svc_hdmi_run(EV_IRQ);
	t0 = fake_now;
	for (n = 0u; n < T_STALE_STEPS_MAX && fake_find("hdmirx_clkdet_init", mark) < 0; n++) {
		fake_now = (uint16_t)(fake_now + 1u);
		svc_hdmi_run(EV_TIMER);
		loss_ms = (uint16_t)(fake_now - t0);
	}
	EXPECT(fake_find("hdmirx_clkdet_init", mark) >= 0, "stale count: loss path");
	EXPECT(loss_ms == T_COUNT_WAIT_MS, "stale count: loss at %u ms, got %u", T_COUNT_WAIT_MS,
	       loss_ms);
	EXPECT(fake_st[ST_RX_ERR] == E_RX_STALE, "stale count: state trail E_RX_STALE, got %u",
	       fake_st[ST_RX_ERR]);
	EXPECT(fake_find("hdmirx_phy_lock_begin", 0) == -1, "stale count: no PHY lock");
	EXPECT(posted(EV_IN_LOST, mark), "stale count: EV_IN_LOST");
	EXPECT(last_arg0("hdmirx_clkdet_watch", mark) == CLKDET_WATCH_STABLE,
	       "stale count: watch for a stable clock again");
}

/*
 * rx_st_watch_poll() (QUAL qual-b no-test list): RXS_OOR in the storm guard polls the count; inside
 * the window it stays, 0 (no count ready, ip/hdmi_rx/clkdet.h) is no loss, outside it is the loss
 */
static void test_oor_storm(void)
{
	static const uint16_t none[] = { 0u };
	const uint16_t back[] = { count_for_rate() };
	uint16_t mark;
	uint8_t n;

	(void)oor_source();
	fake_script("k_tmds_take", none, 1u);
	for (n = 0u; n <= T_STORM_REARMS; n++)
		svc_hdmi_run(EV_IRQ);
	mark = fake_calls();
	EXPECT(timer_ms_since(0u) == T_STORM_POLL_MS, "OOR storm: polls every %d ms, got %d",
	       T_STORM_POLL_MS, timer_ms_since(0u));

	fake_now = (uint16_t)(fake_now + T_STORM_POLL_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("hdmirx_clkdet_count", mark) >= 0, "OOR storm: the poll reads the count");
	EXPECT(fake_find("hdmirx_mac_video_out", mark) == -1 &&
		       timer_ms_since(mark) == T_STORM_POLL_MS,
	       "OOR storm: count in its window: stays, next poll");

	mark = fake_calls();
	fake_script("hdmirx_clkdet_count", none, 1u);
	fake_now = (uint16_t)(fake_now + T_STORM_POLL_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("hdmirx_clkdet_init", mark) == -1 &&
		       timer_ms_since(mark) == T_STORM_POLL_MS,
	       "OOR storm: no count ready is no loss");

	mark = fake_calls();
	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_now = (uint16_t)(fake_now + T_STORM_POLL_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("hdmirx_clkdet_init", mark) >= 0 &&
		       last_arg0("hdmirx_clkdet_watch", mark) == CLKDET_WATCH_STABLE,
	       "OOR storm: count out of its window: loss, stable watch");
}

/* a shown picture with link-quality counting on, INIT windows clean up to the BAD threshold */
static void lq_shown(void)
{
	static const uint16_t clean[] = { 0u };
	uint8_t w;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	for (w = 0u; w + LQ_BAD_WINDOWS < LQ_INIT_S; w++)
		lq_window_of(clean, 1u);
	fake_forget();
	seen = 0u;
}

/*
 * after lq_shown(): the level-2 limiter is kept over a start and over the tests (static state; an
 * earlier test may have tried a level 2 within LQ_TRY_GAP_S), so a test that needs a level 2, or
 * needs one to stay out for its own reason, first clears it: the remaining windows clean make
 * LQ_INIT_S clean windows, which end in CLEAN (lib/link_quality.c lq_action() clears the limiter)
 */
static void lq_clear_limiter(void)
{
	static const uint16_t clean[] = { 0u };
	uint8_t w;

	EXPECT(LQ_INIT_S >= LQ_CLEAN_SPAN_S, "INIT windows reach the clean span");
	for (w = 0u; w < LQ_BAD_WINDOWS; w++)
		lq_window_of(clean, 1u);
	fake_forget();
	seen = 0u;
}

/* level 2 after the clock moved inside its window: procedure F gets the count of now */
static void test_level2_moved(void)
{
	static const uint16_t bad[T_BAD_READS] = {
		HDMIRX_CED_FLAG_CH0, 0u, HDMIRX_CED_FLAG_CH0, 0u, HDMIRX_CED_FLAG_CH0, 0u, 0u
	};
	const uint16_t good = count_for_rate();
	const uint16_t moved[] = { (uint16_t)(good + good / 100u) };
	uint8_t w;
	int i;

	lq_shown();
	lq_clear_limiter();
	fake_forget();
	fake_script("hdmirx_clkdet_count", moved, 1u);
	for (w = 0u; w < LQ_BAD_WINDOWS; w++)
		lq_window_of(bad, T_BAD_READS);
	i = fake_find("hdmirx_phy_lock_begin", 0u);
	EXPECT(posted(EV_IN_QUIET, 0u) && i >= 0, "level 2 on a moved clock: a new PHY lock");
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[1] == moved[0],
	       "level 2 on a moved clock: procedure F gets the count of now");
}

/*
 * svc_hdmi_lq_hold() (LAB sweep park, design:lab-sweep): off -> stays off; on -> the windows keep
 * reading the counts but the class takes no action until svc_hdmi_lq_start() (EV_DISP_ARMED)
 */
static void test_lq_hold(void)
{
	static const uint16_t bad[T_BAD_READS] = {
		HDMIRX_CED_FLAG_CH0, 0u, HDMIRX_CED_FLAG_CH0, 0u, HDMIRX_CED_FLAG_CH0, 0u, 0u
	};
	static const uint16_t clean[] = { 0u };
	uint8_t w;

	bring_up();
	svc_hdmi_lq_hold();
	fake_forget();
	seen = 0u;
	lq_window_of(clean, 1u);
	EXPECT(fake_count("hdmirx_mac_bed_errors") == 0u, "hold while off: counting stays off");

	lq_shown();
	lq_clear_limiter(); /* a level 2 below can only stay out by the hold */
	svc_hdmi_lq_hold();
	for (w = 0u; w < LQ_BAD_WINDOWS + 1u; w++)
		lq_window_of(bad, T_BAD_READS);
	EXPECT(fake_count("hdmirx_mac_bed_errors") ==
		       (LQ_BAD_WINDOWS + 1u) * (LQ_WINDOW_MS / LQ_POLL_MS),
	       "hold: every poll still reads the counts, got %u",
	       fake_count("hdmirx_mac_bed_errors"));
	EXPECT(!posted(EV_IN_QUIET, 0u) && fake_find("hdmirx_phy_lock_begin", 0) == -1,
	       "hold: bad windows take no level 2");
	EXPECT(fake_count("hdmirx_phy_readapt_step") == 0u, "hold: no level 1 either");

	/* start: the class runs again; after INIT a bad window is MARGINAL, two are BAD */
	svc_hdmi_run(EV_DISP_ARMED);
	for (w = 0u; w + LQ_BAD_WINDOWS < LQ_INIT_S; w++)
		lq_window_of(clean, 1u);
	lq_clear_limiter();
	lq_window_of(bad, T_BAD_READS);
	/* MARGINAL takes level 1 once with LQ_LEVEL1_ENABLE */
	EXPECT(fake_count("hdmirx_phy_readapt_step") == (LQ_LEVEL1_ENABLE ? 1u : 0u) &&
		       !posted(EV_IN_QUIET, 0u),
	       "start after hold: one bad window is MARGINAL, no level 2");
	lq_window_of(bad, T_BAD_READS);
	EXPECT(posted(EV_IN_QUIET, 0u), "start after hold: two bad windows take level 2 again");
}

/*
 * the stuck CH0 flag (reference build link-quality step): a re-arm that
 * clears the flag restarts the count, LQ_PROXY_REARM_MAX re-arms in a row with the flag still set
 * turn the proxy off for the span (no more re-arms, no level 2), the next monitor start turns it
 * on again. The DEBUG writer of HR2 clear_trial is not host-linked: emu2 lqcheck judges the byte.
 */
static void test_lq_stuck(void)
{
	/* reads in pairs (sample, after the re-arm): stuck 1, 2, cleared, stuck 1, 2, 3 = off */
	static const uint16_t once[T_STUCK_READS] = { HDMIRX_CED_FLAG_CH0,
						      HDMIRX_CED_FLAG_CH0,
						      HDMIRX_CED_FLAG_CH0,
						      HDMIRX_CED_FLAG_CH0,
						      HDMIRX_CED_FLAG_CH0,
						      0u,
						      HDMIRX_CED_FLAG_CH0,
						      HDMIRX_CED_FLAG_CH0,
						      HDMIRX_CED_FLAG_CH0,
						      HDMIRX_CED_FLAG_CH0,
						      HDMIRX_CED_FLAG_CH0,
						      HDMIRX_CED_FLAG_CH0,
						      0u };
	static const uint16_t stuck[] = { HDMIRX_CED_FLAG_CH0 };
	uint8_t w;

	EXPECT(LQ_PROXY_REARM_MAX == 3u, "the script counts 3 re-arms in a row");
	lq_shown();
	lq_clear_limiter();
	lq_window_of(once, T_STUCK_READS);
	EXPECT(fake_count("hdmirx_mac_ced_rearm") == 2u * LQ_PROXY_REARM_MAX,
	       "a clearing re-arm restarts the count: 6 re-arms, got %u",
	       fake_count("hdmirx_mac_ced_rearm"));
	fake_forget();
	for (w = 0u; w < LQ_BAD_WINDOWS + 1u; w++)
		lq_window_of(stuck, 1u);
	EXPECT(fake_count("hdmirx_mac_ced_rearm") == 0u, "proxy off: a set flag re-arms no more");
	EXPECT(!posted(EV_IN_QUIET, 0u) && fake_find("hdmirx_phy_lock_begin", 0) == -1,
	       "proxy off: the stuck flag takes no level 2");

	svc_hdmi_run(EV_DISP_ARMED);
	fake_forget();
	lq_window_of(stuck, 1u);
	EXPECT(fake_count("hdmirx_mac_ced_rearm") == LQ_PROXY_REARM_MAX,
	       "monitor start: the proxy is on again, off after %u re-arms, got %u",
	       LQ_PROXY_REARM_MAX, fake_count("hdmirx_mac_ced_rearm"));
}

/*
 * svc_hdmi_lq_level1() (LAB C5 39 force, test L2b) and lq_readapt(): one step now, a request that
 * meets a running level 1 is dropped, the feed takes the next step after its wait;
 * svc_hdmi_lq_stop() closes an open level-1 window
 */
static void test_lq_level1(void)
{
	static const uint16_t ra[] = { T_RA_WAIT_MS, STEP_DONE };

	lq_shown();
	fake_script("hdmirx_phy_readapt_step", ra, 2u);
	svc_hdmi_lq_level1();
	EXPECT(fake_count("hdmirx_phy_readapt_step") == 1u, "level 1: one step at once");
	svc_hdmi_lq_level1();
	EXPECT(fake_count("hdmirx_phy_readapt_step") == 1u, "level 1 running: request dropped");
	fake_now = (uint16_t)(fake_now + T_RA_WAIT_MS - 1u);
	(void)svc_hdmi_lq_feed();
	EXPECT(fake_count("hdmirx_phy_readapt_step") == 1u, "level 1: no step before its wait");
	fake_now = (uint16_t)(fake_now + 1u);
	(void)svc_hdmi_lq_feed();
	EXPECT(fake_count("hdmirx_phy_readapt_step") == 2u, "level 1: next step after its wait");
	svc_hdmi_lq_level1();
	EXPECT(fake_count("hdmirx_phy_readapt_step") == 3u, "level 1 done: a new request runs");

	fake_script("hdmirx_phy_readapt_step", ra, 2u);
	svc_hdmi_lq_level1();
	svc_hdmi_lq_stop();
	EXPECT(fake_count("hdmirx_phy_readapt_step") == 5u, "stop: the open level-1 window closed");
	svc_hdmi_lq_stop();
	EXPECT(fake_count("hdmirx_phy_readapt_step") == 5u, "stop again: nothing open");
}

/*
 * MAC bit errors (design:link-watch): one sample with errors anywhere in a
 * window keeps the class from CLEAN and starts level 1, never level 2; the sum starts again with
 * every window; a learning cell is scored with the sum of its samples, without the settle's
 */
static void test_lq_bed(void)
{
	static const uint16_t clean[] = { 0u };
	static const uint16_t bad[T_BAD_READS] = {
		HDMIRX_CED_FLAG_CH0, 0u, HDMIRX_CED_FLAG_CH0, 0u, HDMIRX_CED_FLAG_CH0, 0u, 0u
	};
	static const uint16_t one[] = { 0u, 0u, 0u, 1u, 0u };
	static const uint16_t always[] = { 1u };
	uint16_t score = LEARN_WINDOW_MS / LQ_POLL_MS * LEARN_W_BED * (1000u / LEARN_WINDOW_MS);

	lq_shown();
	lq_clear_limiter();
	fake_forget();
	seen = 0u;
	lq_window_of(clean, 1u);
	EXPECT(fake_count("hdmirx_phy_readapt_step") == 0u, "no bit errors: CLEAN, no level 1");
	fake_script("hdmirx_mac_bed_errors", one, 5u);
	lq_window_of(clean, 1u);
	EXPECT(fake_count("hdmirx_phy_readapt_step") == 1u,
	       "one sample with an error inside the window: level 1, got %u",
	       fake_count("hdmirx_phy_readapt_step"));
	lq_clear_limiter();
	fake_forget();
	lq_window_of(clean, 1u);
	EXPECT(fake_count("hdmirx_phy_readapt_step") == 0u, "the sum starts again: CLEAN again");
	EXPECT(!posted(EV_IN_QUIET, 0u), "bit errors alone: no level 2");

	lq_window_of(bad, T_BAD_READS);
	fake_script("hdmirx_mac_bed_errors", always, 1u);
	lq_window_of(bad, T_BAD_READS);
	(void)pending_ms();
	pump(EV_TIMER);
	EXPECT(svc_hdmi_learn_hr2(HR2_LEARN_STATE) == HR2_LEARN_DONE, "search done");
	EXPECT(svc_hdmi_learn_hr2(HR2_LEARN_SCORE) == learn_score_bits(score),
	       "cell score: the errors of its samples, bits %u, want %u",
	       svc_hdmi_learn_hr2(HR2_LEARN_SCORE), learn_score_bits(score));
}

/* a glitch right after a level-1 start: the adaptation window closes at the glitch entry */
static void test_lq_level1_glitch(void)
{
	static const uint16_t ra[] = { T_RA_WAIT_MS, STEP_DONE };

	lq_shown();
	fake_script("hdmirx_phy_readapt_step", ra, 2u);
	svc_hdmi_lq_level1();
	look(1u, fill_other);
	EXPECT(posted(EV_IN_GLITCH, 0u), "glitch entered");
	EXPECT(fake_count("hdmirx_phy_readapt_step") == 2u, "glitch: the open window closed, %u",
	       fake_count("hdmirx_phy_readapt_step"));
}

/* smallest HR2 bit length of the score map */
static uint8_t map_min(void)
{
	uint8_t i, v, min = UINT8_MAX;

	for (i = 0u; i < LEARN_CELLS; i++) {
		v = svc_hdmi_learn_hr2((uint8_t)(HR2_SCORE_MAP + i));
		if (v < min)
			min = v;
	}
	return min;
}

/*
 * svc_hdmi_learn_hr2() (design:cdr-learning HR2 export; the DEBUG writer is not host-linked): a
 * clean link-up is a cache miss, a level-2 search fills the map and the cache, the next link-up
 * of the same rate row is a cache hit; offsets that are no learning field read LEARN_HR2_NONE (0)
 */
static void test_learn_hr2(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };
	static const uint16_t fails[] = { MEASURE_ERROR, MEASURE_DONE };
	static const uint16_t bad[T_BAD_READS] = {
		HDMIRX_CED_FLAG_CH0, 0u, HDMIRX_CED_FLAG_CH0, 0u, HDMIRX_CED_FLAG_CH0, 0u, 0u
	};
	const uint16_t back[] = { count_for_rate() };
	uint8_t row = tmds_band(T_RATE_100KHZ);
	/* the counters run since boot (only the cache is emptied at EV_START): steps of them */
	uint8_t misses = svc_hdmi_learn_hr2(HR2_CACHE_MISSES);
	uint8_t hits = svc_hdmi_learn_hr2(HR2_CACHE_HITS);

	EXPECT(misses < UINT8_MAX && hits < UINT8_MAX, "counters below saturation");
	lq_shown();
	EXPECT(svc_hdmi_learn_hr2(HR2_LEARN_STATE) == HR2_LEARN_IDLE, "link-up: learning idle");
	EXPECT(svc_hdmi_learn_hr2(HR2_CACHE_MISSES) == misses + 1u &&
		       svc_hdmi_learn_hr2(HR2_CACHE_HITS) == hits,
	       "link-up: one cache miss, no hit");
	EXPECT(svc_hdmi_learn_hr2(HR2_CACHE_ENTRIES) == 0u, "link-up: cache empty");
	EXPECT(svc_hdmi_learn_hr2(HR2_LEARN_ROW) == row, "link-up: row of the lock");

	lq_clear_limiter();
	lq_window_of(bad, T_BAD_READS);
	lq_window_of(bad, T_BAD_READS);
	(void)pending_ms();
	pump(EV_TIMER);
	EXPECT(fake_count("hdmirx_phy_retrig_cell") != 0u, "level 2: the search ran");
	EXPECT(svc_hdmi_learn_hr2(HR2_LEARN_STATE) == HR2_LEARN_DONE, "search: state done, got %u",
	       svc_hdmi_learn_hr2(HR2_LEARN_STATE));
	EXPECT(svc_hdmi_learn_hr2(HR2_CACHE_ENTRIES) == 1u, "search: the pick cached");
	EXPECT(svc_hdmi_learn_hr2(HR2_LEARN_SCORE) == map_min(),
	       "search: the pick score is the best of the map");
	EXPECT(map_min() <= LEARN_SCORE_BITS, "search: map in bit lengths");

	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(svc_hdmi_learn_hr2(HR2_CACHE_HITS) == hits + 1u, "relock: one cache hit, %u -> %u",
	       hits, svc_hdmi_learn_hr2(HR2_CACHE_HITS));
	EXPECT(svc_hdmi_learn_hr2(HR2_LEARN_STATE) == HR2_LEARN_CACHED, "relock: cached cell");

	EXPECT(svc_hdmi_learn_hr2(HR2_SCORE_MAP + LEARN_CELLS) == 0u &&
		       svc_hdmi_learn_hr2(HR2_BAD_POLARITY) == 0u,
	       "no learning field: LEARN_HR2_NONE");

	/* a shown link that is then lost keeps its cell... */
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	EXPECT(svc_hdmi_learn_hr2(HR2_CACHE_ENTRIES) == 1u, "a shown link lost: the cell stays");
	/* ... a cell whose first measure fails is dropped, and the next lock is a cache miss */
	misses = svc_hdmi_learn_hr2(HR2_CACHE_MISSES);
	fake_script("measure_poll", fails, 2u);
	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_script("k_tmds_take", stable, 2u);
	fake_forget();
	seen = 0u;
	pump(EV_IRQ);
	EXPECT(svc_hdmi_learn_hr2(HR2_CACHE_ENTRIES) == 0u, "first measure failed: cell dropped");
	fake_script("hdmirx_clkdet_count", back, 1u);
	fake_script("k_tmds_take", stable, 2u);
	pump(EV_IRQ);
	EXPECT(svc_hdmi_learn_hr2(HR2_CACHE_MISSES) == misses + 1u, "the lock after it: a miss");
	EXPECT(svc_hdmi_learn_hr2(HR2_LEARN_STATE) == HR2_LEARN_IDLE, "no cell in use");
	EXPECT(fake_count("hdmirx_phy_retrig_cell") == 1u, "the cached cell was set once");
}

/*
 * a glitch before the first window of a link-up has passed (shown or not yet)
 * loses the input and drops the learned cell; after the first window it is a glitch as any other
 */
static void test_learn_glitch(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };
	static const uint16_t clean[] = { 0u };
	static const uint16_t bad[T_BAD_READS] = {
		HDMIRX_CED_FLAG_CH0, 0u, HDMIRX_CED_FLAG_CH0, 0u, HDMIRX_CED_FLAG_CH0, 0u, 0u
	};
	const uint16_t back[] = { count_for_rate() };
	uint16_t mark;
	uint8_t i;

	for (i = 0u; i < 3u; i++) { /* 0 = not shown yet, 1 = first window, 2 = after it */
		lq_shown();
		lq_clear_limiter();
		lq_window_of(bad, T_BAD_READS);
		lq_window_of(bad, T_BAD_READS);
		(void)pending_ms();
		pump(EV_TIMER);
		EXPECT(svc_hdmi_learn_hr2(HR2_CACHE_ENTRIES) == 1u, "case %u: a learned cell", i);
		fake_script("hdmirx_clkdet_count", gone, 1u);
		fake_script("k_tmds_take", unstable, 2u);
		pump(EV_IRQ);
		fake_script("hdmirx_clkdet_count", back, 1u);
		fake_script("k_tmds_take", stable, 2u);
		pump(EV_IRQ);
		EXPECT(svc_hdmi_learn_hr2(HR2_LEARN_STATE) == HR2_LEARN_CACHED,
		       "case %u: the cached cell", i);
		if (i != 0u)
			svc_hdmi_run(EV_DISP_ARMED);
		if (i == 2u)
			lq_window_of(clean, 1u);
		mark = fake_calls();
		look(1u, fill_bad);
		EXPECT(posted(EV_IN_LOST, mark) == (i != 2u), "case %u: lost", i);
		EXPECT(posted(EV_IN_GLITCH, mark) == (i == 2u), "case %u: a glitch", i);
		EXPECT(svc_hdmi_learn_hr2(HR2_CACHE_ENTRIES) == (i == 2u ? 1u : 0u),
		       "case %u: entries %u", i, svc_hdmi_learn_hr2(HR2_CACHE_ENTRIES));
	}
}

/*
 * a lock on a count of the clock change (1 % off, inside the window) publishes
 * the pixel clock of the settled count; a count outside the window does not replace the held one
 */
static void test_count_again(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	const uint16_t good = count_for_rate();
	const uint16_t mix = (uint16_t)(good + good / 100u);
	const uint16_t mixed[] = { mix, mix, good }; /* the lock, the first result, the others */
	const uint16_t far[] = { good, (uint16_t)(good * 2u) };

	fake_reset();
	seen = 0u;
	script_source(good);
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	fake_script("hdmirx_clkdet_count", mixed, 3u);
	pump(EV_IRQ);
	EXPECT(posted(EV_IN_TIMING, 0u), "clock change: the input is published");
	EXPECT(SVC_IN_HDMI.t.pixel_khz == tmds_rate_khz(good, 8u),
	       "clock change: pixel clock %lu, expected %lu",
	       (unsigned long)SVC_IN_HDMI.t.pixel_khz, (unsigned long)tmds_rate_khz(good, 8u));
	EXPECT(fake_call_at((uint16_t)fake_find("hdmirx_clkdet_window", 0))->arg[0] ==
		       tmds_window_lo(mix),
	       "clock change: the detector's window stays at the count of the lock");

	fake_reset();
	seen = 0u;
	script_source(good);
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	fake_script("hdmirx_clkdet_count", far, 2u);
	pump(EV_IRQ);
	EXPECT(SVC_IN_HDMI.t.pixel_khz == tmds_rate_khz(good, 8u),
	       "a count outside the window is not taken");
}

#if SILMA_DP
/*
 * spec/dp/README.md "Input select": while the DP input holds the receive path the locked receiver
 * keeps only its clock check (no watch poll, no glitch on what the measure would see, no escalation
 * of a running glitch), its timing stays, a shown picture parks once; back on HDMI the watch starts
 * again on the held timing: a picture that stayed shown returns from its park (KEEP), else
 * RXS_LOCKED unarmed (BACK); a measure waits at its start while the path is DP
 */
static void test_path_dp(void)
{
	const uint16_t far[] = { (uint16_t)(count_for_rate() * 2u) };
	uint16_t mark;

	/* not shown (no display arm): the look only waits */
	bring_up();
	t_path = SVC_PATH_DP;
	mark = fake_calls();
	look(5u, fill_other);
	EXPECT(fake_find("measure_watch_poll", mark) == -1, "path DP: no watch poll");
	EXPECT(fake_find("hdmirx_clkdet_count", mark) >= 0, "path DP: the clock check stays");
	EXPECT(!posted(EV_IN_GLITCH, mark) && !posted(EV_IN_LOST, mark) &&
		       !posted(EV_IN_QUIET, mark),
	       "path DP, not shown: no glitch, loss or level-2 step");
	t_path = SVC_PATH_BACK;
	mark = fake_calls();
	look(1u, fill_timing);
	EXPECT(fake_find("measure_watch_start", mark) >= 0, "path back: the watch starts again");
	EXPECT(!posted(EV_IN_TIMING, mark) && !posted(EV_IN_LOST, mark),
	       "path back: no new publish on the same timing");
	mark = fake_calls();
	look(2u, fill_timing);
	EXPECT(fake_find("measure_watch_poll", mark) >= 0 && !posted(EV_IN_GLITCH, mark),
	       "path back: the look runs again, the held timing is no glitch");
	look(1u, fill_bad);
	EXPECT(posted(EV_IN_GLITCH, mark), "path back: a bad pop parks again");

	/* shown: parked once at the path DP, back by the glitch class when it stayed shown */
	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	t_path = SVC_PATH_DP;
	mark = fake_calls();
	look(5u, fill_other);
	EXPECT(posted(EV_IN_GLITCH, mark) && !posted(EV_IN_LOST, mark),
	       "path DP, shown: the picture parks, no loss");
	EXPECT(fake_find("measure_watch_poll", mark) == -1, "path DP, shown: no watch poll");
	fake_now = (uint16_t)(fake_now + 2u * T_ESCALATE_MS);
	look(1u, fill_other);
	EXPECT(!posted(EV_IN_LOST, mark), "path DP: the park does not escalate");
	t_path = SVC_PATH_KEEP;
	look(1u, fill_timing);
	EXPECT(!posted(EV_IN_RESUME, mark), "path kept: no return before a pop");
	look(1u, fill_timing); /* 30 Hz: N_ok = 1 */
	EXPECT(posted(EV_IN_RESUME, mark) && !posted(EV_IN_LOST, mark),
	       "path kept: the parked picture returns (EV_IN_RESUME)");
	svc_hdmi_run(EV_DISP_ARMED);
	t_path = SVC_PATH_DP;
	look(1u, fill_timing);
	t_path = SVC_PATH_BACK;
	mark = fake_calls();
	look(1u, fill_timing);
	look(3u, fill_timing);
	EXPECT(!posted(EV_IN_RESUME, mark) && !posted(EV_IN_GLITCH, mark),
	       "path back after a moved feed: RXS_LOCKED, no return of its own");

	/* a glitch while the path goes DP and the feed moves: no escalation then, RXS_LOCKED back
	 */
	bring_up();
	mark = fake_calls();
	look(1u, fill_bad);
	EXPECT(posted(EV_IN_GLITCH, mark), "bad pop: EV_IN_GLITCH");
	t_path = SVC_PATH_DP;
	look(2u, fill_bad);
	fake_now = (uint16_t)(fake_now + 2u * T_ESCALATE_MS);
	look(2u, fill_bad);
	EXPECT(!posted(EV_IN_LOST, mark), "path DP: the glitch does not escalate");
	t_path = SVC_PATH_BACK;
	look(1u, fill_timing);
	mark = fake_calls();
	look(3u, fill_timing);
	EXPECT(!posted(EV_IN_LOST, mark) && !posted(EV_IN_GLITCH, mark),
	       "path back from a glitch: RXS_LOCKED on the held timing");

	/* the clock leaving its window while the path is DP: the loss path as before */
	t_path = SVC_PATH_DP;
	mark = fake_calls();
	fake_script("hdmirx_clkdet_count", far, 1u);
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_LOST, mark), "path DP: a clock out of its window is the loss");
	t_path = SVC_PATH_HDMI;

	/* a measure (timing change) waits while the path is DP */
	bring_up();
	look(1u, fill_other);
	look(2u, fill_other);
	t_path = SVC_PATH_DP;
	mark = fake_calls();
	svc_hdmi_run(EV_TIMER);
	svc_hdmi_run(EV_TIMER);
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("measure_start", mark) == -1, "path DP: no measure_start");
	t_path = SVC_PATH_BACK;
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("measure_start", mark) >= 0, "path back: the measure starts");
	t_path = SVC_PATH_HDMI;
}

/* a lock without data: RXS_VERIFY ends with E_VIDEO, the input service answers @free then */
static void lose_no_data(uint8_t free)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t none[] = { 0u };

	t_free = 0u;
	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	pump(EV_START);
	fake_script("hdmirx_mac_sync_seen", none, 1u);
	fake_script("k_tmds_take", stable, 2u);
	t_free = free;
	t_idle_err = E_OK;
	svc_hdmi_run(EV_IRQ);
	fake_script("k_tmds_take", none, 1u);
	while (t_idle_err == E_OK && fake_calls() < FAKE_LOG_MAX) {
		int ms = pending_ms();

		if (ms < 0)
			break;
		fake_now = (uint16_t)(fake_now + ms);
		svc_hdmi_run(EV_TIMER);
	}
	EXPECT(t_idle_err == E_VIDEO, "no data: the loss names it");
}

/* one timer of the clock wait after @ms */
static void free_step(uint16_t ms)
{
	fake_forget();
	seen = 0u;
	fake_now = (uint16_t)(fake_now + ms);
	svc_hdmi_run(EV_TIMER);
}

/*
 * The DP path's own clock (svc_input_hdmi_free): no stable watch, a look at the
 * count only; the end of svc_input_hdmi_still() is a new wait, the same clock is tried again after
 * RX_NOSIGNAL_MS
 */
static void test_free_clock(void)
{
	uint8_t n;
	int i;

	lose_no_data(0u);
	i = fake_find("hdmirx_clkdet_watch", (uint16_t)fake_find("hdmirx_mac_sync_seen", 0u));
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == CLKDET_WATCH_STABLE,
	       "a source's clock: the stable watch as before");

	lose_no_data(1u);
	i = fake_find("hdmirx_clkdet_watch", (uint16_t)fake_find("hdmirx_mac_sync_seen", 0u));
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == CLKDET_WATCH_NONE,
	       "the path's own clock: no stable watch");
	EXPECT(pending_ms() == T_FREE_POLL_MS, "the path's own clock: the count is polled");
	for (n = 1u; n < T_WAIT_CLK_MS / T_FREE_POLL_MS; n++) {
		free_step(T_FREE_POLL_MS);
		EXPECT(t_held == count_for_rate() && fake_find("hdmirx_clkdet_watch", 0u) == -1 &&
			       fake_find("hdmirx_phy_lock_begin", 0u) == -1 &&
			       timer_ms_since(0u) == T_FREE_POLL_MS,
		       "look %u: the clock is left alone", n);
	}
	svc_hdmi_run(EV_IRQ);
	i = fake_find("hdmirx_clkdet_watch", 0u);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == CLKDET_WATCH_NONE,
	       "a stale interrupt: still no stable watch");
	free_step(T_FREE_POLL_MS);
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_find("hdmirx_phy_lock_begin", 0u) >= 0, "after 2.5 s: one more try");

	lose_no_data(1u);
	t_free = 0u; /* another count, or the path is back */
	free_step(T_FREE_POLL_MS);
	i = fake_find("hdmirx_clkdet_watch", 0u);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[0] == CLKDET_WATCH_STABLE,
	       "it is over: a new wait with the stable watch");
	t_free = 0u;
}

/*
 * spec/dp/README.md "Input select" grace: while the input service refuses the park
 * (svc_input_hdmi_park() 0) a shown picture stays at the DP path and the look waits; back on HDMI
 * (KEEP) the watch starts again and the input service's EV_DISP_ARMED arms it again; once the
 * park is granted it parks and returns as before
 */
static void test_path_grace(void)
{
	uint16_t mark;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	t_path = SVC_PATH_DP;
	t_park = 0u; /* inside the grace */
	mark = fake_calls();
	look(5u, fill_other);
	EXPECT(!posted(EV_IN_GLITCH, mark) && !posted(EV_IN_LOST, mark),
	       "path DP in the grace, shown: no park, no loss");
	EXPECT(fake_find("measure_watch_poll", mark) == -1, "path DP in the grace: no watch poll");
	EXPECT(svc_hdmi_glitch_is_shown(), "path DP in the grace: still shown");
	t_path = SVC_PATH_KEEP;
	mark = fake_calls();
	look(1u, fill_timing);
	EXPECT(fake_find("measure_watch_start", mark) >= 0,
	       "kept after a grace: the watch restarts");
	svc_hdmi_run(EV_DISP_ARMED); /* svc_input_hdmi_path() posts it with this KEEP */
	EXPECT(svc_hdmi_glitch_is_shown(), "kept after a grace: armed again");
	look(3u, fill_timing);
	EXPECT(!posted(EV_IN_GLITCH, mark) && !posted(EV_IN_RESUME, mark) &&
		       !posted(EV_IN_TIMING, mark),
	       "kept after a grace: no park, no return, no publish");
	look(1u, fill_bad);
	EXPECT(posted(EV_IN_GLITCH, mark), "kept after a grace: a bad pop parks");

	/* the grace ends: the picture parks then */
	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	t_path = SVC_PATH_DP;
	t_park = 0u;
	mark = fake_calls();
	look(3u, fill_other);
	t_park = 1u;
	look(1u, fill_other);
	EXPECT(posted(EV_IN_GLITCH, mark) && !svc_hdmi_glitch_is_shown(),
	       "past the grace: the picture parks");
	t_path = SVC_PATH_KEEP;
	look(2u, fill_timing);
	EXPECT(posted(EV_IN_RESUME, mark), "kept after the park: the picture returns");
	t_path = SVC_PATH_HDMI;
}
#endif

#if SILMA_DP
/*
 * power.md D3, D4: the select bars the HDMI input: its locked timing keeps no
 * panel on, and the input service is asked for another input at the power saving time and at
 * every look while saving
 */
static void test_power_barred(void)
{
	uint16_t mark;

	bring_up();
	mark = fake_calls();
	t_gone = true; /* the select took the shown HDMI input away now */
	t_gone_at = fake_now;
	t_counts = 0u;
	t_nopics = 0u;
	fake_now = (uint16_t)(fake_now + T_NOSIG_MS - 1u);
	svc_hdmi_run(EV_TIMER);
	EXPECT(t_nopics == 0u && !posted_to(SVC_PANEL, EV_PNL_SAVE, mark), "%s",
	       "before the time: nothing asked");
	fake_now++;
	t_other = 1u;
	svc_hdmi_run(EV_TIMER);
	EXPECT(t_nopics == 1u && !posted_to(SVC_PANEL, EV_PNL_SAVE, mark), "%s",
	       "the other input has a picture: no saving");
	t_other = 0u;
	svc_hdmi_run(EV_TIMER);
	EXPECT(t_nopics == 2u && posted_to(SVC_PANEL, EV_PNL_SAVE, mark), "%s",
	       "no picture anywhere: asked, then saving");
	svc_hdmi_run(EV_TIMER);
	EXPECT(t_nopics == 3u && !posted_to(SVC_PANEL, EV_PNL_WAKE, mark), "%s",
	       "saving: asked at every look");
	t_counts = 1u; /* auto again: the input is shown, the next look wakes the panel */
	t_shown = 1u;
	mark = fake_calls();
	svc_hdmi_run(EV_IN_PWR);
	EXPECT(posted_to(SVC_PANEL, EV_PNL_WAKE, mark), "shown: awake");
	t_shown = 0u;
}
#endif

#if HDMIRX_DEEP_IMAGE
/* a source of the bench mode with @bpc bits per component: its TMDS clock is bpc / 8 times faster
 */
static void deep_source(uint8_t bpc)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	const uint16_t depth[] = { bpc };

	fake_reset();
	seen = 0u;
	script_source(count_of((uint16_t)(T_RATE_100KHZ * bpc / 8u)));
	fake_script("hdmirx_mac_colour_depth", depth, 1u);
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
}

static void deep_shown(uint8_t bpc)
{
	static const uint16_t steps[] = { HDMIRX_DEEP_BUSY + 1u, HDMIRX_DEEP_BUSY + 1u,
					  HDMIRX_DEEP_OK + 1u };
	uint32_t khz;
	int i;

	deep_source(bpc);
	fake_script("hdmirx_deep_step", steps, 3u);
	pump(EV_IRQ);
	i = fake_find("hdmirx_deep_step", 0);
	EXPECT(i >= 0 && fake_call_at((uint16_t)i)->arg[1] == bpc, "%u bits: the clock starts",
	       bpc);
	EXPECT(before("hdmirx_deep_step", "hdmirx_deep_on") &&
		       before("hdmirx_deep_on", "measure_start"),
	       "%u bits: clock, path, measure", bpc);
	EXPECT(posted(EV_IN_TIMING, 0), "%u bits: the timing is published", bpc);
	khz = svc_in.t.pixel_khz;
	EXPECT(svc_in.deep && khz > 98500ul && khz < 98700ul, "%u bits: pixel clock %u kHz", bpc,
	       (unsigned int)khz);
}

/*
 * the depth code comes after the AVI, while the timing is measured (@looks
 * reads of 0) or with the picture shown (@looks 0): the packets are verified again on the locked
 * link, without a new detection, and the deep timing is published
 */
static void deep_late(uint8_t looks)
{
	static const uint16_t steps[] = { HDMIRX_DEEP_BUSY + 1u, HDMIRX_DEEP_OK + 1u };
	static const uint16_t none[] = { HDMIRX_BPC_UNKNOWN };
	static const uint16_t late[] = { HDMIRX_BPC_UNKNOWN, HDMIRX_BPC_UNKNOWN, HDMIRX_BPC_UNKNOWN,
					 HDMIRX_BPC_10 };
	uint16_t mark;

	deep_source(HDMIRX_BPC_10);
	fake_script("hdmirx_deep_step", steps, 2u);
	if (looks != 0u)
		fake_script("hdmirx_mac_colour_depth", &late[4u - looks], looks);
	else
		fake_script("hdmirx_mac_colour_depth", none, 1u);
	pump(EV_IRQ);
	mark = 0u;
	if (looks == 0u) {
		EXPECT(posted(EV_IN_TIMING, 0) && !svc_in.deep, "%s", "no code: 8 bits");
		mark = fake_calls();
		fake_script("hdmirx_mac_colour_depth", &late[3], 1u);
		pump(EV_TIMER);
		EXPECT(posted(EV_IN_LOST, mark), "%s", "a late code in the locked state: black");
		EXPECT(fake_find("hdmirx_mac_detect_restart", mark) == -1, "%s",
		       "a late code: no new detection");
	}
	EXPECT(fake_find("hdmirx_deep_step", mark) >= 0 && posted(EV_IN_TIMING, mark) &&
		       svc_in.deep,
	       "late code after %u looks: 10 bits", looks);
	EXPECT(fake_count("hdmirx_clkdet_init") == 1u, "late code after %u looks: link kept",
	       looks);
	mark = fake_calls();
	fake_script("hdmirx_mac_colour_depth", none, 1u);
	pump(EV_TIMER);
	EXPECT(!posted(EV_IN_LOST, mark), "%s", "no code for a moment: the picture stays");
}

/*
 * a source that ends deep colour may send no depth code any more, and its clock can
 * be the same (1080p48 with 10 bits and 1080p60 with 8, 148.5 MHz): the code gone for
 * T_CODE_GONE_MS has the packets verified again on the locked link, as 8 bits; a code in between
 * starts that anew
 */
static void deep_code_gone(void)
{
	static const uint16_t ok[] = { HDMIRX_DEEP_OK + 1u };
	static const uint16_t none[] = { HDMIRX_BPC_UNKNOWN };
	static const uint16_t code[] = { HDMIRX_BPC_10 };
	uint16_t mark;
	uint16_t ms;

	deep_source(HDMIRX_BPC_10);
	fake_script("hdmirx_deep_step", ok, 1u);
	pump(EV_IRQ);
	svc_hdmi_run(EV_DISP_ARMED);
	EXPECT(svc_in.deep, "%s", "10 bits shown");
	look(1u, fill_timing);
	fake_script("hdmirx_mac_colour_depth", none, 1u);
	look(T_CODE_GONE_MS / T_LOOK_MS - 1u, fill_timing);
	fake_script("hdmirx_mac_colour_depth", code, 1u);
	look(1u, fill_timing);
	fake_script("hdmirx_mac_colour_depth", none, 1u);
	mark = fake_calls();
	look(T_CODE_GONE_MS / T_LOOK_MS - 1u, fill_timing);
	EXPECT(!posted(EV_IN_LOST, mark) && !posted(EV_IN_LOST, 0), "%s",
	       "the code gone for less: the picture stays");
	fake_forget();
	seen = 0u;
	for (ms = 0u; ms < 4u * T_LOOK_MS && !posted(EV_IN_LOST, 0); ms += T_LOOK_MS)
		look(1u, fill_timing);
	EXPECT(posted(EV_IN_LOST, 0), "%s", "the code gone: black");
	pump(EV_TIMER);
	EXPECT(posted(EV_IN_TIMING, 0) && !svc_in.deep && fake_find("hdmirx_deep_step", 0) == -1,
	       "%s", "then 8 bits");
	EXPECT(fake_find("hdmirx_clkdet_init", 0) == -1 &&
		       fake_find("hdmirx_mac_detect_restart", 0) == -1,
	       "%s", "on the same link");
	mark = fake_calls();
	look(T_CODE_GONE_MS / T_LOOK_MS + 4u, fill_timing);
	EXPECT(!posted(EV_IN_LOST, mark), "%s", "8 bits without a code: stays");
}

/* the measured start is the capture's at every depth */
static uint16_t deep_h_start;

static void fill_deep_window(struct video_window XDATA *w)
{
	fill_window(w);
	w->h_start = deep_h_start;
	w->h_end = deep_h_start + T_H_ACTIVE - 1u;
}

static void deep_window(uint8_t bpc, uint16_t start)
{
	static const uint16_t ok[] = { HDMIRX_DEEP_OK + 1u };

	deep_source(bpc);
	fake_script("hdmirx_deep_step", ok, 1u);
	deep_h_start = start;
	fake_measure_active_fill = fill_deep_window;
	pump(EV_IRQ);
	EXPECT(posted(EV_IN_TIMING, 0) && svc_in.w.h_start == start &&
		       svc_in.w.h_end == start + T_H_ACTIVE - 1u,
	       "%u bits: start %u read as %u", bpc, start, svc_in.w.h_start);
}

#if SILMA_DP
/*
 * a DP stream has the same clock generator: no clock starts while the path is the DP input's, and
 * a deep picture is verified anew when it comes back
 */
static void deep_path(void)
{
	uint16_t mark;

	deep_source(HDMIRX_BPC_10);
	t_path = SVC_PATH_DP;
	pump_max = 200;
	pump(EV_IRQ);
	EXPECT(fake_find("hdmirx_deep_step", 0) == -1 && fake_find("measure_start", 0) == -1 &&
		       !posted(EV_IN_TIMING, 0),
	       "%s", "path DP: no pixel clock");
	t_path = SVC_PATH_BACK;
	pump_max = T_CARD_MS;
	fake_forget();
	seen = 0u;
	pump(EV_TIMER);
	EXPECT(fake_find("hdmirx_deep_step", 0) >= 0 && posted(EV_IN_TIMING, 0) && svc_in.deep,
	       "%s", "path back: the clock, then the timing");

	t_path = SVC_PATH_DP;
	mark = fake_calls();
	look(3u, fill_timing);
	EXPECT(!posted(EV_IN_LOST, mark), "%s", "a deep timing: held while the path is DP");
	t_path = SVC_PATH_BACK;
	fake_forget();
	seen = 0u;
	pump(EV_TIMER);
	EXPECT(posted(EV_IN_LOST, 0) && fake_find("hdmirx_deep_step", 0) >= 0 &&
		       posted(EV_IN_TIMING, 0) && fake_find("hdmirx_mac_detect_restart", 0) == -1,
	       "%s", "path back: verified anew on the same link");

	/* a picture parked for a DP picture that lasts: the no-signal time is not from the park */
	svc_hdmi_run(EV_DISP_ARMED);
	t_path = SVC_PATH_DP;
	mark = fake_calls();
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_GLITCH, mark), "%s", "parked");
	fake_now = (uint16_t)(fake_now + 2u * PWR_NOSIGNAL_MS);
	t_path = SVC_PATH_BACK;
	mark = fake_calls();
	look(1u, fill_timing);
	EXPECT(posted(EV_IN_LOST, mark) && (uint16_t)(fake_now - rxp.t_nosig) < PWR_NOSIGNAL_MS,
	       "path back: no signal since %u ms", (uint16_t)(fake_now - rxp.t_nosig));
}
#endif

/* design:hdmi-deep: 10 and 12 bits are taken, a clock that never fits is refused, 8 bits as ever */
static void test_deep(void)
{
	static const uint16_t fail[] = { HDMIRX_DEEP_FAIL + 1u };
	uint16_t mark;

	deep_shown(HDMIRX_BPC_10);
	deep_shown(HDMIRX_BPC_12);
	deep_late(0u);
	deep_late(2u);
	deep_late(4u);
	deep_code_gone();
	deep_window(HDMIRX_BPC_12, T_H_TOTAL - T_H_ACTIVE - 7u);
	deep_window(HDMIRX_BPC_10, T_H_TOTAL - T_H_ACTIVE - 8u);
#if SILMA_DP
	deep_path();
#endif

	deep_source(HDMIRX_BPC_10);
	fake_script("hdmirx_deep_step", fail, 1u);
	pump_max = T_OOR_LOOK_MS;
	pump(EV_IRQ);
	EXPECT(fake_st[ST_RX_ERR] == E_FMT_DEPTH, "no clock: error %u", fake_st[ST_RX_ERR]);
	EXPECT(fake_find("hdmirx_deep_on", 0) == -1 && fake_find("hdmirx_deep_off", 0) >= 0, "%s",
	       "no clock: the 8-bit path, PLL down");
	(void)oor_look();
	mark = oor_look();
	EXPECT(fake_find("hdmirx_deep_step", mark) == -1, "%s",
	       "no clock: not tried again on this link");
	pump_max = T_CARD_MS;

	deep_source(HDMIRX_BPC_8);
	pump(EV_IRQ);
	EXPECT(fake_find("hdmirx_deep_step", 0) == -1 && fake_find("hdmirx_deep_on", 0) == -1 &&
		       posted(EV_IN_TIMING, 0) && !svc_in.deep,
	       "%s", "8 bits: no deep colour path");
}
#endif

#if !HDMIRX_DEEP_IMAGE
/*
 * an image without the deep colour path: a source that goes to 10 bits on the same clock, or whose
 * depth code comes after the verify, is refused; back at 8 bits it is shown again
 */
static void test_deep_refused(void)
{
	static const uint16_t deep[] = { HDMIRX_BPC_10 };
	static const uint16_t plain[] = { HDMIRX_BPC_8 };
	static const uint16_t late[] = { HDMIRX_BPC_UNKNOWN, HDMIRX_BPC_10 };
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t up[] = { 1u };
	uint16_t mark;

	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	fake_script("hdmirx_mac_hdmi_flag", up, 1u);
	fake_script("hdmirx_mac_colour_depth", deep, 1u);
	mark = fake_calls();
	pump_max = T_OOR_LOOK_MS;
	look(1u, fill_timing);
	pump(EV_TIMER);
	EXPECT(posted(EV_IN_LOST, mark) && fake_st[ST_RX_ERR] == E_FMT_DEPTH, "%s %u",
	       "10 bits on the same clock: refused, error", fake_st[ST_RX_ERR]);
	fake_script("hdmirx_mac_colour_depth", plain, 1u);
	format_taken(fake_calls(), "8 bits again");

	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	fake_script("hdmirx_mac_hdmi_flag", up, 1u);
	fake_script("hdmirx_mac_colour_depth", late, 2u);
	pump(EV_START);
	fake_script("k_tmds_take", stable, 2u);
	pump_max = T_OOR_LOOK_MS;
	pump(EV_IRQ);
	EXPECT(!posted(EV_IN_TIMING, 0) && fake_st[ST_RX_ERR] == E_FMT_DEPTH, "%s %u",
	       "a late code of 10 bits: refused, error", fake_st[ST_RX_ERR]);
	pump_max = T_CARD_MS;
}
#endif

#if SVC_RX_REPLUG
#if SILMA_FRAMEMEM
uint8_t XDATA svc_mem_state = MEM_READY;

/*
 * no memory answered (svc/svc_mem.c): the EDID without the timings of 70 to 75 Hz, whatever Turn
 * picture says, and AMD VRR as the store has it
 */
static void replug_no_memory(void)
{
	uint16_t set;

	for (set = 0u; set <= 1u; set++) {
		bring_up();
		svc_mem_state = MEM_FAILED;
		fake_script("svc_set_get", &set, 1u);
		fake_forget();
		seen = 0u;
		svc_hdmi_run(EV_REPLUG);
		EXPECT(before("board_hdmi_hpd", "ddc_edid_features") &&
			       fake_count("ddc_edid_features") == 1u &&
			       fake_call_at((uint16_t)fake_find("ddc_edid_features", 0u))->arg[0] ==
				       ((set != 0u ? EDID_FEAT_VRR : 0u) | EDID_FEAT_NO_FAST),
		       "no memory, AMD VRR %u: the features of the EDID", set);
		EXPECT(before("ddc_edid_features", "ddc_second_edid"),
		       "no memory, AMD VRR %u: then the second connector's", set);
		svc_mem_state = MEM_READY;
	}
}
#endif

/*
 * EV_REPLUG with the store's AMD VRR and Turn picture at @on, one bit each: the line low, then the
 * EDID with or without the block and the timings of 70 to 75 Hz
 */
static void replug(uint8_t on)
{
	const uint16_t set[] = { on >> 1, on & 1u };
	int first;

	fake_script("svc_set_get", set, 2u);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_REPLUG);
	EXPECT(fake_count("board_hdmi_hpd") == 1u &&
		       fake_call_at((uint16_t)fake_find("board_hdmi_hpd", 0u))->arg[0] == 0u &&
		       before("board_hdmi_hpd", "ddc_edid_features"),
	       "settings %u: the line low, then the EDID", on);
#if HDMI2_IMAGE
	EXPECT(fake_count("ddc_second_edid") == 1u &&
		       before("ddc_edid_features", "ddc_second_edid"),
	       "settings %u: then the second connector's, a copy of it", on);
#endif
	first = fake_find("svc_set_get", 0u);
	EXPECT(fake_call_at((uint16_t)first)->arg[0] == SV_PICTURE_TURN &&
		       fake_call_at((uint16_t)fake_find("svc_set_get", (uint16_t)(first + 1)))
				       ->arg[0] == SV_FREESYNC,
	       "settings %u: which ones", on);
	EXPECT(fake_count("ddc_edid_features") == 1u &&
		       fake_call_at((uint16_t)fake_find("ddc_edid_features", 0u))->arg[0] ==
			       (((on & 1u) != 0u ? EDID_FEAT_VRR : 0u) |
				((on & 2u) != 0u ? EDID_FEAT_NO_FAST : 0u)),
	       "settings %u: the features of the EDID", on);
}

/* the low time is over: the line up once, a stable clock is waited for */
static void replug_up(const char *from)
{
	EXPECT(pending_ms() == T_HPD_LOW_MS, "%s: the low time of a start", from);
	fake_forget();
	seen = 0u;
	svc_hdmi_run(EV_TIMER);
	EXPECT(fake_count("board_hdmi_hpd") == 1u &&
		       fake_call_at((uint16_t)fake_find("board_hdmi_hpd", 0u))->arg[0] == 1u &&
		       det_watched_stable(),
	       "%s: the line up, then the watch for a clock", from);
}

/*
 * design:vrr: such a change of the settings makes the source start anew: from a shown picture, from
 * the wait for a clock, before the first rise of the line and asleep. A source that takes no notice
 * of the line is locked again too
 */
static void test_replug(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };
	uint8_t on;

	for (on = 0u; on <= 3u; on++) {
		bring_up();
		svc_hdmi_run(EV_DISP_ARMED);
		EXPECT(SVC_IN_HDMI.known, "%s", "test set-up: locked");
		replug(on);
		EXPECT(!SVC_IN_HDMI.known && !svc_hdmi_glitch_is_shown(), "%s",
		       "the picture is given up");
		replug_up("locked");
		fake_script("k_tmds_take", stable, 2u);
		pump(EV_IRQ);
		EXPECT(SVC_IN_HDMI.known && fake_count("board_hdmi_hpd") == 1u, "%s",
		       "the source is locked again");
	}

	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
	replug(1u);
	replug_up("no clock");

	/* before the first rise: the time that runs goes on */
	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	svc_hdmi_run(EV_START);
#if HDMI2_IMAGE
	EXPECT(fake_count("ddc_second_edid") == 1u && fake_count("board_hdmi_hpd") == 0u, "%s",
	       "a start: the second connector's EDID before the lines rise");
#endif
	replug(1u);
	EXPECT(pending_ms() == -1, "%s", "a start under way: no timer of its own");

	rx_to_sleep();
	replug(1u);
	EXPECT(pending_ms() == T_SLEEP_MS && fake_find("chip_pwr_up_step", 0u) == -1, "%s",
	       "asleep: the next look at its time, no groups before it");
	fake_forget();
	seen = 0u;
	pump_max = T_SLEEP_MS;
	pump(EV_TIMER);
	EXPECT(fake_count("board_hdmi_hpd") == 1u &&
		       fake_call_at((uint16_t)fake_find("board_hdmi_hpd", 0u))->arg[0] == 1u &&
		       before("hdmirx_phy_term", "board_hdmi_hpd"),
	       "%s", "asleep: the look raises the line");
	pump_max = T_CARD_MS;
}
#endif

#if HDMI2_IMAGE
/* the first call of @verb at or behind @from has @arg as its first argument */
static bool called_with(const char *verb, int from, uint16_t arg)
{
	int i = fake_find(verb, (uint16_t)from);

	return i >= 0 && fake_call_at((uint16_t)i)->arg[0] == arg;
}

static void ask_select(uint8_t sel)
{
	fake_forget();
	seen = 0u;
	svc_input_select(sel);
	svc_hdmi_run(EV_RX_PORT);
}

static void ask_port(uint8_t p)
{
	ask_select((uint8_t)(p + SVC_INPUT_HDMI));
}

#define T_STAY_MS 1500 /* RX_PORT_STAY_MS and RX_PORT_LOOK_MS of svc/svc_hdmi.c */
#define T_TURN_MS 250
#define T_NOBODY  2u /* no connector has a source */

static unsigned int swaps; /* what run_ports() has seen: turns, */
static int swap_at;        /* the time of the first one, */
static bool saves;         /* power saving, */
static bool cards;         /* the no signal card, */
static bool lows;          /* a hot-plug line pulled low */
static bool sleeps;        /* and the receiver put to sleep with the panel */

/*
 * the timers of up to @ms with a source at connector @src only, until a picture is published. The
 * clock is there without its interrupt: found at the end of a turn at the latest. Return: the time
 */
static int run_ports(int ms, uint8_t src)
{
	static const uint16_t none[] = { 0u };
	const uint16_t clock[] = { count_for_rate() };
	int spent = 0;
	int t;
	int at;

	swaps = 0u;
	saves = false;
	cards = false;
	lows = false;
	sleeps = false;
	seen = 0u; /* the wait that runs, also one a test has looked at */
	while (spent < ms && !SVC_IN_HDMI.known) {
		t = pending_ms();
		EXPECT(t > 0, "%s", "the receiver has a timer at every step");
		if (t <= 0)
			break;
		spent += t;
		fake_now = (uint16_t)(fake_now + t);
		fake_forget();
		seen = 0u;
		fake_script("hdmirx_clkdet_count", RX_PORT3 == src ? clock : none, 1u);
		svc_hdmi_run(EV_TIMER);
		if (swaps == 0u)
			swap_at = spent;
		swaps += fake_count("hdmirx_port_select");
		saves |= posted_to(SVC_PANEL, EV_PNL_SAVE, 0u);
		cards |= posted_to(SVC_OSD, EV_OSD_NOSIG, 0u);
		sleeps |= fake_find("svc_clk_sleep", 0u) >= 0;
		for (at = 0; (at = fake_find("board_hdmi_hpd", (uint16_t)at)) >= 0; at++)
			lows |= fake_call_at((uint16_t)at)->arg[0] == 0u;
	}
	return spent;
}

/* a start with a source at connector @src, up to its picture or for @ms */
static int start_ports(int ms, uint8_t src)
{
	hdmirx_on_port3 = 0;
	svc_hdmi_sel = SVC_INPUT_AUTO;
	svc_hdmi_named = SVC_NAMED_HDMI;
	SVC_IN_HDMI.known = false;
	fake_reset();
	seen = 0u;
	script_source(count_for_rate());
	svc_hdmi_run(EV_START);
	return run_ports(ms, src);
}

/* the source of the connector in use goes */
static void source_goes(void)
{
	static const uint16_t unstable[] = { CLKDET_IRQ_UNSTABLE, 0u };
	static const uint16_t gone[] = { 0u };

	fake_forget();
	seen = 0u;
	fake_script("hdmirx_clkdet_count", gone, 1u);
	fake_script("k_tmds_take", unstable, 2u);
	pump(EV_IRQ);
}

/* the select on auto: the receiver goes to the connector that has a source, and stays there */
static void test_port_auto(void)
{
	static const uint16_t dark[] = { 1u };
	int t;

	(void)start_ports(4000, SVC_NAMED_HDMI);
	EXPECT(SVC_IN_HDMI.known && swaps == 0u && !RX_PORT3 && svc_hdmi_named == SVC_NAMED_HDMI,
	       "auto, a source at the first connector: %u turns", swaps);

	t = start_ports(4000, SVC_NAMED_HDMI2);
	EXPECT(SVC_IN_HDMI.known && RX_PORT3 && swaps == 1u && !saves && !lows,
	       "auto, a source at the second one: known %u, %u turns", SVC_IN_HDMI.known, swaps);
	EXPECT(t > T_STAY_MS && svc_hdmi_named == SVC_NAMED_HDMI2 && svc_hdmi_sel == SVC_INPUT_AUTO,
	       "the second one after %d ms: named, the select stays auto", t);

	/* from a picture: the source is waited for, then the other connector is looked at */
	source_goes();
	EXPECT(!SVC_IN_HDMI.known && RX_PORT3, "%s", "its source goes: no turn at once");
	t = run_ports(4000, SVC_NAMED_HDMI);
	EXPECT(SVC_IN_HDMI.known && !RX_PORT3 && swaps == 1u && t > T_STAY_MS && !saves && !lows &&
		       svc_hdmi_named == SVC_NAMED_HDMI,
	       "then the first one: after %d ms, %u turns", t, swaps);
	source_goes();
	(void)run_ports(4000, SVC_NAMED_HDMI);
	EXPECT(SVC_IN_HDMI.known && !RX_PORT3 && swaps == 0u, "%s",
	       "a source that comes back at once: no turn");

	/* nobody: the card, the saving at their times over the turns; asleep each look is a turn */
	fake_script("svc_disp_sleep", dark, 1u);
	source_goes();
	t = run_ports(T_NOSIG_MS - 200, T_NOBODY);
	EXPECT(cards && !saves && swaps >= 1u, "nobody: the card, no saving in %d ms, %u turns", t,
	       swaps);
	(void)run_ports(1000, T_NOBODY);
	EXPECT(saves && sleeps, "%s", "nobody: the panel saves, the receiver sleeps");
	t = run_ports(10 * T_SLEEP_MS, T_NOBODY);
	EXPECT(swaps >= (unsigned int)t / (T_SLEEP_MS + 2u * T_SLEEP_LOOK_MS) && !lows,
	       "asleep: %u turns in %d ms", swaps, t);
	(void)run_ports(4000, RX_PORT3 ? SVC_NAMED_HDMI : SVC_NAMED_HDMI2);
	EXPECT(SVC_IN_HDMI.known, "%s", "asleep: a source at the other connector wakes it");

	/* a hot-plug pulse in the middle of a set-up: its low time, whatever the set-up was for */
	(void)start_ports(T_STAY_MS, T_NOBODY);
	while (swaps == 0u)
		(void)run_ports(1, T_NOBODY);
	replug(1u);
	EXPECT(fake_count("hdmirx_phy_init") == 0u, "%s", "a pulse in a set-up: no step of it");
	svc_hdmi_run(EV_TIMER);
	while ((t = pending_ms()) >= 0 && t < (int)T_HPD_LOW_MS) {
		fake_now = (uint16_t)(fake_now + t);
		svc_hdmi_run(EV_TIMER);
	}
	EXPECT(t == (int)T_HPD_LOW_MS, "a pulse in a set-up: low for %d ms", t);
}

/*
 * one connector selected: the other one gets a turn only when the no-signal time is over, and a
 * picture there puts the select back to auto (spec/power/power.md D4)
 */
static void test_port_selected(void)
{
	(void)start_ports(4000, SVC_NAMED_HDMI);
	ask_select(SVC_INPUT_HDMI2);
	EXPECT(!SVC_IN_HDMI.known && RX_PORT3 && svc_hdmi_named == SVC_NAMED_HDMI2, "%s",
	       "the second one selected: at once, with its name");
	(void)run_ports(4000, SVC_NAMED_HDMI);
	EXPECT(swaps == 1u && swap_at >= T_STAY_MS && swap_at <= T_STAY_MS + T_WAIT_CLK_MS,
	       "a selected connector is waited for: %u turns, the first after %d ms", swaps,
	       swap_at);
	EXPECT(cards && !saves, "its no signal card %u, the panel stays lit %u", cards, !saves);
	EXPECT(SVC_IN_HDMI.known && !RX_PORT3 && svc_hdmi_sel == SVC_INPUT_AUTO &&
		       svc_hdmi_named == SVC_NAMED_HDMI,
	       "then the picture of the other one: select %u", svc_hdmi_sel);

	ask_select(SVC_INPUT_HDMI);
	EXPECT(SVC_IN_HDMI.known && fake_count("hdmirx_port_select") == 0u, "%s",
	       "the connector that is shown selected: the picture stays");
	ask_select(SVC_INPUT_AUTO);
	EXPECT(SVC_IN_HDMI.known && fake_count("hdmirx_port_select") == 0u, "%s",
	       "auto again: the picture stays");

	/* auto with nothing shown: the other connector's turn is near */
	ask_select(SVC_INPUT_HDMI2);
	svc_input_select(SVC_INPUT_AUTO); /* the timer of the set-up under way stays */
	svc_hdmi_run(EV_RX_PORT);
	(void)run_ports(4 * T_TURN_MS, SVC_NAMED_HDMI);
	EXPECT(!RX_PORT3 && swaps == 1u, "%s", "auto after a selected one without a source");

	/* the one whose short turn runs is selected: from now on it is waited for */
	(void)start_ports(T_STAY_MS + T_TURN_MS / 2, T_NOBODY);
	EXPECT(RX_PORT3, "%s", "a turn of the second one");
	svc_input_select(SVC_INPUT_HDMI2); /* the timer of its turn stays */
	svc_hdmi_run(EV_RX_PORT);
	(void)run_ports(2 * T_STAY_MS, SVC_NAMED_HDMI);
	EXPECT(swap_at >= T_STAY_MS && !saves, "selected in its turn: the first turn after %d ms",
	       swap_at);
}

/*
 * EV_RX_PORT: from a shown picture, twice the same, asleep, and before the start. The detector of
 * the port that is left is unwatched before the verbs go to the other one, whose set-up begins with
 * its clocks; both hot-plug lines stay as they are
 */
static void test_port(void)
{
	static const uint16_t stable[] = { CLKDET_IRQ_STABLE, 0u };
	uint8_t p;
	int at;

	hdmirx_on_port3 = 0;
	bring_up();
	svc_hdmi_run(EV_DISP_ARMED);
	EXPECT(called_with("measure_start", 0, MEASURE_SRC_HDMI), "%s",
	       "the first connector is measured after a start");
	for (p = 1u; p < 2u; p--) {
		EXPECT(SVC_IN_HDMI.known, "port %u: test set-up: locked", p);
		ask_port(p);
		at = fake_find("hdmirx_port_select", 0u);
		EXPECT(at >= 0 && fake_call_at((uint16_t)at)->arg[0] == p &&
			       fake_count("hdmirx_port_select") == 1u && watch_off_before(at),
		       "port %u: selected with the old detector unwatched", p);
		EXPECT(!SVC_IN_HDMI.known, "port %u: the old picture is given up", p);
		EXPECT(before("hdmirx_port_select", "chip_pwr_again"),
		       "port %u: the clocks from their first step", p);
		EXPECT(fake_count("hdmirx_mac_init") == 0u && pending_ms() >= 0,
		       "port %u: the set-up in passes of its own", p);
		script_source(count_for_rate());
		pump(EV_TIMER);
		EXPECT(before("chip_pwr_up_step", "hdmirx_phy_init") &&
			       before("hdmirx_phy_init", "hdmirx_mac_init"),
		       "port %u: clocks, PHY, MAC", p);
		fake_script("k_tmds_take", stable, 2u);
		pump(EV_IRQ);
		svc_hdmi_run(EV_DISP_ARMED);
		EXPECT(SVC_IN_HDMI.known, "port %u: its source is locked", p);
		EXPECT(called_with("measure_start", 0,
				   p != 0u ? MEASURE_SRC_HDMI2 : MEASURE_SRC_HDMI),
		       "port %u: measured at its own input", p);
		for (at = 0; (at = fake_find("board_hdmi_hpd", (uint16_t)at)) >= 0; at++)
			EXPECT(fake_call_at((uint16_t)at)->arg[0] != 0u,
			       "port %u: no line goes low", p);
	}

	ask_port(0u);
	EXPECT(fake_count("hdmirx_port_select") == 0u && SVC_IN_HDMI.known, "%s",
	       "the port that is received already: the picture stays");

	rx_to_sleep();
	ask_port(RX_PORT3 ^ 1u);
	EXPECT(pending_ms() == T_SLEEP_MS && fake_find("chip_pwr_up_step", 0u) == -1, "%s",
	       "asleep: the next look at its time, no groups before it");
	p = RX_PORT3;
	(void)run_ports(T_SLEEP_MS, T_NOBODY);
	at = RX_PORT3;
	EXPECT(at != p, "%s", "asleep: the next look is at the new port");

	(void)start_ports(0, T_NOBODY);
	svc_input_select(SVC_INPUT_HDMI2);
	svc_hdmi_run(EV_RX_PORT); /* the timer of the start stays */
	EXPECT(fake_count("hdmirx_port_select") == 1u, "%s", "a start under way: selected");
	(void)run_ports(4000, SVC_NAMED_HDMI2);
	EXPECT(SVC_IN_HDMI.known && RX_PORT3 && swaps == 0u, "%s",
	       "a start under way: the picture of the selected one");

	test_port_auto();
	test_port_selected();
	(void)start_ports(0, T_NOBODY);
}
#endif

int main(void)
{
	set_h_period();
#if SVC_RX_REPLUG
	/* a look out of the sleep raises the line there: the tests below count its calls */
	test_replug();
#if SILMA_FRAMEMEM
	replug_no_memory();
#endif
#if HDMI2_IMAGE
	test_port();
#endif
	if (SVC_RX_REPLUG)
		return expect_summary("test_svc_hdmi (hot-plug pulse)");
#endif
	test_normal_path();
	test_dvi();
	test_dvi_to_hdmi();
	test_power();
	test_loss();
	test_storm();
	test_held_count();
	test_glitch();
	test_src_polarity_turns();
	test_range_before_arm();
	test_meas_irq();
	test_arm_in_glitch();
	test_dvi_to_hdmi_no_loss();
	test_avmute_kept();
	test_hdr();
#if HDMIRX_VARY_IMAGE
	test_vary_word();
	test_varies_word();
#endif
	test_avi_change();
	test_late_syncs();
	test_no_picture();
	test_repeat_late();
	test_no_avi();
	test_pixel_repeat();
	test_escalate();
	test_no_result();
	test_jitter();
	test_v_step();
	test_unsettled();
#if SILMA_VRR
	test_vary();
#if HDMIRX_VARY_IMAGE
	test_varies_measured();
#endif
	if (SVC_VRR_LOST_LINE) {
		test_vary_lost_line();
		test_vary_loose();
	}
	test_vary_storm();
#endif
	test_interlace();
	test_interlace_stray();
	test_interlace_told();
	test_interlace_starts();
	test_timing_change();
	test_clock_moved();
	test_rate_change();
	test_rate_change_analog();
	test_level2();
	test_cdr_relock();
	test_cdr_relock_bound();
	test_oor_rate();
	test_rx_stale();
	test_oor_storm();
	test_oor_card();
	test_oor_format();
#if HDMIRX_DEEP_IMAGE
	test_deep();
#else
	test_deep_refused();
#endif
	test_level2_moved();
	test_lq_hold();
	test_lq_stuck();
	test_lq_level1();
	test_lq_bed();
	test_lq_level1_glitch();
	test_learn_hr2();
	test_learn_glitch();
	test_pic_aspect();
	test_src_polarity();
	test_range();
	test_ycc();
	test_power_wake_early();
	test_power_clock_stop();
	test_power_rx_sleep();
#if SVC_CEC_IMAGE
	test_cec_standby();
	test_cec_view();
#endif
#if SVC_STANDBY_IMAGE
	test_order_no_saving();
#endif
#if SVC_POWER_KEY && !SVC_CEC_IMAGE
	test_key_off();
#endif
	test_power_key_wake();
	test_count_again();
	test_power_saving_off();
#if SILMA_DP
	test_path_dp();
	test_free_clock();
	test_path_grace();
	test_power_barred();
#endif
	test_power_fail();
	test_boot_check(); /* last: it leaves the receiver in RXS_PWR */
	return expect_summary(SILMA_DP ? "svc_hdmi_dp" : "svc_hdmi");
}
