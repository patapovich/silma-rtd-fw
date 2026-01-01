// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the shared receive path under a silent DP source: the DP receiver service
 * (svc/svc_dp.c), the input verbs (ip/dp_rx/in_dp.c) and the receiver driver (ip/dp_rx/dp_rx.c)
 * with the real training answer (lib/dp_sink.c, lib/dp_msa.c) on a register model: the DPCD memory
 * behind its access port, the write flags (write 1 clears) and the path select. The lane receivers
 * (ip/dp_rx/dp_lane.h) are stand-ins: the lanes lock only with the path on DP (OF-DP-12) and after
 * the set-up of their pattern. A scripted source writes the DPCD bytes.
 *
 * Checks: a link setting without a pattern, a source gone in clock recovery and one gone in
 * equalisation give the path back after DP_PATH_MS, counted from the last training write and not
 * before; a source that goes on (pattern or drive write without a new setting) takes the path again
 * and trains; a trained link keeps the path without a stream; a path held for HDMI stays HDMI and
 * its lanes are not set up; no set-up at swing level 0; the AUX replies are off while a training
 * write is answered and on after it; the tick's wrap changes nothing. A stream with the read faults
 * of a laptop run: single "no video" reads, wrong M bytes and zero M / N start
 * the picture once; a standing "no video", another mode and a pulled cable end or change it.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- the register model: REG8(a) is an lvalue in the model (hal/reg.h takes ours) */
static uint8_t regs[0x10000];
static uint8_t dpcd[0x10000];
static uint16_t dpcd_at;
static uint8_t wr_flags;   /* the source's writes since the firmware cleared them */
static uint8_t flags_cell; /* the byte of the running access */
static bool flags_read;    /* the flags were read non-zero: the next access is the clear */
static bool clock_on;      /* the source drives a pattern on the lanes */

static volatile uint8_t *model(uint16_t a);
static void popup(void);
#define REG8(a) (*model((uint16_t)(a)))

#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"
/* kernel/kshared.h declares SDCC bit variables the host compiler has no type for (unused here) */
#define SILMA_KERNEL_KSHARED_H
/* the DP build's declarations of svc/svc.h (also for the style gate's cppcheck, which has no -D) */
#define SILMA_DP 1
#include "ip/dp_rx/dp_rx.c"
#include "ip/dp_rx/in_dp.c"
#include "svc/svc_dp.c"

static volatile uint8_t *model(uint16_t a)
{
	switch (a) {
	case DPRX_DPCD_WR_FLAG_REG:
		if (flags_read) {
			flags_read = false;
			return &flags_cell;
		}
		flags_cell = wr_flags;
		flags_read = wr_flags != 0u;
		wr_flags = 0u;
		return &flags_cell;
	case DPRX_DPCD_ADDR_LO_REG: /* written last: the data port starts at the new address */
		dpcd_at = 0u;
		return &regs[a];
	case DPRX_DPCD_DATA_REG:
		return &dpcd[(uint16_t)(((uint16_t)regs[DPRX_DPCD_ADDR_MID_REG] << 8) +
					regs[DPRX_DPCD_ADDR_LO_REG] + dpcd_at++)];
	default:
		if (a >= DPRX_MSA_MISC0_REG && a <= DPRX_MSA_NVID_LO_REG)
			popup();
		return &regs[a];
	}
}

/*
 * The stream attributes: the source's bytes (msa_src) reach the registers only by a pop-up write
 * of B600 (bit 7 MISC0 / 1 and the attributes B608-B619, bit 6 M / N B61A-B61F), which reads back
 * 0 (MISC read 0 as well). The write lands in regs before
 * the next access, which takes it here.
 */
static uint8_t msa_src[DPRX_MSA_NVID_LO_REG - DPRX_MSA_MISC0_REG + 1u];
static unsigned int n_popups;

