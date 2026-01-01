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
#include <stdlib.h>
#include <string.h>

/* ---- the register model: REG8(a) is an lvalue in the model (hal/reg.h takes ours) */
static uint8_t regs[0x10000];
static uint8_t dpcd[0x10000];
static uint16_t dpcd_at;
static uint8_t wr_flags;   /* the source's writes since the firmware cleared them */
static uint8_t flags_cell; /* the byte of the running access */
static bool flags_read;    /* the flags were read non-zero: the next access is the clear */
static bool clock_on;      /* the source drives a pattern on the lanes */

static bool track_locked = true; /* the stream clock follows the source */
static uint8_t fifo_faults;      /* the video FIFO's flags after a clear */

static volatile uint8_t *model(uint16_t a);
static void popup(void);
static volatile uint8_t *sdp_flags(void);
#define REG8(a) (*model((uint16_t)(a)))

#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"
/* kernel/kshared.h declares SDCC bit variables the host compiler has no type for (unused here) */
#define SILMA_KERNEL_KSHARED_H
/* the DP build's declarations of svc/svc.h (also for the style gate's cppcheck, which has no -D) */
#define SILMA_DP 1

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#include "ip/dp_rx/dp_rx.c"
#include "ip/dp_rx/dp_caps.c"
#include "ip/dp_rx/dp_stream.c"
#include "ip/dp_rx/sclk_pll.c"
#include "ip/dp_rx/in_dp.c"
#include "ip/ddc/ddc_dp.c"
#include "board.h" /* board_edid */
#include "svc/svc_dp.c"
#include "ip/dp_rx/dp_sdp.c"
#include "svc/svc_dp_hdr.c"

/*
 * An interlaced source: the field bit and the receiver's count change together, at each vertical
 * blank mark; a pop-up write takes the length of the last field to the registers. Fields of N and N
 * + 1 lines, or both of N. Made up from the register meanings, not a
 * measurement.
 */
#define FIELD_CK 440000ul /* 27 MHz clocks of the shorter field, about: 562 lines of 1080i60 */
static struct {
	bool on;
	uint8_t bits[2]; /* the field bit after the shorter and the longer field */
	uint32_t line;   /* 27 MHz clocks of a line, what the longer field has more; 0 = equal */
	uint32_t late;   /* clocks a pass reads the registers later than the tick says */
} ilace;
static uint16_t now;

/* 1 = the last field that ended was the longer one */
static uint8_t ilace_long(void)
{
	uint32_t ck = (uint32_t)now * 27000ul + ilace.late;

	return (uint8_t)(ck % (2u * FIELD_CK + ilace.line) >= FIELD_CK);
}

static void ilace_reg(uint16_t a)
{
	uint32_t len;

	if (a == DPRX_VBID_REG) {
		regs[a] = (uint8_t)(DPRX_VBID_INTERLACE_MD_MASK | ilace.bits[ilace_long()]);
		return;
	}
	if ((regs[DPRX_FIELD_MEAS_HI_REG] & 0x80u) == 0u) {
		regs[DPRX_FIELD_MEAS_HI_REG] = 0u;
		return;
	}
	if ((regs[DPRX_FIELD_MEAS_HI_REG] & DPRX_FIELD_MEAS_HI_MEAS_POPUP_MASK) != 0u) {
		len = FIELD_CK + (ilace_long() != 0u ? ilace.line : 0u);
		regs[DPRX_FIELD_MEAS_MID_REG] = (uint8_t)(len >> 8);
		regs[DPRX_FIELD_MEAS_LO_REG] = (uint8_t)len;
	}
	regs[DPRX_FIELD_MEAS_HI_REG] = 0xC0u;
}

static unsigned int n_vsc_reset; /* accesses of the packet registers' reset */
static uint8_t sdp_mem[0x100];   /* the packet memory behind its address and data port */

static volatile uint8_t *model(uint16_t a)
{
	if (ilace.on &&
	    (a == DPRX_VBID_REG || (a >= DPRX_FIELD_MEAS_HI_REG && a <= DPRX_FIELD_MEAS_LO_REG)))
		ilace_reg(a);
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
	case DPRX_SCLK_TRACK_LOCK_REG: /* not locked: write 1 clears it, a clock out of lock sets it
					*/
		if (track_locked)
			regs[a] &= (uint8_t)~DPRX_SCLK_TRACK_LOCK_SCLKG_VS_NLOCK_MASK;
		else
			regs[a] |= DPRX_SCLK_TRACK_LOCK_SCLKG_VS_NLOCK_MASK;
		return &regs[a];
	case DPRX_PIXGEN_FIFO_REG:
		regs[a] = fifo_faults;
		return &regs[a];
	case DPRX_DPCD_DATA_REG:
		return &dpcd[(uint16_t)(((uint16_t)regs[DPRX_DPCD_ADDR_MID_REG] << 8) +
					regs[DPRX_DPCD_ADDR_LO_REG] + dpcd_at++)];
	case DPRX_SDP_DATA_REG:
		return &sdp_mem[regs[DPRX_SDP_ADDR_REG]];
	case DPRX_SDP_FLAGS_REG:
		return sdp_flags();
	case DPRX_SDP_RESET_REG:
		n_vsc_reset++;
		regs[DPRX_VSC_FORMAT_REG] = 0u;
		regs[DPRX_VSC_DEPTH_REG] = 0u;
		return &regs[a];
	default:
		if (a >= DPRX_MSA_MISC0_REG && a <= DPRX_MSA_NVID_LO_REG)
			popup();
		return &regs[a];
	}
}

/*
 * The packet slot 0: a packet of the slot's type goes to the memory and sets the received flag
 * while the slot is stored. The access after a flag read as 1 is the clear (write 1), as the
 * DPCD write flags above.
 */
static bool sdp_rcv;  /* the received flag */
static bool sdp_read; /* it was read as 1 */
static uint8_t sdp_cell;

static volatile uint8_t *sdp_flags(void)
{
	if (sdp_read) {
		sdp_read = false;
		sdp_rcv = false;
	} else {
		sdp_read = sdp_rcv;
	}
	sdp_cell = sdp_read ? DPRX_SDP_FLAGS_RCV0_MASK : 0u;
	return &sdp_cell;
}