static void popup(void)
{
	uint8_t ctl = regs[DPRX_MSA_CTRL_REG];
	uint16_t a;

	if ((ctl & (DPRX_MSA_CTRL_STRM_ATTR_POPUP_MASK | DPRX_MSA_CTRL_MN_VIDEO_POPUP_MASK)) == 0u)
		return;
	n_popups++;
	for (a = DPRX_MSA_MISC0_REG; a <= DPRX_MSA_NVID_LO_REG; a++) {
		bool mn = a >= DPRX_MSA_MVID_HI_REG;
		uint8_t bit = mn ? DPRX_MSA_CTRL_MN_VIDEO_POPUP_MASK :
				   DPRX_MSA_CTRL_STRM_ATTR_POPUP_MASK;

		if ((ctl & bit) != 0u)
			regs[a] = msa_src[a - DPRX_MSA_MISC0_REG];
	}
	regs[DPRX_MSA_CTRL_REG] = (uint8_t)(ctl & (uint8_t)~(DPRX_MSA_CTRL_STRM_ATTR_POPUP_MASK |
							     DPRX_MSA_CTRL_MN_VIDEO_POPUP_MASK |
							     DPRX_MSA_CTRL_MN_AUDIO_POPUP_MASK));
}

/* ---- the lane receivers */
static unsigned int n_cr, n_eq;        /* set-ups of pattern 1 and of pattern 2 / 3 */
static unsigned int n_replies;         /* set-ups and checks with the AUX replies on */
static uint8_t cr_rate, cr_lane_count; /* the last pattern 1 set-up */

static uint8_t lanes_locked(void)
{
	bool dp = (regs[SYS_RXPATH_SEL_REG] & SYS_RXPATH_SEL_HDMI_MASK) == 0u;

	return (clock_on && dp) ? 0x0Fu : 0u;
}

static void replies_off(void)
{
	if ((regs[DPRX_AUX_MODE_REG] & DPRX_AUX_MODE_DP_AUX_AUTO_EN_MASK) != 0u)
		n_replies++;
}

void dp_lane_cr(uint8_t rate, uint8_t lanes)
{
	n_cr++;
	cr_rate = rate;
	cr_lane_count = lanes;
	replies_off();
}

void dp_lane_eq(uint8_t rate, uint8_t lanes, uint8_t lane_set, uint8_t pattern_set)
{
	EXPECT(rate == dpcd[DPCD_LINK_BW_SET] && lanes == 4u &&
		       lane_set == dpcd[DPCD_LANE_COUNT_SET] &&
		       pattern_set == dpcd[DPCD_TRAINING_PATTERN_SET],
	       "pattern 2 set-up: the source's bytes (%02X x%u %02X %02X)", rate, lanes, lane_set,
	       pattern_set);
	n_eq++;
	replies_off();
}

void dp_lane_end(void)
{
}

uint8_t dp_lane_cr_ok(void)
{
	return lanes_locked();
}

uint8_t dp_lane_eq_ok(void)
{
	replies_off();
	return lanes_locked();
}

bool dp_lane_aligned(void)
{
	return lanes_locked() != 0u;
}

void hal_delay_5us(uint8_t n)
{
	(void)n;
}

/* ---- the rest of the image */
struct svc_in_timing XDATA svc_in_dp;
const struct panel_profile CODE panel;
/* a capability stream: the count, address 0x00000, revision 1.2, HBR2, 4 lanes; its end */
const uint8_t CODE board_dpcd_caps[] = { 3u, 0u, 0u, 0u, 0x12u, 0x14u, 0xC4u, 0u };
const uint8_t SEQ_CODE seq_dp_aux_setup[1];
const uint8_t SEQ_CODE seq_dp_aux_on[1];

static uint16_t now;
static unsigned int n_lost;
static uint8_t retrain;  /* svc_input_dp_retrain() answers 1 once */
static uint8_t hpd_wait; /* passes until the last HPD level reached the source */
static bool hpd_high;
static unsigned int n_low; /* HPD lows told */

uint16_t k_now16(void)
{
	return now;
}

uint8_t k_get_mode(void)
{
	return MODE_RUN;
}

uint8_t chip_dp_pwr_up(void)
{
	return E_OK;
}

bool chip_dp_rx_ready(void)
{
	return true;
}

uint8_t seq_run(const uint8_t SEQ_CODE *table, const uint8_t XDATA *params,
		struct seq_ctx XDATA *ctx)
{
	(void)table;
	(void)params;
	(void)ctx;
	return SEQ_DONE;
}

uint8_t mode_policy_decide(const struct policy_in XDATA *in, uint8_t aspect,
			   const struct policy_panel XDATA *pan, struct mode_decision XDATA *out)
{
	(void)in;
	(void)aspect;
	(void)pan;
	(void)out;
	return E_OK;
}

void typec_setup(void)
{
}

void typec_pass(uint16_t t)
{
	(void)t;
}

static uint8_t tc_st = TYPEC_ATTACHED;

uint8_t typec_state(void)
{
	return tc_st;
}

static unsigned int n_irq; /* HPD interrupts told to the source */

void pd_sink_hpd(bool high, bool irq)
{
	if (irq)
		n_irq++;
	hpd_high = high;
	if (!high)
		n_low++;
	hpd_wait = 5u;
}

/* the level the source heard last: a new one takes a few passes to reach it */
uint8_t pd_sink_hpd_told(void)
{
	if (hpd_wait != 0u)
		hpd_wait--;
	return (hpd_wait != 0u) ? !hpd_high : hpd_high;
}

uint8_t pd_sink_dp(uint8_t XDATA *pin)
{
	(void)pin;
	return PD_DP_CONFIGURED;
}

void svc_input_pass(void)
{
}

void svc_input_dp(uint8_t ev)
{
	if (ev == EV_IN_LOST)
		n_lost++;
}

void svc_input_dp_plug(void)
{
}

uint8_t svc_input_dp_retrain(void)
{
	uint8_t r = retrain;

	retrain = 0u;
	return r;
}

/* ---- the scripted source */
static bool path_dp(void)
{
	return (regs[SYS_RXPATH_SEL_REG] & SYS_RXPATH_SEL_HDMI_MASK) == 0u;
}

/* main loop passes of 1 ms */
static void run(unsigned int ms)
{
	while (ms-- != 0u) {
		now++;
		svc_dp_pass();
	}
}

static void src_link(void)
{
	dpcd[DPCD_LINK_BW_SET] = DPCD_LINK_BW_5_4;
	dpcd[DPCD_LANE_COUNT_SET] = 4u;
	wr_flags |= DPRX_DPCD_WR_FLAG_WR100_101_INT_MASK;
}

static uint8_t swing = 2u; /* the source's drive level */

static void src_pattern(uint8_t p)
{
	dpcd[DPCD_TRAINING_PATTERN_SET] = p;
	memset(&dpcd[DPCD_TRAINING_LANE0_SET], swing, DPCD_LANES_MAX);
	clock_on = true; /* lanes run in a training and after it */
	wr_flags |= DPRX_DPCD_WR_FLAG_WR102_INT_MASK;
}

static void src_drive(void)
{
	wr_flags |= DPRX_DPCD_WR_FLAG_WR103_108_INT_MASK;
}

/* the service running, the path HDMI, the tick at @t */
static void start(uint16_t t)
{
	memset(dpcd, 0, sizeof(dpcd));
	memset(&dprx, 0, sizeof(dprx));
	memset(&mode, 0, sizeof(mode));
	memset(&rd, 0, sizeof(rd));
	tc_st = TYPEC_ATTACHED;
	memset(&svc_dp, 0, sizeof(svc_dp));
	memset(regs, 0, sizeof(regs));
	wr_flags = 0u;
	flags_read = false;
	clock_on = false;
	regs[SYS_RXPATH_SEL_REG] = SYS_RXPATH_SEL_HDMI_MASK; /* the HDMI receiver's MAC set-up */
	regs[DPRX_VBID_REG] = DPRX_VBID_NO_VIDEO_MASK;       /* no stream */
	memset(msa_src, 0, sizeof(msa_src));
	dpcd[DPCD_SET_POWER] = DPCD_POWER_D0;
	n_popups = 0u;
	now = t;
	n_lost = 0u;
	n_low = 0u;
	retrain = 0u;
	n_cr = 0u;
	n_eq = 0u;
	n_replies = 0u;
	svc_dp_rx_up();
	run(3u);
}

/* the path stays DP up to DP_PATH_MS after the last write, then goes back and stays back */
static void back_in_time(const char *what)
{
	run(1u); /* the write is taken in this pass */
	EXPECT(path_dp(), "%s: the path is DP", what);
	run(DP_PATH_MS - 1u);
	EXPECT(path_dp(), "%s: still DP before DP_PATH_MS", what);
	run(1u);
	EXPECT(!path_dp(), "%s: HDMI after DP_PATH_MS", what);
	run(2000u);
	EXPECT(!path_dp(), "%s: stays HDMI", what);
	EXPECT(n_lost == 0u, "%s: no event to the input service", what);
}