/* one DRM InfoFrame of the source: @eotf 0 SDR, 2 PQ, 3 HLG */
static void sdp_drm(uint8_t version, uint8_t len, uint8_t eotf)
{
	if (regs[DPRX_SDP_SLOT0_TYPE_REG] != 0x87u || (regs[DPRX_SDP_STORE_REG] & 0x10u) == 0u)
		return;
	sdp_mem[0x21] = version;
	sdp_mem[0x22] = len;
	sdp_mem[0x23] = eotf;
	sdp_rcv = true;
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

static unsigned int n_again; /* second adaptations */
static bool misaligned;      /* the alignment is not there */

void dp_lane_again(void)
{
	n_again++;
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

static unsigned int n_look; /* looks at the lanes of a link */

bool dp_lane_alive(void)
{
	n_look++;
	return lanes_locked() != 0u && !misaligned;
}

void hal_delay_5us(uint8_t n)
{
	(void)n;
}

/* ---- the capture front: how often it was set up for the DP receiver */
static unsigned int n_cap_dp;

void measure_input_dp(void)
{
	n_cap_dp++;
}

/* the on-line measure: 0 stopped, 1 set for the stream, 2 running */
static uint8_t watch;
static uint32_t watch_frame;
static uint8_t watch_vary; /* its V total may change */

void measure_watch_dp(const struct video_timing XDATA *t, uint8_t vary)
{
	watch = 1u;
	watch_vary = vary;
	watch_frame = (uint32_t)t->h_period * t->v_period;
}

void measure_watch_dp_go(void)
{
	if (watch == 1u)
		watch = 2u;
}

/* ---- the rest of the image */
struct svc_in_timing XDATA svc_in_dp;
/* a capability stream: the count, address 0x00000, revision 1.2, HBR2, 4 lanes; its end */
const uint8_t CODE board_dpcd_caps[] = { 3u, 0u, 0u, 0u, 0x12u, 0x14u, 0xC4u, 0u };
const uint8_t SEQ_CODE seq_dp_aux_setup[1];
const uint8_t SEQ_CODE seq_dp_aux_on[1];

static unsigned int n_lost;
static uint8_t retrain;  /* svc_input_dp_retrain() answers 1 once */
static uint8_t hpd_wait; /* passes until the last HPD level reached the source */
static bool hpd_high;
static unsigned int n_low; /* HPD lows told */

uint16_t k_now16(void)
{
	return now;
}

void st_set_error(uint8_t bit)
{
	(void)bit;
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

static unsigned int n_pic; /* EV_SET_PICTURE posts */

/* the look asked of the HDMI receiver at an attach (test_svc_dp.c) */
void k_post(uint8_t svc, uint8_t ev)
{
	if (svc == SVC_SET && ev == EV_SET_PICTURE)
		n_pic++;
}

struct svc_in_timing XDATA svc_in;
static uint8_t set_hdr; /* the setting HDR */
static uint8_t named;   /* the input the OSD names */

static uint8_t no_panel; /* not 0: the image has no usable data of the panel */

uint8_t svc_panel_none(void)
{
	return no_panel;
}

uint8_t svc_set_get(uint8_t id)
{
	return id == SV_HDR ? set_hdr : 0u;
}

uint8_t svc_input_named(void)
{
	return named;
}

void svc_input_pass(void)
{
}

static uint8_t ref_shown;  /* svc_input_dp_refused() answer: the refused card is shown */
static unsigned int n_ref; /* its calls */

uint8_t svc_input_dp_refused(void)
{
	n_ref++;
	if (ref_shown == 0u)
		svc_input_dp(EV_IN_LOST); /* as the input service with an HDMI source */
	return ref_shown;
}

void svc_input_dp(uint8_t ev)
{
	if (ev == EV_IN_LOST)
		n_lost++;
}

void svc_input_dp_plug(void)
{
}

void svc_input_dp_quiet(void)
{
}

uint8_t svc_input_dp_retrain(void)
{
	uint8_t r = retrain;

	retrain = 0u;
	return r;
}

static bool barred; /* the path is held for HDMI at that call (svc/svc_input.c) */
static unsigned int n_deaf;

void svc_input_dp_deaf(void)
{
	n_deaf++;
	if (!barred)
		retrain = 1u;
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
	memset(&dprx_mode, 0, sizeof(dprx_mode));
	memset(&rd, 0, sizeof(rd));
	memset(&strm, 0, sizeof(strm));
	memset(&ilace, 0, sizeof(ilace));
	track_locked = true;
	fifo_faults = 0u;
	n_cap_dp = 0u;
	watch = 0u;
	tc_st = TYPEC_ATTACHED;
	memset(&svc_dp, 0, sizeof(svc_dp));
	memset(regs, 0, sizeof(regs));
	/* reset values nobody has read on this chip: the driver must set the fields it needs */
	regs[DPRX_MADE_VBID_REG] = 0xFFu;
	regs[DPRX_VIDEO_WD_REG] = 0xFFu;
	regs[DPRX_GEN_MODE_REG] = 0xFFu;
	regs[DPRX_SCLK_PLL_RSV_REG] = 0xFFu;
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
	for (i = 0u; i < 4u; i++) { /* ends before DP_TRY_MS: no loss is told */
		src_drive();
		run(DP_PATH_MS - 1u);
		EXPECT(path_dp(), "drive write %u: the time starts again", i);
	}
	src_drive();
	back_in_time("the last drive write");
}

#define LOST_MS (LOOK_MS * LOST_LOOKS)

/* passes of 1 ms until the link has ended, at most LOST_MS of them */
static void gone(const char *what)
{
	uint16_t n = 0u;

	while (in_dp_status() != IN_ST_NONE && n < LOST_MS) {
		run(1u);
		n++;
	}
	EXPECT(in_dp_status() == IN_ST_NONE, "%s: lost after %u ms", what, n);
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
	run(LOST_MS - LOOK_MS);
	EXPECT(in_dp_status() == IN_ST_LOCKED, "%s: a short burst of errors ends no link", what);
	clock_on = true;
	run(LOOK_MS);
	clock_on = false;
	run(LOST_MS - LOOK_MS);
	EXPECT(in_dp_status() == IN_ST_LOCKED, "%s: a second burst is counted anew", what);
	n_irq = 0u;
	gone(what);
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

static void src_power(uint8_t state)
{
	dpcd[DPCD_SET_POWER] = state;
}

/* a trained link ends when its source powers the display down, not when it writes normal power */
static void test_sleep(void)
{
	const uint8_t *st = &dpcd[DPCD_LANE0_1_STATUS];

	start(1000u);
	src_link();
	run(1u);
	src_pattern(DPCD_TP_1);
	run(2u);
	src_pattern(DPCD_TP_2);
	run(2u);
	src_pattern(0u);
	run(100u);
	src_power(DPCD_POWER_D0);
	run(2u);
	EXPECT(in_dp_status() == IN_ST_LOCKED && st[0] == 0x77u && st[1] == 0x77u, "%s",
	       "normal power written again: the link stands");
	n_irq = 0u;
	src_power(2u);
	run(1u);
	EXPECT(st[0] == 0u && st[1] == 0u && (st[2] & DPCD_LANES_ALIGNED) == 0u,
	       "power down: no lane status left (%02X %02X %02X)", st[0], st[1], st[2]);
	src_power(DPCD_POWER_D0);
	run(9u);
	EXPECT(in_dp_status() == IN_ST_NONE && n_irq == 0u, "%s",
	       "the source knows: no HPD interrupt");
	src_link();
	run(1u);
	train("trained again after the power down");
}

/* a link setting and a training that ends in a link, some time ago */
static void link_made(const char *what)
{
	clock_on = true;
	src_link();
	run(1u);
	src_pattern(DPCD_TP_1);
	run(2u);
	src_pattern(DPCD_TP_2);
	run(2u);
	src_pattern(0u);
	run(300u);
	EXPECT(path_dp() && in_dp_status() == IN_ST_LOCKED, "%s: a link", what);
}

/*
 * The lanes of a link go while the source says nothing (cable in, no power down written): the link
 * is looked at every LOOK_MS, ends after LOST_MS, and lanes that come back by themselves make it
 * stand again without a training
 */
static void test_lanes_gone(void)
{
	const uint8_t *st = &dpcd[DPCD_LANE0_1_STATUS];

	start(1000u);
	link_made("lanes gone");
	n_look = 0u;
	run(1000u);
	EXPECT(n_look >= 90u && n_look <= 100u, "a good link: %u looks in 1 s", n_look);
	EXPECT(in_dp_status() == IN_ST_LOCKED, "%s", "a good link stands");
	n_irq = 0u;
	clock_on = false;
	gone("lanes gone");
	EXPECT(st[0] == 0u && st[1] == 0u && n_irq == 1u, "gone: status %02X %02X, told %u", st[0],
	       st[1], n_irq);
	clock_on = true;
	run(LOOK_MS);
	EXPECT(in_dp_status() == IN_ST_LOCKED && st[0] == 0x77u, "back by themselves: %02X", st[0]);
}

/* a source that trained again between two passes read the old status and believes in a link */
static void test_missed(void)
{
	start(1000u);
	link_made("first training");
	n_irq = 0u;
	src_link();
	src_pattern(DPCD_TP_1);
	src_pattern(DPCD_TP_3);
	src_pattern(0u);
	run(1u);
	EXPECT(in_dp_status() == IN_ST_NONE && path_dp() && n_irq == 0u, "%s",
	       "missed training: no link, not told in the same pass");
	run(DP_MISSED_MS - 1u);
	EXPECT(n_irq == 0u, "%s", "missed training: a source may still go on");
	run(DP_PATH_MS / 2u);
	EXPECT(n_irq == 1u && path_dp(), "missed training: told once (%u)", n_irq);
	link_made("trained again after the interrupt");
	EXPECT(n_irq == 1u, "a link that stands is told nothing (%u)", n_irq);

	/* the same setting, its pattern some passes later: no interrupt, also when it fails */
	src_link();
	run(3u);
	src_pattern(DPCD_TP_1);
	run(2u);
	src_pattern(0u);
	run(100u);
	EXPECT(in_dp_status() == IN_ST_NONE && n_irq == 1u,
	       "a training that was seen and failed is told nothing (%u)", n_irq);

	/* put to sleep after a missed training: the source knows */
	link_made("trained once more");
	src_link();
	src_pattern(0u);
	run(1u);
	src_power(2u);
	run(2u);
	src_power(DPCD_POWER_D0);
	run(100u);
	EXPECT(n_irq == 1u, "asleep since: told nothing (%u)", n_irq);
}

/* a link of some time ago whose lanes go: lost and told in the same pass */
static void link_lost(const char *what)
{
	link_made(what);
	n_irq = 0u;
	n_low = 0u;
	n_deaf = 0u;
	clock_on = false;
	gone(what);
	EXPECT(in_dp_status() == IN_ST_NONE && n_irq == 1u && n_low == 0u, "%s: lost, told", what);
}

/* a source that does not hear the interrupt trains at an HPD low; one that trains gets none */
static void test_deaf(void)
{
	unsigned int i;

	start(1000u);
	link_lost("deaf source");
	run(DP_DEAF_MS - 1u);
	EXPECT(n_irq == 1u && n_low == 0u && hpd_high, "deaf: only the interrupt so far (%u %u)",
	       n_irq, n_low);
	run(1u);
	EXPECT(n_low == 1u && !hpd_high, "deaf: HPD low (%u)", n_low);
	run(DP_HPD_LOW_MS + 10u);
	EXPECT(hpd_high, "%s", "deaf: and high again");
	run(10000u);
	EXPECT(n_irq == 1u && n_low == 1u, "deaf: once per lost link (%u %u)", n_irq, n_low);
	link_lost("deaf source, its next loss");
	run(DP_DEAF_MS);
	EXPECT(n_irq == 1u && n_low == 1u, "deaf: the next loss counts anew (%u %u)", n_irq, n_low);

	/* trained at the interrupt, some ms before the time ends */
	start(1000u);
	link_lost("late answer");
	run(DP_DEAF_MS - 100u);
	link_made("late answer");
	run(10000u);
	EXPECT(n_irq == 1u && n_low == 0u, "late answer: no HPD low (%u %u)", n_irq, n_low);

	/* a training that was seen and failed: the source has heard */
	start(1000u);
	link_lost("failed training");
	run(100u);
	src_link();
	run(1u);
	src_pattern(DPCD_TP_1);
	run(2u);
	src_pattern(0u);
	run(10000u);
	EXPECT(n_low == 0u, "failed training: no HPD low (%u)", n_low);

	/* link settings alone: the time counts from the last one */
	start(1000u);
	link_lost("settings alone");
	for (i = 0u; i < 5u; i++) {
		run(DP_DEAF_MS - 100u);
		dpcd[DPCD_LINK_BW_SET] = 0x1Eu; /* a rate the receiver did not offer */
		wr_flags |= DPRX_DPCD_WR_FLAG_WR100_101_INT_MASK;
	}
	EXPECT(n_low == 0u, "settings alone: the source still writes (%u)", n_low);
	run(DP_DEAF_MS + 1u);
	EXPECT(n_low == 1u, "settings alone: HPD low after the last (%u)", n_low);

	/* the display put to sleep, the cable out, a new training asked meanwhile: none more */
	start(1000u);
	link_lost("asleep");
	run(300u);
	src_power(2u);
	run(5u);
	src_power(DPCD_POWER_D0);
	run(10000u);
	EXPECT(n_irq == 1u && n_low == 0u, "asleep: no HPD low (%u %u)", n_irq, n_low);

	start(1000u);
	link_lost("cable out");
	run(300u);
	tc_st = TYPEC_DETACHED;
	run(50u);
	tc_st = TYPEC_ATTACHED;
	run(10000u);
	EXPECT(n_irq == 1u && n_low == 0u, "cable out: no HPD low (%u %u)", n_irq, n_low);

	start(1000u);
	link_lost("a pulse of another cause");
	run(300u);
	retrain = 1u;
	run(10000u);
	EXPECT(n_low == 1u, "a pulse of another cause: no second one (%u)", n_low);

	/* the HDMI input took the place: the input service says no */
	start(1000u);
	link_lost("barred");
	barred = true;
	run(10000u);
	barred = false;
	EXPECT(n_deaf == 1u && n_low == 0u, "barred: asked once, no HPD low (%u %u)", n_deaf,
	       n_low);

	/* over the tick's wrap */
	start((uint16_t)(0xFFFFu - 700u));
	link_lost("wrap");
	run(DP_DEAF_MS - 1u);
	EXPECT(n_low == 0u, "wrap: not early (%u)", n_low);
	run(1u);
	EXPECT(n_low == 1u, "wrap: HPD low (%u)", n_low);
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
	/* the lanes are not judged before their second adaptation */
	n_again = 0u;
	misaligned = true;
	run(AGAIN_MS - 5u);
	EXPECT(n_again == 0u && st[2] == 0x81u,
	       "not adapted again yet (%u), the link stands (%02X)", n_again, st[2]);
	run(6u);
	misaligned = false;
	run(100u);
	EXPECT(n_again == 1u && st[2] == 0x81u, "adapted again once (%u), the link stands (%02X)",
	       n_again, st[2]);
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
/* and its set-up: the looks of STEP_FAST to STEP_CHECK, a pass each beside them */
#define SETUP_MS (STEP_MS * STEP_CHECK + STEP_CHECK)
#define UP_MS    (READS_MS + SETUP_MS)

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
	m = &dprx_mode;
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
	run(UP_MS);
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
	run(UP_MS);
	EXPECT(dprx_mode.state == DPRX_MODE_OK, "stream up (state %u why %u)", dprx_mode.state,
	       dprx_mode.why);
	return dprx_mode.gen;
}

#if HDMIRX_DEEP_IMAGE
/*
 * design:hdmi-deep: the HDMI input makes its pixel clock by the same generator while the receive
 * path is its own. A stream is not set up then, a running one starts again when the path is back,
 * and a DP loss leaves that input's PLL alone
 */
static void test_stream_deep(void)
{
	const uint8_t tmds = reg_fval(DPRX_SCLK_CTRL_SCLKG_PLL_IN_SEL, SCLK_IN_TMDS);

	test_stream_popup();
	EXPECT((regs[DPRX_SCLK_CTRL_REG] & DPRX_SCLK_CTRL_SCLKG_PLL_IN_SEL_MASK) ==
		       reg_fval(DPRX_SCLK_CTRL_SCLKG_PLL_IN_SEL, SCLK_IN_LINK),
	       "%s", "a stream: the link clock");
	regs[SYS_RXPATH_SEL_REG] |= SYS_RXPATH_SEL_HDMI_MASK;
	regs[DPRX_SCLK_CTRL_REG] = tmds;
	regs[DPRX_SCLK_PLL_PWR_REG] = 0u;
	dprx_stream_poll();
	EXPECT(regs[DPRX_SCLK_CTRL_REG] == tmds && regs[DPRX_SCLK_PLL_PWR_REG] == 0u, "%s",
	       "path HDMI, deep colour: the generator is left alone");
	dprx_stream_drop();
	EXPECT(regs[DPRX_SCLK_PLL_PWR_REG] == 0u, "%s", "a DP loss: the PLL stays up");

	test_stream_popup();
	regs[DPRX_SCLK_CTRL_REG] = tmds; /* the path went and is back */
	run(UP_MS + READS_MS);
	EXPECT((regs[DPRX_SCLK_CTRL_REG] & DPRX_SCLK_CTRL_SCLKG_PLL_IN_SEL_MASK) ==
			       reg_fval(DPRX_SCLK_CTRL_SCLKG_PLL_IN_SEL, SCLK_IN_LINK) &&
		       dprx_mode.state == DPRX_MODE_OK,
	       "path back: the stream has its clock again (state %u)", dprx_mode.state);
	dprx_stream_drop();
	EXPECT(regs[DPRX_SCLK_PLL_PWR_REG] != 0u, "%s", "a DP loss: its own PLL goes down");
}
#endif

static void test_stream_faults(void)
{
	/*
	 * MISC0 of a format, the generator's code, the picture's conversions,
	 * a longer V delay than the first
	 */
	static const struct {
		uint8_t misc0, code, fmt, longer;
	} fmts[] = {
		{ 0x28u, 0x01u, COLOUR_CSC_EXPAND, 0u },
		{ 0x2Cu, 0x11u, COLOUR_CSC_EXPAND | COLOUR_CSC_YCC_601, 0u },
		{ 0x3Cu, 0x11u, COLOUR_CSC_EXPAND | COLOUR_CSC_YCC_709, 0u },
		{ 0x34u, 0x11u, COLOUR_CSC_EXPAND | COLOUR_CSC_YCC_709, 0u }, /* xvYCC */
		{ 0x2Au, 0x09u, COLOUR_CSC_EXPAND | COLOUR_CSC_YCC_601 | COLOUR_CSC_HALF, 1u },
		{ 0x5Au, 0x0Au, COLOUR_CSC_EXPAND | COLOUR_CSC_YCC_709 | COLOUR_CSC_HALF, 1u },
	};
	uint16_t dly8 = 0u;
	uint16_t dly;
	struct policy_in XDATA p;
	struct mode_decision XDATA d;
	const struct dprx_mode XDATA *m = &dprx_mode;
	uint32_t khz;
	uint8_t gen;
	unsigned int i;

	/* one agreeing read is no description, three are */
	start(1000u);
	link_up();
	src_1080p();
	regs[DPRX_VBID_REG] = 0u;
	run(READ_MS * (READ_N - 1u));
	EXPECT(strm.step == STEP_OFF, "two reads: nothing yet (step %u)", strm.step);
	run(READ_MS);
	EXPECT(m->state == DPRX_MODE_NO_VIDEO && strm.step == STEP_FAST,
	       "the third read: accepted, no picture yet (state %u step %u)", m->state, strm.step);
	run(SETUP_MS);
	EXPECT(m->state == DPRX_MODE_OK, "its picture is out (state %u)", m->state);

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
	run(UP_MS);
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
	run(UP_MS);
	gen = m->gen;
	EXPECT(m->state == DPRX_MODE_OK && m->msa.mvid == 9011u + 256u, "%s", "a wrong M taken");
	src_word(DPRX_MSA_MVID_MID_REG, 9011u);
	run(READ_MS * (READ_SHOWN - 1u));
	EXPECT(m->gen == gen, "%s", "right M: not before READ_SHOWN reads");
	run(READ_MS * 2u + SETUP_MS);
	EXPECT(m->state == DPRX_MODE_OK && m->gen == (uint8_t)(gen + 2u) && m->msa.mvid == 9011u &&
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
	run(SETUP_MS);
	EXPECT(m->state == DPRX_MODE_OK, "M over a middle byte step, 7 apart: accepted (state %u)",
	       m->state);

	/* another mode is a new picture, once: the old one ends, the new one comes */
	gen = m->gen;
	src_word(DPRX_MSA_VTOTAL_EVEN_HI_REG, 1130u);
	src_word(DPRX_MSA_VTOTAL_ODD_HI_REG, 1130u);
	run(READS_MS * 2u + SETUP_MS);
	EXPECT(m->state == DPRX_MODE_OK && m->gen == (uint8_t)(gen + 2u) && m->msa.v_total == 1130u,
	       "another total: one new picture (gen %u, was %u)", m->gen, gen);
	/* the odd field's total of a progressive stream is changing junk */
	for (i = 0u; i < 20u; i++) {
		src_word(DPRX_MSA_VTOTAL_ODD_HI_REG, (uint16_t)(i * 1637u));
		run(READ_MS / 2u + 7u);
	}
	run(READS_MS * 3u);
	EXPECT(m->state == DPRX_MODE_OK && m->gen == (uint8_t)(gen + 2u),
	       "junk in the odd field's total: no new picture (gen %u, was %u)", m->gen, gen);
	/* another colour depth is a new picture with the generator's code of it */
	for (i = 0u; i < 5u; i++) {
		gen = m->gen;
		msa_src[0] = (uint8_t)(((i + 2u) % 5u) << 5u); /* MISC0: 10, 12, 16, 6, 8 bits */
		run(READS_MS * 2u + SETUP_MS);
		EXPECT(m->gen == (uint8_t)(gen + 2u) && m->state == DPRX_MODE_OK &&
			       strm.step == STEP_ON &&
			       regs[DPRX_PIXGEN_CTRL_REG] == (i + 2u) % 5u &&
			       in_dp_policy_in(&p, &d) == E_OK,
		       "MISC0 %02X: one new picture (gen %u, was %u, step %u, code %02X)",
		       msa_src[0], m->gen, gen, strm.step, regs[DPRX_PIXGEN_CTRL_REG]);
		/* 10, 12 and 16 bits: the line buffer keeps ten */
		EXPECT(in_dp_deep() == (i < 3u), "MISC0 %02X: deep", msa_src[0]);
	}
	EXPECT(in_dp_fmt() == 0u, "%s", "full-range RGB without the range bit");
	/* the format bits: a new picture each, with the generator's code and the conversions */
	for (i = 0u; i < ARRAY_SIZE(fmts); i++) {
		gen = m->gen;
		msa_src[0] = fmts[i].misc0;
		run(READS_MS * 2u + SETUP_MS);
		EXPECT(m->gen == (uint8_t)(gen + 2u) && m->state == DPRX_MODE_OK &&
			       strm.step == STEP_ON && regs[DPRX_PIXGEN_CTRL_REG] == fmts[i].code &&
			       in_dp_fmt() == fmts[i].fmt && in_dp_policy_in(&p, &d) == E_OK,
		       "MISC0 %02X: a picture (step %u, code %02X, conversions %02X)",
		       fmts[i].misc0, strm.step, regs[DPRX_PIXGEN_CTRL_REG], in_dp_fmt());
		dly = U16(regs[DPRX_GEN_VSDLY_EVEN_MID_REG], regs[DPRX_GEN_VSDLY_EVEN_LO_REG]);
		if (i == 0u)
			dly8 = dly;
		else
			EXPECT((dly > dly8) == (fmts[i].longer != 0u), "MISC0 %02X: V delay %u, %u",
			       fmts[i].misc0, dly, dly8);
	}
	/* one component only: described for the policy, no picture made */
	gen = m->gen;
	msa_src[0] = 0x20u;
	msa_src[1] = 0x80u;
	run(READS_MS * 3u);
	EXPECT(m->gen == (uint8_t)(gen + 2u) && strm.step == STEP_DARK && in_dp_fmt() == 0u &&
		       in_dp_policy_in(&p, &d) == E_FMT_CS,
	       "Y only: refused by its format (gen %u, was %u, step %u)", m->gen, gen, strm.step);
	/* the reserved format code: no description that adds up */
	msa_src[0] = 0x26u;
	msa_src[1] = 0u;
	run(READS_MS * 3u);
	EXPECT(m->state == DPRX_MODE_BAD && in_dp_policy_in(&p, &d) == E_POLICY, "%s",
	       "the reserved format: refused");
}

/* blankings at the edge of the made timing, and a line longer than it has */
static void test_stream_edges(void)
{
	struct policy_in XDATA p;
	struct mode_decision XDATA d;
	struct video_timing XDATA t;

	(void)stream_up();
	EXPECT(!in_dp_refused(&t), "%s", "an accepted stream is no refused one");
	/* 4 blank lines: a sync of 1 line, the frame 2 lines after its start */
	src_word(DPRX_MSA_VSTART_HI_REG, 3u);
	src_word(DPRX_MSA_VSYNC_HI_REG, 1u);
	src_word(DPRX_MSA_VTOTAL_EVEN_HI_REG, 1084u);
	run(READS_MS * 2u + SETUP_MS);
	EXPECT(dprx_mode.state == DPRX_MODE_OK && strm.step == STEP_ON &&
		       regs[DPRX_GEN_VSTART_LO_REG] == 2u && regs[DPRX_GEN_VSYNC_LO_REG] == 1u,
	       "4 blank lines: state %u step %u, start %u sync %u", dprx_mode.state, strm.step,
	       regs[DPRX_GEN_VSTART_LO_REG], regs[DPRX_GEN_VSYNC_LO_REG]);
	src_word(DPRX_MSA_VTOTAL_EVEN_HI_REG, 1083u);
	run(READS_MS * 2u + SETUP_MS);
	EXPECT(dprx_mode.state == DPRX_MODE_BAD && dprx_mode.why == DP_MSA_MADE &&
		       in_dp_policy_in(&p, &d) == E_POLICY && d.reason == POLICY_REASON_NO_BLANK,
	       "3 blank lines: refused with its reason (state %u why %u, %u)", dprx_mode.state,
	       dprx_mode.why, d.reason);
	src_word(DPRX_MSA_VTOTAL_EVEN_HI_REG, 1125u);
	src_word(DPRX_MSA_HTOTAL_HI_REG, 4400u);
	run(READS_MS * 2u + SETUP_MS);
	EXPECT(dprx_mode.state == DPRX_MODE_BAD && in_dp_policy_in(&p, &d) == E_POLICY &&
		       d.reason == POLICY_REASON_HT_COUNTER && d.meas == 4400u,
	       "4400 pixels a line: refused with its reason (state %u, %u)", dprx_mode.state,
	       d.reason);
	EXPECT(in_dp_refused(&t) && t.h_total == 4400u && t.h_active == 1920u &&
		       t.v_total == 1125u && in_dp_status() == IN_ST_VIDEO && path_dp(),
	       "%s", "its timing for the card, the link and the path stay");
	n_ref = 0u;
	n_lost = 0u;
	ref_shown = 1u;
	run(DP_HOLD_MS * 3u);
	EXPECT(n_ref == 1u && n_lost == 0u && in_dp_status() == IN_ST_VIDEO && path_dp() &&
		       svc_in_dp.known && svc_in_dp.t.h_total == 4400u,
	       "%s", "told as refused once, the link stands for the card");
	ref_shown = 0u;
	src_word(DPRX_MSA_HSTART_HI_REG, 4000u); /* start + active above the total */
	run(READS_MS * 2u + SETUP_MS);
	EXPECT(dprx_mode.state == DPRX_MODE_BAD && dprx_mode.why == DP_MSA_H && !in_dp_refused(&t),
	       "a frame that does not add up has no timing (why %u)", dprx_mode.why);
	src_word(DPRX_MSA_HSTART_HI_REG, 192u);
	src_word(DPRX_MSA_HTOTAL_HI_REG, 2200u);
	run(READS_MS * 2u + SETUP_MS);
	EXPECT(dprx_mode.state == DPRX_MODE_OK && strm.step == STEP_ON, "%s", "1080p60 again");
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
	run(UP_MS);
	EXPECT(path_dp() && in_dp_status() == IN_ST_VIDEO, "in again: the stream (status %u)",
	       in_dp_status());
}

/* a 16-bit register pair of the timing generator */
#define PAIR(R) (((unsigned int)regs[R##_HI_REG] << 8) | regs[R##_LO_REG])

/* the way of the stream to the scaler: made timing, clock, looks, output, and its end */
static void test_stream_way(void)
{
	const uint8_t rgb = DPRX_VIDEO_OUT_ROUT_EN_MASK | DPRX_VIDEO_OUT_GOUT_EN_MASK |
			    DPRX_VIDEO_OUT_BOUT_EN_MASK;
	struct video_window XDATA w;
	uint8_t gen;

	(void)stream_up();
	EXPECT((regs[DPRX_VIDEO_OUT_REG] & rgb) == rgb && n_cap_dp == 1u,
	       "R, G and B out, the capture front set up once (%02X %u)", regs[DPRX_VIDEO_OUT_REG],
	       n_cap_dp);
	/* the display watchdog takes a silent on-line measure for a lost input */
	EXPECT(watch == 2u && watch_frame > CHIP_MEAS_CLK_KHZ * 1000u / 61u &&
		       watch_frame < CHIP_MEAS_CLK_KHZ * 1000u / 59u,
	       "on-line measure running, %u clocks a frame", (unsigned int)watch_frame);
	EXPECT(regs[DPRX_SCLK_SDM_REG] == 0x54u && regs[DPRX_GEN_CTRL_REG] == 0x80u &&
		       regs[DPRX_PIXGEN_CTRL_REG] == 0x01u,
	       "clock to the capture, made timing on, RGB 8 (%02X %02X %02X)",
	       regs[DPRX_SCLK_SDM_REG], regs[DPRX_GEN_CTRL_REG], regs[DPRX_PIXGEN_CTRL_REG]);
	/* no register the factory sets is left to its reset value */
	EXPECT(regs[DPRX_MADE_VBID_REG] == 0x22u && (regs[DPRX_VIDEO_WD_REG] & 0x30u) == 0u &&
		       (regs[DPRX_GEN_MODE_REG] & 0x01u) == 0u &&
		       (regs[DPRX_SCLK_PLL_RSV_REG] & 0x02u) == 0u,
	       "made VB-ID %02X, watchdog %02X, V sync mode %02X, PLL %02X",
	       regs[DPRX_MADE_VBID_REG], regs[DPRX_VIDEO_WD_REG], regs[DPRX_GEN_MODE_REG],
	       regs[DPRX_SCLK_PLL_RSV_REG]);
	EXPECT(PAIR(DPRX_GEN_HTOTAL) == 2200u && PAIR(DPRX_GEN_HWIDTH) == 1920u &&
		       PAIR(DPRX_GEN_HSTART) == 272u && PAIR(DPRX_GEN_HSYNC) == 44u,
	       "made line %u %u %u %u", PAIR(DPRX_GEN_HTOTAL), PAIR(DPRX_GEN_HWIDTH),
	       PAIR(DPRX_GEN_HSTART), PAIR(DPRX_GEN_HSYNC));
	EXPECT(PAIR(DPRX_GEN_VTOTAL) == 1125u && PAIR(DPRX_GEN_VHEIGHT) == 1080u &&
		       PAIR(DPRX_GEN_VSTART) == 41u && PAIR(DPRX_GEN_VSYNC) == 3u,
	       "made frame %u %u %u %u", PAIR(DPRX_GEN_VTOTAL), PAIR(DPRX_GEN_VHEIGHT),
	       PAIR(DPRX_GEN_VSTART), PAIR(DPRX_GEN_VSYNC));
	/* the factory's codes of 1080p60, N = the HBR2 code */
	EXPECT(regs[DPRX_SCLK_PLL_M_REG] == 0x12u && regs[DPRX_SCLK_PLL_N_REG] == 0x12u &&
		       regs[DPRX_SCLK_PLL_DIVS_REG] == 0u && regs[DPRX_SCLK_PLL_PWR_REG] == 0x1Du,
	       "PLL %02X %02X %02X %02X", regs[DPRX_SCLK_PLL_M_REG], regs[DPRX_SCLK_PLL_N_REG],
	       regs[DPRX_SCLK_PLL_DIVS_REG], regs[DPRX_SCLK_PLL_PWR_REG]);
	EXPECT(in_dp_timing(&svc_in_dp.t, &w) && w.h_start == 272u && w.h_end == 2191u &&
		       w.v_start == 39u && w.v_end == 1118u,
	       "capture window %u-%u %u-%u", w.h_start, w.h_end, w.v_start, w.v_end);

	/* the stream ends: output and clock off */
	regs[DPRX_VBID_REG] = DPRX_VBID_NO_VIDEO_MASK;
	run(NO_VIDEO_MS + 1u);
	EXPECT((regs[DPRX_VIDEO_OUT_REG] & rgb) == 0u &&
		       (regs[DPRX_SCLK_PLL_PWR_REG] & DPRX_SCLK_PLL_PWR_REG_DPLL_PWDN_MASK) != 0u,
	       "end: output and PLL off (%02X %02X)", regs[DPRX_VIDEO_OUT_REG],
	       regs[DPRX_SCLK_PLL_PWR_REG]);

	/* a clock that does not follow: no picture, tried again and again, nothing told */
	gen = dprx_mode.gen;
	track_locked = false;
	regs[DPRX_VBID_REG] = 0u;
	n_cap_dp = 0u;
	run(STEP_MS * LOOKS_MAX * 3u);
	EXPECT(dprx_mode.state == DPRX_MODE_NO_VIDEO && dprx_mode.gen == gen && n_cap_dp >= 2u &&
		       n_cap_dp <= 3u && (regs[DPRX_VIDEO_OUT_REG] & rgb) == 0u,
	       "no lock: dark, set up again (state %u, %u times)", dprx_mode.state, n_cap_dp);
	track_locked = true;
	run(STEP_MS * LOOKS_MAX + UP_MS);
	EXPECT(dprx_mode.state == DPRX_MODE_OK, "%s", "lock: the picture");

	/* a FIFO that runs over keeps the output off until a look without a fault */
	(void)stream_up();
	src_word(DPRX_MSA_VTOTAL_EVEN_HI_REG, 1130u);
	fifo_faults = DPRX_PIXGEN_FIFO_VFIFO_OVFL_MASK;
	run(READS_MS * 2u + SETUP_MS + STEP_MS * 3u);
	EXPECT(strm.step == STEP_CHECK && (regs[DPRX_VIDEO_OUT_REG] & rgb) == 0u,
	       "FIFO fault: dark (step %u)", strm.step);
	fifo_faults = 0u;
	run(STEP_MS + 1u);
	EXPECT(strm.step == STEP_ON, "FIFO well: the picture (step %u)", strm.step);
}

/* faults that stay under a shown picture set it up again, short ones do not */
static void test_stream_fault(void)
{
	const uint8_t rgb = DPRX_VIDEO_OUT_ROUT_EN_MASK | DPRX_VIDEO_OUT_GOUT_EN_MASK |
			    DPRX_VIDEO_OUT_BOUT_EN_MASK;
	uint8_t gen;
	uint8_t i;

	for (i = 0u; i < 2u; i++) {
		(void)stream_up();
		gen = dprx_mode.gen;
		run(1000u);
		fifo_faults = DPRX_PIXGEN_FIFO_VFIFO_UDFL_MASK;
		run(STEP_MS * (FAULTS_MAX - 1u));
		fifo_faults = 0u;
		run(STEP_MS * 2u);
		fifo_faults = DPRX_PIXGEN_FIFO_VFIFO_UDFL_MASK;
		run(STEP_MS * (FAULTS_MAX - 1u));
		fifo_faults = 0u;
		run(1000u);
		EXPECT(strm.step == STEP_ON && dprx_mode.gen == gen,
		       "short faults: the picture stays (step %u)", strm.step);

		fifo_faults = i != 0u ? DPRX_PIXGEN_FIFO_VFIFO_UDFL_MASK :
					DPRX_PIXGEN_FIFO_VFIFO_OVFL_MASK;
		n_lost = 0u;
		run(STEP_MS * FAULTS_MAX + 1u);
		EXPECT(dprx_mode.state == DPRX_MODE_NO_VIDEO && dprx_mode.gen != gen &&
			       (regs[DPRX_VIDEO_OUT_REG] & rgb) == 0u,
		       "%u: the fault stays: output off, told (state %u)", i, dprx_mode.state);
		fifo_faults = 0u;
		run(READS_MS * 2u + SETUP_MS);
		EXPECT(strm.step == STEP_ON && dprx_mode.state == DPRX_MODE_OK && n_lost == 0u &&
			       (regs[DPRX_VIDEO_OUT_REG] & rgb) == rgb,
		       "%u: the picture again, the input not lost (step %u, %u)", i, strm.step,
		       n_lost);
	}
}

/*
 * design:vrr: a stream whose V blank may change: the source's word counts only with ours. The V
 * sync comes right before the picture, the line has the delay of lib/dp_clk.h dp_clk_vary()
 */
static void test_stream_vary(void)
{
	struct video_window XDATA w;
	uint8_t i;

	for (i = 0u; i < 4u; i++) {
		(void)stream_up();
		regs[DPRX_VBID_REG] = DPRX_VBID_NO_VIDEO_MASK;
		run(NO_VIDEO_MS + 1u);
		dpcd[0x0007] = (i & 1u) != 0u ? 0xC0u : 0x80u;
		dpcd[0x0107] = (i & 2u) != 0u ? 0x90u : 0x10u;
		regs[DPRX_VBID_REG] = 0u;
		run(STEP_MS * LOOKS_MAX + UP_MS);
		EXPECT(dprx_mode.state == DPRX_MODE_OK && watch == 2u, "%u: no picture", i);
		EXPECT((dprx_mode.vary != 0u) == (i == 3u) && (watch_vary != 0u) == (i == 3u),
		       "%u: vary %u, measure %u", i, dprx_mode.vary, watch_vary);
		EXPECT(regs[DPRX_GEN_CTRL_REG] == (i == 3u ? 0x90u : 0x80u) &&
			       (regs[DPRX_GEN_MODE_REG] & 1u) == (i == 3u ? 1u : 0u),
		       "%u: made timing %02X %02X", i, regs[DPRX_GEN_CTRL_REG],
		       regs[DPRX_GEN_MODE_REG]);
	}
	EXPECT(PAIR(DPRX_GEN_HTOTAL) == 2200u && PAIR(DPRX_GEN_HWIDTH) == 1920u &&
		       PAIR(DPRX_GEN_HSTART) == 18u && PAIR(DPRX_GEN_HSYNC) == 20u &&
		       PAIR(DPRX_GEN_HSDLY) == (280u + 256u - 18u) / 2u,
	       "made line %u %u %u", PAIR(DPRX_GEN_HSTART), PAIR(DPRX_GEN_HSYNC),
	       PAIR(DPRX_GEN_HSDLY));
	EXPECT(PAIR(DPRX_GEN_VTOTAL) == 1125u && PAIR(DPRX_GEN_VHEIGHT) == 1080u &&
		       PAIR(DPRX_GEN_VSTART) == 8u && PAIR(DPRX_GEN_VSYNC) == 2u,
	       "made frame %u %u", PAIR(DPRX_GEN_VSTART), PAIR(DPRX_GEN_VSYNC));
	EXPECT(in_dp_timing(&svc_in_dp.t, &w) && w.h_start == 18u && w.h_end == 1937u &&
		       w.v_end == w.v_start + 1079u,
	       "capture window %u-%u %u-%u", w.h_start, w.h_end, w.v_start, w.v_end);
}

/* 1920x1080 interlaced (CTA-861 VIC 5): one field */
static void src_1080i(uint8_t v_start)
{
	src_1080p();
	src_word(DPRX_MSA_VTOTAL_EVEN_HI_REG, 562u);
	src_word(DPRX_MSA_VSTART_HI_REG, v_start);
	src_word(DPRX_MSA_VHEIGHT_HI_REG, 540u);
	src_word(DPRX_MSA_MVID_MID_REG, 4506u); /* 74.25 MHz */
}

#if POLICY_BOB
/* the measure's part of the capture: the V sync delay an interlaced HDMI input may leave */
static uint8_t late_set;

void measure_field_delay(uint8_t late)
{
	late_set = late;
}

#define DLY(R) (((uint32_t)regs[R##_HI_REG] << 16) | (regs[R##_MID_REG] << 8) | regs[R##_LO_REG])
/* one line and 7 lines + 264 pixels in half link clocks at HBR2: 270000 kHz x 2200 / 74250 kHz */
#define LINE_HLC  8000u
#define DLY_1080I ((uint32_t)(7u * 2200u + 264u) * 270000u / 74250u)

/*
 * design:interlace: the ways to tell the fields apart and the made timing of each, the factory's
 */
static void test_fields(void)
{
	static const struct {
		const char *what;
		uint8_t bits[2];
		uint32_t line;
		uint8_t v_start;
		uint8_t ctrl, field;
		uint16_t start; /* the made V start */
	} f[] = {
		{ "bit 1 = shorter", { 2u, 0u }, 800u, 20u, 0x80u, SVC_FIELD_MAC, 15u },
		{ "bit 1 = longer", { 0u, 2u }, 800u, 20u, 0x90u, SVC_FIELD_MAC, 15u },
		{ "the bit stands", { 0u, 0u }, 800u, 20u, 0xC0u, SVC_FIELD_CAPTURE, 18u },
		{ "a short back porch", { 0u, 2u }, 800u, 10u, 0xC0u, SVC_FIELD_CAPTURE, 18u },
		{ "fields of one length", { 0u, 2u }, 0u, 20u, 0x00u, SVC_FIELD_NONE, 18u },
	};
	struct video_window XDATA w;
	unsigned int i;
	unsigned int k;

	/* the reads at 7 places in the field, so the blank mark comes at each place of a look */
	for (i = 0u; i < ARRAY_SIZE(f) * 7u; i++) {
		k = i / 7u;
		start((uint16_t)(1000u + 3u * i));
		link_up();
		src_1080i(f[k].v_start);
		ilace.on = true;
		memcpy(ilace.bits, f[k].bits, 2u);
		ilace.line = f[k].line;
		ilace.late = 3000u * i;
		late_set = 0xFFu;
		regs[DPRX_FIELD_CTRL_REG] = 0xFFu;
		run(UP_MS + 10u * FIELD_LOOKS);
		EXPECT(dprx_mode.state == DPRX_MODE_OK && svc_dp.verdict == E_OK && late_set == 0u,
		       "%s: no picture (state %u verdict %02X)", f[k].what, dprx_mode.state,
		       svc_dp.verdict);
		EXPECT(regs[DPRX_FIELD_CTRL_REG] == f[k].ctrl && svc_in_dp.field == f[k].field,
		       "%s: field mode %02X, input field %u", f[k].what, regs[DPRX_FIELD_CTRL_REG],
		       svc_in_dp.field);
		EXPECT((regs[DPRX_FIELD_MEAS_HI_REG] & 0x80u) == 0u, "%s: the count runs on",
		       f[k].what);
		EXPECT(PAIR(DPRX_GEN_VTOTAL) == 562u && PAIR(DPRX_GEN_VHEIGHT) == 540u &&
			       PAIR(DPRX_GEN_VSTART) == f[k].start && PAIR(DPRX_GEN_VSYNC) == 3u,
		       "%s: made field %u %u %u %u", f[k].what, PAIR(DPRX_GEN_VTOTAL),
		       PAIR(DPRX_GEN_VHEIGHT), PAIR(DPRX_GEN_VSTART), PAIR(DPRX_GEN_VSYNC));
		EXPECT(labs((long)(DLY(DPRX_GEN_VSDLY_ODD) +
				   (18u - f[k].start == 3u ? 0u : 3u * LINE_HLC)) -
			    (long)DLY_1080I) < 8,
		       "%s: delay %lu", f[k].what, (unsigned long)DLY(DPRX_GEN_VSDLY_ODD));
		EXPECT(labs((long)(DLY(DPRX_GEN_VSDLY_EVEN) - DLY(DPRX_GEN_VSDLY_ODD)) -
			    (f[k].field != SVC_FIELD_NONE ? (long)LINE_HLC : 0)) < 3,
		       "%s: the other delay %lu", f[k].what,
		       (unsigned long)DLY(DPRX_GEN_VSDLY_EVEN));
		EXPECT(in_dp_timing(&svc_in_dp.t, &w) && w.v_start == f[k].start - 2u &&
			       w.v_end == w.v_start + 539u,
		       "%s: capture window %u-%u", f[k].what, w.v_start, w.v_end);
	}
	/* a progressive stream after it: no field mode, the same delay for both */
	ilace.on = false;
	src_1080p();
	regs[DPRX_VBID_REG] = 0u;
	run(READS_MS * 3u + SETUP_MS);
	EXPECT(dprx_mode.state == DPRX_MODE_OK && dprx_mode.t.v_total == 1125u &&
		       regs[DPRX_FIELD_CTRL_REG] == 0u && svc_in_dp.field == SVC_FIELD_NONE &&
		       DLY(DPRX_GEN_VSDLY_EVEN) == DLY(DPRX_GEN_VSDLY_ODD),
	       "progressive again: %02X field %u", regs[DPRX_FIELD_CTRL_REG], svc_in_dp.field);
}
#else
/* without bob: refused as interlaced, and no register of the fields written */
static void test_fields(void)
{
	start(1000u);
	link_up();
	src_1080i(20u);
	ilace.on = true;
	ilace.bits[1] = 2u;
	ilace.line = 800u;
	run(UP_MS + 100u);
	EXPECT(dprx_mode.state == DPRX_MODE_OK && svc_dp.in.interlaced && !svc_dp.in.bob &&
		       svc_in_dp.field == SVC_FIELD_NONE && regs[DPRX_FIELD_CTRL_REG] == 0u &&
		       regs[DPRX_FIELD_MEAS_HI_REG] == 0u,
	       "no bob: state %u, field mode %02X", dprx_mode.state, regs[DPRX_FIELD_CTRL_REG]);
}
#endif

static uint8_t vsc_offer = DPCD_FEATURE_VSC_COLOUR; /* DPCD 0x2210 of misc_is() */

/* the MISC bytes as the source's attributes and its VSC packet (DP 1.4) give them */
static void misc_is(uint8_t misc1, uint8_t db16, uint8_t db17, uint8_t want0, uint8_t want1)
{
	regs[DPRX_MSA_MISC0_REG] = 0x20u;
	regs[DPRX_MSA_MISC1_REG] = misc1;
	regs[DPRX_VSC_FORMAT_REG] = db16;
	regs[DPRX_VSC_DEPTH_REG] = db17;
	regs[DPRX_MSA_CTRL_REG] = 0u;
	dpcd[DPCD_FEATURES] = vsc_offer;
	misc_read();
	EXPECT(misc[0] == want0 && misc[1] == want1,
	       "VSC %02X %02X, MISC1 %02X: %02X %02X, not %02X %02X", db16, db17, misc1, misc[0],
	       misc[1], want0, want1);
}

/* a new link: the format of the packet before it is gone, the reset is not left on */
/* the image has no usable data of its panel: a good stream gets the verdict and no picture */
static void test_no_panel(void)
{
	unsigned int i;

	for (i = 0u; i < 2u; i++) {
		no_panel = (i == 0u) ? 1u : 0u;
		start(1000u);
		link_up();
		src_1080p();
		regs[DPRX_VBID_REG] = 0u;
		run(UP_MS);
		EXPECT(svc_dp.verdict == (i == 0u ? E_PANEL_DATA : E_OK) &&
			       dprx_mode.state == DPRX_MODE_OK && (svc_dp.fed != 0u) == (i != 0u),
		       "panel data %s: state %u verdict %02X fed %u", i == 0u ? "bad" : "good",
		       dprx_mode.state, svc_dp.verdict, svc_dp.fed);
	}
}

static void test_vsc_reset(void)
{
	start(1000u);
	misc_is(0x40u, 0x06u, 0x02u, 0x40u, 0x40u);
	n_vsc_reset = 0u;
	regs[DPRX_SDP_RESET_REG] = 0u;
	dprx_stream_drop();
	EXPECT(n_vsc_reset != 0u && (regs[DPRX_SDP_RESET_REG] & DPRX_SDP_RESET_VSC_MASK) == 0u,
	       "%u accesses, left at %02X", n_vsc_reset, regs[DPRX_SDP_RESET_REG]);
	misc_is(0x40u, regs[DPRX_VSC_FORMAT_REG], regs[DPRX_VSC_DEPTH_REG], 0x20u, 0x40u);
}

/* the packet not offered: whatever its registers hold, MISC0 stands (BL-591) */
static void test_vsc_not_offered(void)
{
	start(1000u);
	vsc_offer = 0u;
	misc_is(0x40u, 0x31u, 0x81u, 0x20u, 0x40u);
	misc_is(0x40u, 0x06u, 0x02u, 0x20u, 0x40u);
	misc_is(0x40u, 0xFFu, 0xFFu, 0x20u, 0x40u);
	vsc_offer = (uint8_t)~DPCD_FEATURE_VSC_COLOUR; /* the other bits do not offer it */
	misc_is(0x40u, 0x31u, 0x81u, 0x20u, 0x40u);
	vsc_offer = DPCD_FEATURE_VSC_COLOUR;
	misc_is(0x40u, 0x31u, 0x81u, 0x3Eu, 0x40u); /* offered: 4:2:0 as the packet says */
}

static void test_vsc_format(void)
{
	start(1000u);
	misc_is(0x00u, 0x36u, 0x82u, 0x20u, 0x00u); /* without bit 6 the packet does not count */
	misc_is(0x08u, 0x36u, 0x82u, 0x20u, 0x00u); /* a reserved bit of the source is not ours */
	misc_is(0x40u, 0x00u, 0x00u, 0x20u, 0x40u); /* the bit without a packet: MISC0 */
	misc_is(0x40u, 0x06u, 0x02u, 0x40u, 0x40u); /* BT.2020 RGB, 10 bits, full range */
	misc_is(0x40u, 0x06u, 0x81u, 0x28u, 0x40u); /* 8 bits, limited range */
	misc_is(0x40u, 0x16u, 0x82u, 0x4Cu, 0x48u); /* YCbCr 4:4:4, BT.2020 */
	misc_is(0x40u, 0x17u, 0x82u, 0x4Cu, 0x48u);
	misc_is(0x40u, 0x21u, 0x82u, 0x5Au, 0x40u); /* 4:2:2, BT.709 */
	misc_is(0x40u, 0x20u, 0x81u, 0x2Au, 0x40u); /* 4:2:2, BT.601 */
	misc_is(0x40u, 0x36u, 0x82u, 0x4Eu, 0x48u); /* 4:2:0: the reserved code, refused */
	EXPECT(dp_msa_comp(misc[0], misc[1]) == DP_MSA_COMP_RESERVED, "%s", "4:2:0 is refused");
}

/* @ms passes with a DRM InfoFrame of @eotf in each frame, 0xFF = none */
static void run_drm(unsigned int ms, uint8_t eotf)
{
	while (ms-- != 0u) {
		if (eotf != 0xFFu && ms % 16u == 0u)
			sdp_drm(1u, 26u, eotf);
		run(1u);
	}
}

static void hdr_is(const char *what, uint8_t dp, uint8_t shown, unsigned int posts)
{
	EXPECT(svc_in_dp.hdr == dp && svc_in.hdr == shown && n_pic == posts,
	       "%s: DP %u shown %u, %u changes", what, svc_in_dp.hdr, svc_in.hdr, n_pic);
	n_pic = 0u;
}

/* the DRM InfoFrame of the source on the running service, the DP input shown and not */
static void test_hdr(void)
{
	(void)stream_up();
	svc_in_dp.known = true;
	named = SVC_NAMED_DP;
	n_pic = 0u;
	run_drm(1000u, 2u);
	hdr_is("setting Off", SVC_HDR_NONE, SVC_HDR_NONE, 0u);
	EXPECT(regs[DPRX_SDP_SLOT0_TYPE_REG] == 0u, "%s", "Off: the packet slot is left alone");
	set_hdr = 1u;
	run_drm(PKT_WATCH_MS * 3u, 2u);
	hdr_is("PQ", SVC_HDR_PQ, SVC_HDR_PQ, 1u);
	run_drm(1000u, 2u);
	hdr_is("PQ goes on", SVC_HDR_PQ, SVC_HDR_PQ, 0u);
	run_drm(PKT_WATCH_MS * 2u, 3u);
	hdr_is("HLG", SVC_HDR_HLG, SVC_HDR_HLG, 1u);
	run_drm(PKT_WATCH_MS * 2u, 0u);
	hdr_is("the source says SDR", SVC_HDR_NONE, SVC_HDR_NONE, 1u);
	run_drm(PKT_WATCH_MS * 2u, 2u);
	hdr_is("PQ again", SVC_HDR_PQ, SVC_HDR_PQ, 1u);
	run_drm(HDR_KEEP_MS - 2u * PKT_WATCH_MS, 0xFFu);
	hdr_is("packets missing for a short time", SVC_HDR_PQ, SVC_HDR_PQ, 0u);
	sdp_drm(2u, 26u, 2u); /* another version, another length: no DRM InfoFrame we know */
	run(PKT_WATCH_MS);
	sdp_drm(1u, 25u, 2u);
	run(3u * PKT_WATCH_MS);
	hdr_is("no packet any more", SVC_HDR_NONE, SVC_HDR_NONE, 1u);
	named = SVC_NAMED_HDMI; /* the other input is shown: its value stays */
	run_drm(PKT_WATCH_MS * 2u, 2u);
	hdr_is("not shown", SVC_HDR_PQ, SVC_HDR_NONE, 0u);
	/* no table is loaded while the source may train: an HPD low is told, no stream, no picture
	 */
	named = SVC_NAMED_DP;
	svc_in.hdr = SVC_HDR_PQ;
	set_hdr = 0u;
	run(PKT_WATCH_MS * 2u);
	hdr_is("Off, the source has not heard", SVC_HDR_PQ, SVC_HDR_PQ, 0u);
	svc_dp_hdr(IN_ST_NONE);
	now += PKT_WATCH_MS;
	svc_dp_hdr(IN_ST_NONE);
	hdr_is("Off, the pulse of the new EDID runs", SVC_HDR_NONE, SVC_HDR_PQ, 0u);
	/* the source is back before its loss stands, and sends on: no hold of the old function */
	run_drm(PKT_WATCH_MS * 2u, 2u);
	hdr_is("Off, the source is back at once", SVC_HDR_NONE, SVC_HDR_NONE, 1u);
	svc_in.hdr = SVC_HDR_PQ;
	svc_in_dp.hdr = SVC_HDR_PQ;
	sdp_drm(1u, 26u, 2u); /* the last packet before the end */
	svc_in_dp.known = false;
	svc_dp_hdr(IN_ST_NONE);
	hdr_is("no picture", SVC_HDR_NONE, SVC_HDR_PQ, 0u);
	svc_in_dp.known = true;
	svc_in_dp.hdr = SVC_HDR_PQ;
	now += HDR_KEEP_MS; /* a source that sends on over the pulse */
	svc_dp_hdr(IN_ST_VIDEO);
	hdr_is("Off, the picture stands", SVC_HDR_NONE, SVC_HDR_NONE, 1u);
	/* On again, another source, SDR: the packet from before the end does not count */
	set_hdr = 1u;
	run_drm(PKT_WATCH_MS * 3u, 0xFFu);
	hdr_is("the next source sends none", SVC_HDR_NONE, SVC_HDR_NONE, 0u);
	run_drm(PKT_WATCH_MS * 2u, 3u);
	hdr_is("the next source sends HLG", SVC_HDR_HLG, SVC_HDR_HLG, 1u);
	set_hdr = 0u;
}

/* an HPD low of ours: the source trains before the next pass and must not read the old answers */
static void test_link_end(void)
{
	(void)stream_up();
	EXPECT(dpcd[DPCD_LANE0_1_STATUS] == 0x77u && dp_sink_trained(), "%s", "a link that stands");
	in_dp_link_end();
	run(1u);
	EXPECT(dpcd[DPCD_LANE0_1_STATUS] == 0u && dpcd[DPCD_LANE0_1_STATUS + 1u] == 0u &&
		       !dp_sink_trained(),
	       "ended: %02X %02X", dpcd[DPCD_LANE0_1_STATUS], dpcd[DPCD_LANE0_1_STATUS + 1u]);
	in_dp_defer();
	EXPECT((regs[DPRX_AUX_MODE_REG] & DPRX_AUX_MODE_DP_AUX_AUTO_EN_MASK) == 0u, "%s",
	       "a long pass now holds the source");
	run(1u);
	link_up();
	run(UP_MS);
	EXPECT(dpcd[DPCD_LANE0_1_STATUS] == 0x77u && dprx_mode.state == DPRX_MODE_OK,
	       "the next training: %02X, state %u", dpcd[DPCD_LANE0_1_STATUS], dprx_mode.state);
}

/* the capability cells of DP 1.4 stand only with the HDR blocks in the served EDID */
static void caps_are(const char *what, bool hdr)
{
	EXPECT(dpcd[0x2210] == (hdr ? 0x08u : 0u) && dpcd[0x2200] == (hdr ? 0x14u : 0x12u) &&
		       dpcd[0x220E] == (hdr ? 0x80u : 0u) && dpcd[0x000E] == (hdr ? 0x80u : 0u),
	       "%s: %02X %02X %02X %02X", what, dpcd[0x2210], dpcd[0x2200], dpcd[0x220E],
	       dpcd[0x000E]);
}

/* the colorimetry byte behind the HDR static metadata block, both at 0x91 without audio; a panel
 * with a meter reading has three bytes more in the first one
 */
/* the interlaced VICs of an image with bob stand before the blocks looked at here */
#define VICS_ILACE    (POLICY_BOB ? 6u : 0u)
#define HDR_LIGHT     (board_edid_feat[1].len - 8u)
#define HDR_COLOUR_AT (0x97u + VICS_ILACE + HDR_LIGHT)

/*
 * the copy of the EDID in DDC RAM 1, byte by byte: the board's as 1.4, with ten bits and its own
 * name;
 * @cut: where the HDMI block of @len bytes starts, which the copy leaves out; @colour: the place of
 * the colorimetry byte, 0 = none
 */
static uint8_t edid_vary; /* the setting for variable refresh */

static void edid_copy(const char *what, unsigned int cut, unsigned int len, unsigned int colour)
{
	const uint8_t *in = &regs[DDC_RAM1_REG];
	const uint8_t *out = &regs[DDC_RAM0_REG];
	uint8_t sum = 0u;
	uint8_t want;
	unsigned int i;

	regs[DDC_CH0_EDID_IRQ_REG] = 0xFFu;
	regs[DDC_CH0_EDID_EN_REG] = 0u;
	ddc_dp_edid(edid_vary);
	EXPECT(regs[DDC_CH0_EDID_EN_REG] == 0x03u && regs[DDC_CH0_EDID_IRQ_REG] == 0u,
	       "%s: served, no NACK (%02X %02X)", what, regs[DDC_CH0_EDID_EN_REG],
	       regs[DDC_CH0_EDID_IRQ_REG]);
	for (i = 0u; i < 256u; i++) {
		want = in[i];
		switch (i) {
		case 0x13: /* 1.4 */
			want = 4u;
			break;
		case 0x14: /* digital, 10 bits (bits 6:4 = 3), DisplayPort (bits 3:0 = 5) */
			want = 0x80u | 3u << 4 | 5u;
			break;
		case 0x18: /* bits 4:3 of 1.4: RGB 4:4:4 only; the input refuses YCbCr */
			want &= (uint8_t)~0x18u;
			want |= edid_vary; /* any rate of the range */
			break;
		case 0x5F: /* design:vrr: more than 10 Hz, or a source takes no part */
			if (edid_vary != 0u)
				want = 57u;
			break;
		case 0x60:
			if (edid_vary != 0u)
				want = 68u;
			break;
		case 0x64: /* range limits only: 1.4 has no 0 here without feature bit 0 */
			want = 1u;
			break;
		case 0x7F: /* the checksums of the new bytes */
		case 0xFF:
			want = (uint8_t)(0u - sum);
			break;
		case 0x83: /* no YCbCr, also where the HDMI input takes it (HDR on) */
			want &= (uint8_t)~0x30u;
			break;
		case 0x82: /* the detailed timings follow the last data block */
			want = (uint8_t)(in[i] - len);
			break;
		default:
			if (i == colour && i != 0u)
				want = 0x80u; /* BT2020RGB alone */
			else if (i >= 0x77u && i < 0x7Cu)
				want = (uint8_t)"DP\n  "[i - 0x77u];
			else if (i >= cut)
				want = i + len < 0xFFu ? in[i + len] : 0u;
			break;
		}
		EXPECT(out[i] == want, "%s: byte %02X: %02X, not %02X", what, i, out[i], want);
		sum += out[i];
		if ((i & 0x7Fu) == 0x7Fu)
			EXPECT(sum == 0u, "%s: block %u: checksum", what, i >> 7);
	}
	caps_are(what, colour != 0u);
	EXPECT(dpcd[0x0007] == (edid_vary != 0u ? 0xC0u : 0x80u) && dpcd[0x2207] == dpcd[0x0007],
	       "%s: variable refresh %u: %02X %02X", what, edid_vary, dpcd[0x0007], dpcd[0x2207]);
	EXPECT((out[0x18] & 1u) == edid_vary, "%s: continuous frequency only with the setting",
	       what);
}

/* the extension's checksum after a change of the bytes in DDC RAM 1 */
static void edid_sum(void)
{
	uint8_t *in = &regs[DDC_RAM1_REG];
	uint8_t sum = 0u;
	unsigned int i;

	for (i = 0x80u; i < 0xFFu; i++)
		sum += in[i];
	in[0xFF] = (uint8_t)(0u - sum);
}

static void test_edid(void)
{
	static const uint8_t vrr[] = { 0x68u, 0x1Au, 0u, 0u, 1u, 1u, 48u, 65u, 0u };
	uint8_t *in = &regs[DDC_RAM1_REG];
	unsigned int i;

	start(1000u);
	memcpy(in, board_edid, sizeof(board_edid));
	ddc_dp_edid(0u);
	EXPECT(regs[DDC_CH0_EDID_EN_REG] == 0u && regs[DDC_RAM0_REG] == 0u, "%s",
	       "the HDMI EDID not served: none here");
	regs[DDC_CH1_EDID_EN_REG] = DDC_CH1_EDID_EN_DDC_EN_MASK;
	/* the places in ip/ddc/ddc_dp.c are the board's: its range limits, its name, its HDMI block
	 */
	EXPECT(memcmp(&in[0x5A], "\0\0\0\xFD\0", 5) == 0 && in[0x64] == 0u, "%s",
	       "descriptor 3: range limits");
	EXPECT(memcmp(&in[0x6C], "\0\0\0\xFC\0Silma HDMI\n", 16) == 0, "%s",
	       "descriptor 4: the name");
	EXPECT(memcmp(&in[0x91u + VICS_ILACE], "\x67\x03\x0C\0", 4) == 0 &&
		       in[0x82] == 0x1Cu + VICS_ILACE,
	       "%s", "the HDMI block, the video capability block, the timings");
	edid_copy("as built", 0x91u + VICS_ILACE, 8u, 0u);
	edid_vary = 1u;
	edid_copy("variable refresh", 0x91u + VICS_ILACE, 8u, 0u);
	edid_vary = 0u;
	edid_copy("variable refresh Off again", 0x91u + VICS_ILACE, 8u, 0u);

	/* audio on: its blocks stand in front of the HDMI block */
	for (i = 0u; i < 256u; i++)
		in[i] = edid_feat_byte(board_edid, board_edid_feat, EDID_FEAT_AUDIO, (uint8_t)i);
	edid_sum();
	EXPECT(in[0x99u + VICS_ILACE] == 0x67u && in[0x82] == 0x24u + VICS_ILACE, "%s",
	       "audio: the HDMI block has moved");
	edid_copy("audio", 0x99u + VICS_ILACE, 8u, 0u);

	/* HDR on, without and with audio: its blocks stay, the HDMI block behind them goes */
	for (i = 0u; i < 256u; i++)
		in[i] = edid_feat_byte(board_edid, board_edid_feat, EDID_FEAT_HDR, (uint8_t)i);
	edid_sum();
	EXPECT(in[0x91u + VICS_ILACE] == 0xE3u + HDR_LIGHT &&
		       in[0x95u + VICS_ILACE + HDR_LIGHT] == 0xE3u &&
		       in[0x99u + VICS_ILACE + HDR_LIGHT] == 0x67u && (in[0x83] & 0x30u) == 0x30u,
	       "%s", "HDR blocks, YCbCr");
	edid_copy("hdr", 0x99u + VICS_ILACE + HDR_LIGHT, 8u, HDR_COLOUR_AT);
	edid_vary = 1u;
	edid_copy("hdr and variable refresh", 0x99u + VICS_ILACE + HDR_LIGHT, 8u, HDR_COLOUR_AT);
	edid_vary = 0u;
	for (i = 0u; i < 256u; i++)
		in[i] = edid_feat_byte(board_edid, board_edid_feat, EDID_FEAT_AUDIO | EDID_FEAT_HDR,
				       (uint8_t)i);
	edid_sum();
	edid_copy("audio and hdr", 0xA1u + VICS_ILACE + HDR_LIGHT, 8u, HDR_COLOUR_AT + 8u);

	/* a second vendor block behind it (design:vrr) stays */
	memcpy(in, board_edid, sizeof(board_edid));
	memmove(&in[0x99u + VICS_ILACE + sizeof(vrr)], &in[0x99u + VICS_ILACE],
		0xFFu - 0x99u - VICS_ILACE - sizeof(vrr));
	memcpy(&in[0x99u + VICS_ILACE], vrr, sizeof(vrr));
	in[0x82] += (uint8_t)sizeof(vrr);
	edid_sum();
	edid_copy("vrr", 0x91u + VICS_ILACE, 8u, 0u);

	/* no vendor block: the extension as it is; the timings' own bytes are no block */
	memcpy(in, board_edid, sizeof(board_edid));
	memmove(&in[0x91u + VICS_ILACE], &in[0x99u + VICS_ILACE], 0xFFu - 0x99u - VICS_ILACE);
	memset(&in[0xF7], 0, 8u);
	in[0x82] = 0x11u + VICS_ILACE;
	in[0x91u + VICS_ILACE] = 0x67u;
	edid_sum();
	edid_copy("no block", 0xFFu, 0u, 0u);

	/* damaged bytes, no vendor block and lengths past the end: the search ends */
	memset(in, 0x1F, 256u);
	in[0x82] = 0x7Fu;
	ddc_dp_edid(0u);
	EXPECT(regs[DDC_RAM0_REG + 0x13u] == 4u, "%s", "damaged: the copy ends");

	/* the chip's read flag: 04 is another bit that stands on the board */
	regs[DDC_CH0_EDID_IRQ_REG] = 0x04u;
	EXPECT(ddc_dp_edid_seen() == 0u, "%s", "not read yet");
	regs[DDC_CH0_EDID_IRQ_REG] = 0x05u;
	EXPECT(ddc_dp_edid_seen() != 0u, "%s", "read");
	ddc_dp_edid_forget();
	EXPECT(regs[DDC_CH0_EDID_IRQ_REG] == 0x01u, "a written 1 clears it: %02X",
	       regs[DDC_CH0_EDID_IRQ_REG]);
	regs[DDC_CH0_EDID_IRQ_REG] = 0x21u;
	ddc_dp_edid_forget();
	EXPECT(regs[DDC_CH0_EDID_IRQ_REG] == 0x21u, "%s", "the NACK of a damaged EDID stays");
}

/* @byte: the combo PHY's lane byte, @lanes: the lane count the capabilities then say */
static void lane_offer(uint8_t byte, uint8_t lanes)
{
	regs[DPRX_COMBO_LANES_REG] = byte;
	dpcd[0x0002] = 0xC1u;
	dpcd[0x2202] = 0x84u;
	dprx_lanes_offer();
	EXPECT(dpcd[0x0002] == (0xC0u | lanes) && dpcd[0x2202] == (0x80u | lanes),
	       "lane byte %02X: %02X %02X", byte, dpcd[0x0002], dpcd[0x2202]);
}

/* the lane count of the capabilities follows the lanes that chip_dp_lanes() terminated */
static void test_lane_offer(void)
{
	lane_offer(0xFFu, 4u); /* pin assignments C and E */
	lane_offer(0xFCu, 2u); /* D on CC1 */
	lane_offer(0xF3u, 2u); /* D on CC2 */
	lane_offer(0xF0u, 4u); /* the reset value, before any DP Configure */
	regs[DPRX_COMBO_LANES_REG] = 0u;
}

static bool replies_on(void)
{
	return (regs[DPRX_AUX_MODE_REG] & DPRX_AUX_MODE_DP_AUX_AUTO_EN_MASK) != 0u;
}

/* a long job of the pass (svc_dp_long()): DEFER for a source without a link, until the pass's end
 */
static void test_long_pass(void)
{
	const uint8_t *st = &dpcd[DPCD_LANE0_1_STATUS];

	start(1000u);
	svc_dp_long();
	EXPECT(!replies_on(), "%s", "long job, no link: DEFER");
	run(1u);
	EXPECT(replies_on(), "%s", "no write: replies on after the pass");
	/* a write from before the job: taken by the pass, with the replies off until its answer */
	src_link();
	swing = 2u;
	src_pattern(DPCD_TPS1);
	svc_dp_long();
	run(1u);
	EXPECT(replies_on() && n_cr == 1u && n_replies == 0u && st[0] == 0x11u,
	       "a write waits: answered (%u set-ups, %u with replies, %02X)", n_cr, n_replies,
	       st[0]);
	src_pattern(DPCD_TPS2);
	run(1u);
	src_pattern(0u);
	run(2u);
	svc_dp_long();
	EXPECT(replies_on(), "%s", "trained: the replies stay on");
	start(1000u);
	tc_st = TYPEC_DETACHED;
	run(1u);
	svc_dp_long();
	EXPECT(replies_on(), "%s", "nothing at the port: nothing to hold");
}

int main(void)
{
	test_long_pass();
	test_lane_offer();
	test_stream_popup();
#if HDMIRX_DEEP_IMAGE
	test_stream_deep();
#endif
	test_stream_faults();
	test_stream_edges();
	test_stream_way();
	test_stream_fault();
	test_stream_vary();
	test_fields();
	test_edid();
	test_vsc_format();
	test_vsc_not_offered();
	test_no_panel();
	test_vsc_reset();
	test_hdr();
	test_link_end();
	test_unplug();
	test_lanes();
	test_silent();
	test_counts_from_write();
	test_goes_on();
	test_held();
	test_sleep();
	test_lanes_gone();
	test_missed();
	test_deaf();
	return expect_summary("test_dp_path");
}