static void test_silent(void)
{
	start(1000u);
	run(3000u);
	EXPECT(!path_dp(), "%s", "no source: HDMI");
	EXPECT(in_dp_path_idle() == 0u, "%s", "a path that is not DP is never idle (no writes)");
	(void)dprx_path_look();
	src_link();
	run(1u);
	EXPECT(dprx_path_look() == DPRX_PATH_DP, "%s", "link setting: the HDMI receiver sees DP");
	run(DP_PATH_MS);
	EXPECT(dprx_path_look() == DPRX_PATH_BACK && dprx_path_look() == DPRX_PATH_HDMI, "%s",
	       "link setting alone: the HDMI receiver hears once that the path is back");

	start(1000u);
	src_link();
	back_in_time("link setting alone");
	src_link();
	back_in_time("a second link setting alone");

	start(1000u);
	src_link();
	run(1u);
	src_pattern(DPCD_TP_1);
	back_in_time("gone in clock recovery");

	start(1000u);
	src_link();
	run(1u);
	src_pattern(DPCD_TP_1);
	run(1u);
	src_pattern(DPCD_TP_2);
	back_in_time("gone in equalisation");

	start((uint16_t)(0xFFFFu - 100u));
	src_link();
	back_in_time("over the tick's wrap");
}

static void test_counts_from_write(void)
{
	uint8_t i;

	start(1000u);
	clock_on = false;
	src_link();
	run(DP_PATH_MS - 1u);
	src_pattern(DPCD_TP_1);
	run(DP_PATH_MS - 1u);
	EXPECT(path_dp(), "%s", "a pattern: the time starts again");
	for (i = 0u; i < 5u; i++) {
		src_drive();
		run(DP_PATH_MS - 1u);
		EXPECT(path_dp(), "drive write %u: the time starts again", i);
	}
	src_drive();
	back_in_time("the last drive write");
}

/* a whole training from pattern 1, the path expected DP at its end */
static void train(const char *what)
{
	src_pattern(DPCD_TP_1);
	run(2u);
	src_pattern(DPCD_TP_2);
	run(2u);
	src_pattern(0u);
	run(2u);
	EXPECT(path_dp() && in_dp_status() == IN_ST_LOCKED, "%s: trained on the DP path", what);
	run(5000u);
	EXPECT(path_dp() && in_dp_status() == IN_ST_LOCKED,
	       "%s: a link without a stream keeps the path", what);
	clock_on = false;
	run(LOST_PASSES - 1u);
	EXPECT(in_dp_status() == IN_ST_LOCKED, "%s: a short alignment drop ends no link", what);
	clock_on = true;
	run(1u);
	clock_on = false;
	run(LOST_PASSES - 1u);
	EXPECT(in_dp_status() == IN_ST_LOCKED, "%s: a second drop is counted anew", what);
	n_irq = 0u;
	run(1u);
	EXPECT(path_dp() && in_dp_status() == IN_ST_NONE, "%s: link lost, path kept", what);
	run(DP_PATH_MS - 2u);
	EXPECT(path_dp() && n_irq == 1u, "%s: kept for DP_PATH_MS, the source told once", what);
	run(2u);
	EXPECT(!path_dp() && n_irq == 1u, "%s: silent source, path back", what);
}

static void test_goes_on(void)
{
	start(1000u);
	src_link();
	run(1u);
	train("a normal training");

	start(1000u);
	src_link();
	run(DP_PATH_MS + 10u);
	EXPECT(!path_dp(), "%s", "slow source: the path went back");
	train("pattern after the path went back");

	start(1000u);
	src_link();
	run(1u);
	src_pattern(DPCD_TP_1);
	run(DP_PATH_MS + 10u);
	EXPECT(!path_dp(), "%s", "slow source in pattern 1: the path went back");
	src_drive();
	run(2u);
	EXPECT(path_dp(), "%s", "its next drive write takes the path again");
	train("drive write after the path went back");

	start(1000u);
	src_link();
	run(1u);
	src_pattern(DPCD_TP_2);
	run(DP_PATH_MS + 10u);
	EXPECT(!path_dp(), "%s", "slow source in pattern 2: the path went back");
	src_drive();
	run(2u);
	EXPECT(path_dp(), "%s", "pattern 2: its next drive write takes the path again");

	/* the end of a training and a refused setting take nothing */
	start(1000u);
	src_link();
	run(1u);
	src_pattern(DPCD_TP_1);
	run(DP_PATH_MS + 10u);
	src_pattern(0u);
	run(2u);
	EXPECT(!path_dp(), "%s", "pattern off after the path went back: HDMI");
	dpcd[DPCD_LINK_BW_SET] = 0x1Eu; /* a rate the receiver did not offer */
	wr_flags |= DPRX_DPCD_WR_FLAG_WR100_101_INT_MASK;
	run(2u);
	src_pattern(DPCD_TP_1);
	run(2u);
	EXPECT(!path_dp(), "%s", "refused setting and its pattern: HDMI");

	start(1000u);
	src_link();
	run(1u);
	dpcd[DPCD_LINK_BW_SET] = 0x1Eu; /* refused right after an accepted one */
	wr_flags |= DPRX_DPCD_WR_FLAG_WR100_101_INT_MASK;
	back_in_time("refused setting after an accepted one");
}

static void test_held(void)
{
	start(1000u);
	in_dp_path_hold(1u);
	src_link();
	run(2u);
	src_pattern(DPCD_TP_1);
	run(2u);
	EXPECT(!path_dp(), "%s", "held for HDMI: no write takes the path");
	EXPECT(n_cr == 0u, "%s", "held for HDMI: the lanes are left alone");
	run(DP_PATH_MS * 2u);
	in_dp_path_hold(0u);
	retrain = 1u; /* as svc/svc_input.c: the source is told to train again */
	EXPECT(path_dp(), "%s", "hold ended: the accepted setting takes the path");
	run(DP_PATH_MS - 1u);
	EXPECT(path_dp() && hpd_high && n_low == 1u, "%s",
	       "hold ended: the time counts from here, HPD pulse over");
	run(2u);
	EXPECT(!path_dp(), "%s", "hold ended, the source silent: the path goes back");
}

/* the lanes' set-ups of a training and the status bytes the source reads */
static void test_lanes(void)
{
	const uint8_t *st = &dpcd[DPCD_LANE0_1_STATUS];

	start(1000u);
	src_link();
	run(1u);
	swing = 0u;
	src_pattern(DPCD_TPS1);
	run(2u);
	EXPECT(n_cr == 0u && st[0] == 0u && st[1] == 0u, "swing 0: no set-up (%u), no lane done",
	       n_cr);
	EXPECT(st[4] == 0x22u && st[5] == 0x22u, "swing 0: level 2 asked (%02X %02X)", st[4],
	       st[5]);
	swing = 2u;
	memset(&dpcd[DPCD_TRAINING_LANE0_SET], swing, DPCD_LANES_MAX);
	src_drive();
	run(1u);
	EXPECT(n_cr == 1u && cr_rate == DPCD_LINK_BW_5_4 && cr_lane_count == 4u,
	       "swing 2: one set-up for the link setting (%u, %02X x%u)", n_cr, cr_rate,
	       cr_lane_count);
	EXPECT(st[0] == 0x11u && st[1] == 0x11u, "swing 2: every clock (%02X %02X)", st[0], st[1]);
	run(5u);
	EXPECT(n_cr == 1u, "no write, no set-up (%u)", n_cr);
	src_pattern(DPCD_TPS2);
	run(1u);
	/* 0x204 = 81 (updated + aligned), 0x205 = 00 until the pattern ends, as the factory */
	EXPECT(n_eq == 1u && st[0] == 0x77u && st[1] == 0x77u && st[2] == 0x81u && st[3] == 0u,
	       "pattern 2: one set-up (%u), done (%02X %02X %02X %02X)", n_eq, st[0], st[1], st[2],
	       st[3]);
	/* the source has ended the pattern, its write is not taken yet: the answer stands */
	clock_on = false;
	run(3u);
	EXPECT(st[0] == 0x77u, "pattern 2: checked once per write (%02X)", st[0]);
	src_pattern(0u);
	run(2u);
	EXPECT(st[0] == 0x77u && st[2] == 0x81u && st[3] == 0x01u,
	       "end: aligned, in sync (%02X %02X %02X)", st[0], st[2], st[3]);
	EXPECT(n_replies == 0u, "AUX replies off in every set-up and check (%u)", n_replies);
	EXPECT((regs[DPRX_AUX_MODE_REG] & DPRX_AUX_MODE_DP_AUX_AUTO_EN_MASK) != 0u, "%s",
	       "AUX replies on after it");
}

/* one attribute word of the source, most significant byte first */
static void src_word(uint16_t hi_reg, uint16_t v)
{
	msa_src[hi_reg - DPRX_MSA_MISC0_REG] = (uint8_t)(v >> 8);
	msa_src[hi_reg + 1u - DPRX_MSA_MISC0_REG] = (uint8_t)v;
}

/* passes for a description: READ_N reads and one more for a read that saw two of them */
#define READS_MS (READ_MS * (READ_N + 1u))

/* 1920x1080 (CTA-861 VIC 16), 8-bit RGB, M and N left alone */
static void src_1080p_sizes(void)
{
	msa_src[0] = 0x20u; /* MISC0: 8 bits per component, RGB */
	src_word(DPRX_MSA_HTOTAL_HI_REG, 2200u);
	src_word(DPRX_MSA_HSTART_HI_REG, 192u);
	src_word(DPRX_MSA_HWIDTH_HI_REG, 1920u);
	src_word(DPRX_MSA_HSYNC_HI_REG, 44u);
	src_word(DPRX_MSA_VTOTAL_EVEN_HI_REG, 1125u);
	src_word(DPRX_MSA_VTOTAL_ODD_HI_REG, 1125u);
	src_word(DPRX_MSA_VSTART_HI_REG, 41u);
	src_word(DPRX_MSA_VHEIGHT_HI_REG, 1080u);
	src_word(DPRX_MSA_VSYNC_HI_REG, 5u);
}

/* the same with M / N = 148.5 MHz / 540 MHz x 32768 (HBR2), N = 0x008000 */
static void src_1080p(void)
{
	src_1080p_sizes();
	src_word(DPRX_MSA_MVID_MID_REG, 9011u);
	src_word(DPRX_MSA_NVID_MID_REG, 0x8000u);
}

/*
 * A trained link with a 1920x1080 stream at 148.5 MHz (CTA-861 VIC 16), 8-bit RGB: the attributes
 * are taken only after a pop-up write, which Silma makes before each of its reads
 * (without it every byte read 0 and the stream was refused).
 */
static void test_stream_popup(void)
{
	const struct dprx_mode XDATA *m;
	uint8_t i;

	start(1000u);
	src_link();
	run(1u);
	src_pattern(DPCD_TP_1);
	run(2u);
	src_pattern(DPCD_TP_2);
	run(2u);
	src_pattern(0u);
	run(2u);
	EXPECT(path_dp() && in_dp_status() == IN_ST_LOCKED, "%s", "stream: trained");
	/* video on before the first attributes: no description, no refusal */
	regs[DPRX_VBID_REG] = 0u;
	m = dprx_mode();
	i = m->gen;
	run(DP_HOLD_MS * 2u);
	EXPECT(m->state == DPRX_MODE_NO_VIDEO && m->why == DP_MSA_ZERO && m->gen == i,
	       "attributes 0: no video yet (state %u why %u gen %u)", m->state, m->why, m->gen);
	EXPECT(n_lost == 0u && path_dp() && in_dp_status() == IN_ST_LOCKED, "%s",
	       "attributes 0: the input service hears nothing, the link stays");
	src_1080p_sizes();
	run(READS_MS);
	EXPECT(m->state == DPRX_MODE_NO_VIDEO && m->why == DP_MSA_ZERO && n_lost == 0u, "%s",
	       "sizes there, M and N still 0: no video yet");
	/* M / N = 148.5 MHz / 540 MHz x 32768 (HBR2), N = 0x008000 */
	src_word(DPRX_MSA_MVID_MID_REG, 9011u);
	src_word(DPRX_MSA_NVID_MID_REG, 0x8000u);
	run(READS_MS);
	EXPECT(m->state == DPRX_MODE_OK && m->why == DP_MSA_OK,
	       "stream: attributes taken after the pop-up (state %u why %u)", m->state, m->why);
	EXPECT(m->msa.h_total == 2200u && m->msa.h_active == 1920u && m->msa.v_total == 1125u &&
		       m->msa.v_active == 1080u && m->msa.mvid == 9011u && m->msa.nvid == 0x8000u,
	       "stream: the source's values (%u x %u, %u x %u, M %lu N %lu)", m->msa.h_total,
	       m->msa.v_total, m->msa.h_active, m->msa.v_active, (unsigned long)m->msa.mvid,
	       (unsigned long)m->msa.nvid);
	EXPECT(n_popups >= READ_N, "stream: a pop-up before each of the reads (%u)", n_popups);
	EXPECT(regs[DPRX_MSA_CTRL_REG] == (uint8_t)(MSA_POPUP & 0x1Fu),
	       "stream: the factory's byte, the error check and M / N clear kept (%02X)",
	       regs[DPRX_MSA_CTRL_REG]);
}

/* a whole training, no stream yet */
static void link_up(void)
{
	src_link();
	run(1u);
	src_pattern(DPCD_TP_1);
	run(2u);
	src_pattern(DPCD_TP_2);
	run(2u);
	src_pattern(0u);
	run(2u);
}

/* a trained link with the 1920x1080 stream accepted; returns the record's change count */
static uint8_t stream_up(void)
{
	start(1000u);
	link_up();
	src_1080p();
	regs[DPRX_VBID_REG] = 0u;
	run(READS_MS);
	EXPECT(dprx_mode()->state == DPRX_MODE_OK, "stream up (state %u why %u)",
	       dprx_mode()->state, dprx_mode()->why);
	return dprx_mode()->gen;
}

static void test_stream_faults(void)
{
	const struct dprx_mode XDATA *m = dprx_mode();
	uint32_t khz;
	uint8_t gen;
	unsigned int i;

	/* one agreeing read is no description, three are */
	start(1000u);
	link_up();
	src_1080p();
	regs[DPRX_VBID_REG] = 0u;
	run(READ_MS * (READ_N - 1u));
	EXPECT(m->state == DPRX_MODE_NO_VIDEO, "two reads: nothing yet (state %u)", m->state);
	run(READ_MS);
	EXPECT(m->state == DPRX_MODE_OK, "the third read: accepted (state %u)", m->state);

	/* single wrong VB-ID reads, as the laptop's lane gave them */
	gen = stream_up();
	n_lost = 0u;
	for (i = 0u; i < 40u; i++) {
		regs[DPRX_VBID_REG] = DPRX_VBID_NO_VIDEO_MASK;
		run(1u + i % 3u);
		regs[DPRX_VBID_REG] = 0u;
		run(100u);
	}
	EXPECT(m->state == DPRX_MODE_OK && m->gen == gen && n_lost == 0u,
	       "single no video reads: held (state %u gen %u, was %u)", m->state, m->gen, gen);

	/* a "no video" that stands ends the stream, not before its time, and the next one counts */
	regs[DPRX_VBID_REG] = DPRX_VBID_NO_VIDEO_MASK;
	run(NO_VIDEO_MS - 1u);
	EXPECT(m->state == DPRX_MODE_OK, "%s", "no video: held before NO_VIDEO_MS");
	run(1u);
	EXPECT(m->state == DPRX_MODE_NO_VIDEO && m->gen == (uint8_t)(gen + 1u), "%s",
	       "no video for NO_VIDEO_MS: the stream ends");
	regs[DPRX_VBID_REG] = 0u;
	run(READS_MS);
	EXPECT(m->state == DPRX_MODE_OK && m->gen == (uint8_t)(gen + 2u), "%s",
	       "the same stream again: a new picture");

	/* wrong M middle bytes at every second frame, then M and N 0: the picture stays */
	gen = stream_up();
	khz = m->t.pixel_khz;
	for (i = 0u; i < 60u; i++) {
		src_word(DPRX_MSA_MVID_MID_REG, (uint16_t)(9011u + ((i & 1u) << 8)));
		run(17u);
	}
	src_word(DPRX_MSA_MVID_MID_REG, 0u);
	src_word(DPRX_MSA_NVID_MID_REG, 0u);
	run(READS_MS * 2u);
	EXPECT(m->state == DPRX_MODE_OK && m->gen == gen && m->t.pixel_khz == khz &&
		       m->msa.mvid == 9011u && m->msa.nvid == 0x8000u,
	       "wrong M and N: held, %lu kHz (state %u gen %u M %lu N %lu)", (unsigned long)khz,
	       m->state, m->gen, (unsigned long)m->msa.mvid, (unsigned long)m->msa.nvid);
	memset(msa_src, 0, sizeof(msa_src));
	run(READS_MS * 2u);
	EXPECT(m->state == DPRX_MODE_OK && m->gen == gen && m->msa.h_total == 2200u, "%s",
	       "no description at all: held");

	/* a wrong M three times in a row is taken, and corrected by five right ones */
	start(1000u);
	link_up();
	src_1080p();
	src_word(DPRX_MSA_MVID_MID_REG, 9011u + 256u);
	regs[DPRX_VBID_REG] = 0u;
	run(READS_MS);
	gen = m->gen;
	EXPECT(m->state == DPRX_MODE_OK && m->msa.mvid == 9011u + 256u, "%s", "a wrong M taken");
	src_word(DPRX_MSA_MVID_MID_REG, 9011u);
	run(READ_MS * (READ_SHOWN - 1u));
	EXPECT(m->gen == gen, "%s", "right M: not before READ_SHOWN reads");
	run(READ_MS * 2u);
	EXPECT(m->state == DPRX_MODE_OK && m->gen == (uint8_t)(gen + 1u) && m->msa.mvid == 9011u &&
		       m->t.pixel_khz == khz,
	       "right M: corrected once, %lu kHz", (unsigned long)m->t.pixel_khz);

	/* a source with its own pixel clock: M moves by a few steps from frame to frame */
	start(1000u);
	link_up();
	src_1080p();
	regs[DPRX_VBID_REG] = 0u;
	for (i = 0u; i < 6u; i++) {
		src_word(DPRX_MSA_MVID_MID_REG, (uint16_t)(8958u + (i * 5u) % 8u));
		run(16u);
	}
	EXPECT(m->state == DPRX_MODE_OK, "M over a middle byte step, 7 apart: accepted (state %u)",
	       m->state);

	/* another mode is a new picture, once */
	gen = m->gen;
	src_word(DPRX_MSA_VTOTAL_EVEN_HI_REG, 1130u);
	src_word(DPRX_MSA_VTOTAL_ODD_HI_REG, 1130u);
	run(READS_MS * 3u);
	EXPECT(m->state == DPRX_MODE_OK && m->gen == (uint8_t)(gen + 1u) && m->msa.v_total == 1130u,
	       "another total: one new picture (gen %u, was %u)", m->gen, gen);
	/* the odd field's total of a progressive stream is changing junk */
	for (i = 0u; i < 20u; i++) {
		src_word(DPRX_MSA_VTOTAL_ODD_HI_REG, (uint16_t)(i * 1637u));
		run(READ_MS / 2u + 7u);
	}
	run(READS_MS * 3u);
	EXPECT(m->state == DPRX_MODE_OK && m->gen == (uint8_t)(gen + 1u),
	       "junk in the odd field's total: no new picture (gen %u, was %u)", m->gen, gen);
	msa_src[0] = 0x40u; /* MISC0: 10 bits per component */
	run(READS_MS * 3u);
	EXPECT(m->gen == (uint8_t)(gen + 2u) && m->msa.misc0 == 0x40u, "%s",
	       "another depth: one new picture");
}

/* the cable out: the lanes' alignment flag and the VB-ID stay as they were */
static void test_unplug(void)
{
	(void)stream_up();
	EXPECT(path_dp() && in_dp_status() == IN_ST_VIDEO, "%s", "unplug: the picture was up");
	n_lost = 0u;
	n_irq = 0u;
	tc_st = TYPEC_DETACHED;
	run(2u);
	EXPECT(!path_dp() && in_dp_status() == IN_ST_NONE && n_irq == 0u,
	       "unplug: no link, path HDMI, no interrupt (status %u, %u)", in_dp_status(), n_irq);
	run(DP_HOLD_MS + 10u);
	EXPECT(n_lost != 0u && !path_dp(), "unplug: told to the input service (%u)", n_lost);
	/* in again: a new training takes the path */
	tc_st = TYPEC_ATTACHED;
	src_link();
	run(1u);
	src_pattern(DPCD_TP_1);
	run(2u);
	src_pattern(DPCD_TP_2);
	run(2u);
	src_pattern(0u);
	run(READS_MS);
	EXPECT(path_dp() && in_dp_status() == IN_ST_VIDEO, "in again: the stream (status %u)",
	       in_dp_status());
}

int main(void)
{
	test_stream_popup();
	test_stream_faults();
	test_unplug();
	test_lanes();
	test_silent();
	test_counts_from_write();
	test_goes_on();
	test_held();
	return expect_summary("test_dp_path");
}
