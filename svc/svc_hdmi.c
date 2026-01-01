// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * HDMI receiver service (M1b alpha; INTERFACES section 5, states RXS_* in svc/svc_hdmi_hr.h,
 * diagram docs/rx_states.md): brings the
 * receiver up, waits for a stable TMDS clock, locks the PHY to the clock's band, checks the lanes
 * and the format, turns the video path on and measures the input timing until RX_SAME_NEEDED
 * equal results, then publishes it (DEBUG: HR block) and watches the clock window. Only verbs of
 * the blocks (chip/chip.h, board, ip/hdmi_rx, ip/measure) and pure lib/ code: no register access
 * here. Nothing here writes the display path; in RXS_LOCKED the service watches the on-line
 * measure pops through the glitch class (svc/svc_hdmi_glitch.c: pop votes and the read-only
 * fault flags; beta-2, design:glitch): a glitch parks the picture through svc_disp, a timing
 * change measures again; the
 * link-quality monitor (svc/svc_hdmi_lq.c) is fed from the same look and may ask for the level-2
 * PHY re-set of the same band (design:link-watch).
 *
 * Events: EV_START (kernel/init.c), EV_TIMER (TMR_HDMI: waits and polls), EV_IRQ (INT0 masked
 * and acknowledged a clock detector interrupt, kernel/isr_exint0.c), EV_DISP_ARMED (svc_disp). INT0
 * is re-armed only here, after hdmirx_clkdet_watch(), at most RX_REARM_MAX times per
 * RX_STORM_WINDOW_MS; above that the service polls every RX_POLL_MS until the window ends (storm
 * guard, design:rx-rules storm guard).
 *
 * M2 power (spec/power/power.md): PWR_NOSIGNAL_MS without a published timing after HPD on or the
 * loss of a published one asks the panel for power saving (EV_PNL_SAVE, red LED); the next
 * published timing wakes it (EV_PNL_WAKE). FE05 cannot see the cable on this board, and a
 * stable clock alone is no wake: with a source's display off the detector keeps the last count
 * (count 3654 kept, clock lane 0, lane check E_CDR).
 */
#include "board.h"
#include "chip/chip.h"
#include "ip/ddc/ddc.h"
#include "ip/hdcp/hdcp_rx.h"
#include "ip/hdmi_rx/clkdet.h"
#include "ip/hdmi_rx/mac.h"
#include "ip/hdmi_rx/mac_deep.h"
#include "ip/hdmi_rx/phy.h"
#include "ip/hdmi_rx/port3.h" /* RX_PORT3 */
#include "ip/measure/measure.h"
#include "kernel/k.h"
#include "lib/deep_clk.h"
#include "lib/disp_plan.h"
#include "lib/edid_feat.h" /* EDID_FEAT_VRR */
#include "lib/link_quality.h"
#include "lib/long_div.h"
#include "lib/mccs.h"          /* MCCS_TIMING_* */
#include "lib/policy_limits.h" /* POLICY_BOB */
#include "lib/records.h"
#include "lib/settings_values.h" /* SV_FREESYNC */
#include "lib/tmds_rate.h"
#include "lib/learn_limits.h"  /* LEARN_SEARCH_BOUND_MS */
#include "lib/policy_limits.h" /* POLICY_PIC_* */
#include "lib/video_timing.h"
#include "lib/xcopy.h"
#include "svc/svc.h"
#include "svc/rx_timing.h"
#include "svc/avi_fields.h"
#include "svc/svc_hdmi_hr.h"
#include "svc/hr2.h"
#include "svc/svc_hdmi_lq.h"
#include "svc/svc_hdmi_glitch.h"
#include "svc/svc_hdmi_lab.h"
#include "svc/svc_hdmi_learn.h"
#include "svc/svc_hdmi_pwr.h"
#include "svc/svc_panel_psave.h"
#include "svc/svc_vrr.h"
#include "svc/pwr_timing.h"
#include "svc/hr_pwr.h"

/* timings (ms): (Silma's design) unless the comment names another source */
#define RX_OFF_POLL_MS     500u   /* RX_OFF: board state check period */
#define RX_GA_POLL_MS      5u     /* RX_OFF in MODE_BOOT: boot clock steps (BL-166) */
#define RX_RETRY_MS        1000u  /* power retry period (design state table) */
#define RX_TRIES           3u     /* power tries at RX_RETRY_MS (design state table) */
#define RX_PWR_BACKOFF_MS  10000u /* slow power retry after RX_TRIES failures */
#define RX_HPD_LOW_MS      200u   /* HPD low before it rises (design, reference hot-plug order) */
#define RX_POLL_MS         2u     /* storm guard poll period (design:rx-rules) */
#define RX_REARM_MAX       50u    /* re-arms a window, then poll (design:rx-rules storm guard) */
#define RX_STORM_WINDOW_MS 1000u  /* storm guard window (design:rx-rules) */
/* RXS_OFF looks before the one that tries again: rx.tries counts them down to RX_TRIES */
#define RX_SLOW_LOOKS (RX_PWR_BACKOFF_MS / RX_OFF_POLL_MS - 1u)
/*
 * first count after the stable interrupt (stable time 4.7 ms = seq/rx_clkdet.tsv step 11;
 * 20 ms is enough)
 */
#define RX_COUNT_WAIT_MS 20u
/*
 * RXS_SLEEP: groups off between two looks, and the longest wait of a look for a stable clock
 * (a returning source is seen at most RX_SLEEP_MS later than by an awake receiver)
 */
#define RX_SLEEP_MS (500u - CHIP_PWR_UP_MS)
#define RX_LOOK_MS  60u
/* RXS_OOR looks at the clock and for the lit backlight (the card's delay) this often */
#define RX_OOR_LOOK_MS 100u
#define RX_SETTLE_MS   2u /* after the PHY lock, before the lane check (design) */
/* DP builds: period of the count look at a clock of the receive path's own */
#define RX_FREE_POLL_MS 100u
/*
 * analog-CDR path, data lanes off the clock lane
 * (9 of 20 relocks at 209.25 MHz failed
 * the first lane check with the VCO beside the clock, a new lock of the same row mostly passed):
 * re-check RX_CDR_RECHECKS times RX_CDR_RECHECK_MS apart (late pull-in), then lock the row again
 * RX_CDR_RELOCKS times (procedure F again, as the reference repeats its PHY set) before the loss
 * of design:cdr-learning
 */
#define RX_CDR_RECHECKS   2u
#define RX_CDR_RECHECK_MS 10u
#define RX_CDR_RELOCKS    3u
/* HDMI mode flag (seq/rx_mac_verify.tsv step 23) */
#define RX_HDMI_MS 130u
/* V sync seen (seq/rx_mac_verify.tsv step 26) */
#define RX_SYNC_MS 100u
/*
 * data without syncs, at a steady clock, is the source's only after so many PHY locks in a
 * row: a lock that reads the lanes wrong looks the same, and no clock event would end its refusal.
 * Only syncs begin the row again: an input refused once is refused at its next lock at once
 */
#define RX_SYNC_LOCKS 3u
/*
 * deep colour ends without a depth code for so long (more than four fields, 167 ms at
 * 24 Hz). Below 256 ms with a late look: only the low byte of the tick is kept
 */
#define RX_CODE_GONE_MS 200u
/* AVI / control packet (seq/rx_mac_verify.tsv step 30) */
#define RX_PKT_MS       130u
#define RX_STEP_POLL_MS 5u /* look period of a shown picture, and of a held path */
/*
 * look period of the verify and of the measure. A V sync counts only after a look that saw
 * its flag at 0 again (ip/measure), so each one takes two looks: at 5 ms (5-6 ms apart) the measure
 * missed frames of a 60 Hz input, two in each lock (bl-180r, docs/event_path.md 19)
 */
#define RX_LOCK_POLL_MS   RX_NEXT_TICK_MS
#define RX_SAME_NEEDED    3u   /* equal measures before the timing is published (design) */
#define RX_FRAMES         3u   /* frame wait = RX_FRAMES frame periods + slack (design) */
#define RX_FRAME_SLACK_MS 20u  /* added to the frame wait (design) */
#define RX_FRAME_MIN_MS   50u  /* frame wait floor (design) */
#define RX_FRAME_MAX_MS   600u /* frame wait ceiling, also the wait without a rate (design) */

/*
 * sub-steps (rx.step) of RXS_WAIT_CLK, RXS_PHY, RXS_VERIFY, RXS_MEASURE, RXS_SLEEP and RXS_OOR;
 * rx_go starts each at 0 (numbering)
 */
#define RX_STEP_FIRST 0u
#define RXC_FREE      1u /* DP builds: the receive path's own clock is left alone */
#define RXP_BEGIN     0u
#define RXP_LOCK      1u
#define RXP_LEARN     2u
#define RXV_LANES     0u
#define RXV_SIGNAL    1u
#define RXV_SYNC      2u
#define RXV_PACKETS   3u
#define RXV_DEEP      4u /* deep colour: its pixel clock starts */
#define RXM_START     0u
#define RXM_POLL      1u
#define RXM_WINDOW    2u
#define RXZ_OFF       0u
#define RXZ_UP        1u
#define RXZ_LOOK      2u
#define RXO_CARD      0u
#define RXO_STAY      1u

static struct {
	uint8_t state;      /* RXS_* */
	uint8_t step;       /* sub-step of the state: RXC_*, RXP_*, RXV_*, RXM_* */
	uint8_t err;        /* last E_* (HR byte 05) */
	uint8_t tries;      /* power tries in a row; above RX_TRIES: slow retry looks left */
	uint8_t same_count; /* measures in a row equal to the reference */
	uint8_t field;      /* SVC_FIELD_* of the reference */
	uint8_t field_now;  /* SVC_FIELD_* the field check of the newest pop gave */
#if POLICY_BOB
	uint8_t looks;    /* results of the active window in this round (rx_field_starts()) */
	uint8_t late;     /* MEASURE_LATE_*: whose V sync comes a line later */
	uint8_t flip;     /* SVC_FIELD_FLIP or 0 */
	uint16_t v_first; /* the lowest and the highest V start of the round */
	uint16_t v_last;
#endif
	uint8_t rearms;     /* INT0 re-arms in the storm window */
	bool poll;          /* storm guard active: INT0 off, the service polls */
	uint8_t signal;     /* HDMIRX_SIGNAL_* */
	uint8_t bits;       /* of a component sent for one measured pixel (rx_repeated()) */
	uint8_t band;       /* TMDS band row, TMDS_BAND_NONE outside every band */
	uint16_t t_step;    /* tick when the state or sub-step began */
	uint16_t t_meas;    /* tick of the measure start: the MEAS_SETTLE_MS window */
	uint16_t t_storm;   /* tick when the storm window began */
	uint16_t clk_count; /* clock detector count of the stable clock */
	uint16_t rate_100khz;
	uint16_t frame_wait; /* ms: wait for the active window, rx_frame_wait_ms() */
	uint16_t lanes[HDMIRX_LANE_CLOCK + 1u]; /* lane counts, index HDMIRX_LANE_* */
	uint8_t avi[HDMIRX_AVI_BYTES];          /* AVI data bytes 1-5 */
	uint8_t no_avi;                 /* the input is taken without an AVI (rx_avi_none()) */
	struct video_timing measured;   /* newest measure result */
	struct video_timing reference;  /* result the next one is compared with */
	struct video_window active_win; /* active window of the published timing */
	bool quiet;       /* level-2 re-set running (EV_IN_QUIET posted, EV_IN_SHOW not yet) */
	uint16_t t_quiet; /* tick when the level-2 re-set began */
	bool link_up; /* last publish = new timing (design:cdr-learning first window; no level 2) */
	bool have_input; /* a timing is published (RXS_LOCKED / RXS_GLITCH since rx_publish()) */
	uint16_t t_park; /* RXS_GLITCH entry: the picture went black there (rx_glitch()) */
	uint8_t cdr_row; /* row of the newest analog-path lane-check loss, TMDS_BAND_NONE = none */
	uint8_t cdr_tries; /* analog-path lane re-checks and relocks (RX_CDR_*) */
	uint8_t sync_bad;  /* locks in a row that gave data without syncs (RX_SYNC_LOCKS) */
#if HDMIRX_DEEP_IMAGE
	uint8_t bpc;      /* bits per component of the source, 8 without a depth code */
	uint8_t deep_bad; /* no pixel clock for its deep colour: refused until the link is lost */
	uint8_t t_code;   /* low byte of the tick of the last look with a depth code */
#endif
#if HDMI2_IMAGE
	uint8_t port_found; /* what the connector in use has shown in its turn, RX_PORT_* */
	uint8_t port_came;  /* set-up for a connector just come to; its hot plug is high already */
	uint16_t t_port;    /* tick when the turn of the connector in use began */
	uint16_t port_ms;   /* and how long it lasts without a source, RX_PORT_*_MS */
#endif
} XDATA rx;

/*
 * the published timing (svc/svc.h): written here only, then EV_IN_TIMING to SVC_DISP (svc_in; a DP
 * build: svc_in_hdmi, shown through svc/svc_input.c)
 */
struct svc_in_timing XDATA SVC_IN_HDMI;

static uint16_t rx_since(uint16_t t)
{
	return (uint16_t)(k_now16() - t);
}

#if HDMIRX_DEEP_IMAGE
#define rx_is_deep() (rx.bpc > HDMIRX_BPC_8)

/*
 * the depth of the source is taken, 8 bits without a code; 1 = refused: deep colour has a path of
 * its own for RGB and YCbCr 4:4:4 with 10 and 12 bits (design:hdmi-deep). No bool here: it takes a
 * RAM bit, and DP images have none left
 */
static uint8_t rx_depth_bad(uint8_t bpc)
{
	if (bpc == HDMIRX_BPC_UNKNOWN)
		bpc = HDMIRX_BPC_8;
	rx.bpc = bpc;
	if (bpc == HDMIRX_BPC_8)
		return 0u;
	if (bpc > HDMIRX_BPC_12 || rx.deep_bad != 0u ||
	    (rx.avi[AVI_COLOUR_BYTE] & AVI_COLOUR_MASK) == AVI_COLOUR_422)
		return 1u;
	return 0u;
}

static void rx_deep_lost(void)
{
	hdmirx_deep_off();
	rx.deep_bad = 0u;
}

/*
 * The depth code can come later than the AVI the verify waits for (after a
 * source loss more than 100 ms later), and a source without one is 8 bits: so the measure and the
 * locked state look again, and another depth has the format verified anew. So has a code that is
 * gone for RX_CODE_GONE_MS: a source can go back to 8 bits without one, on the same clock
 */
static uint8_t rx_depth_late(void)
{
	uint8_t now = (uint8_t)k_now16();
	uint8_t bpc;

	bpc = hdmirx_mac_colour_depth();
	if (bpc != HDMIRX_BPC_UNKNOWN) {
		rx.t_code = now;
		return bpc ^ rx.bpc;
	}
	if (!rx_is_deep() || (uint8_t)(now - rx.t_code) < RX_CODE_GONE_MS)
		return 0u;
	return 1u;
}

/* a rate or count of the TMDS clock as that of the pixel clock; bits: sent for one pixel */
#define RX_PIXEL(tmds, bits) deep_pixel(tmds, bits)
#define RX_BPC               rx.bpc
#define RX_IN_DEEP()         (SVC_IN_HDMI.deep = rx_is_deep())
#else
#define rx_is_deep()         false
#define rx_depth_bad(bpc)    ((bpc) != HDMIRX_BPC_UNKNOWN && (bpc) != HDMIRX_BPC_8)
#define rx_deep_lost()       ((void)0)
#define RX_PIXEL(tmds, bits) ((tmds) / (uint8_t)((bits) / HDMIRX_BPC_8))
#define RX_BPC               HDMIRX_BPC_8
#define RX_IN_DEEP()         ((void)0)
#define hdmirx_deep_off()    ((void)0)

/* a depth this image refuses, with a code that came late or a source that changed on its clock */
static uint8_t rx_depth_late(void)
{
	uint8_t bpc;

	bpc = hdmirx_mac_colour_depth();
	if (rx_depth_bad(bpc))
		return 1u;
	return 0u;
}
#endif

/*
 * Something of the source's packets came after the verify took it: another depth code, or the first
 * AVI of an input taken without one. Under a shown picture the packet watch compares that AVI
 * (glitch_avi_changed()), so one that says the same changes nothing there
 */
static uint8_t rx_packets_late(void)
{
	if (rx.signal != HDMIRX_SIGNAL_HDMI)
		return 0u;
	if (rx.no_avi != 0u && !svc_hdmi_glitch_is_shown() &&
	    hdmirx_mac_avi_repeat() != HDMIRX_AVI_NO_BYTE)
		return 1u;
	return rx_depth_late();
}

static void rx_wait(uint16_t ms)
{
	k_timer_start(TMR_HDMI, ms);
}

static void rx_go(uint8_t state, uint16_t ms)
{
	rx.state = state;
	rx.step = RX_STEP_FIRST;
	rx.t_step = k_now16();
	hr_state(state, rx.err);
	svc_hdmi_ring_ev(state, rx.err, &rx.measured); /* LAB: the event ring, an observer */
	st_put8(ST_RX_ERR, rx.err);
	rx_wait(ms);
}

/*
 * window of the design:rx-rules storm guard: true when it was over and a new one has begun.
 * RXS_LOCKED calls it at every look: rx_arm() may not run there for longer than the 16-bit stamp
 * lasts (65.5 s)
 */
static bool rx_storm_window(void)
{
	if (rx_since(rx.t_storm) < RX_STORM_WINDOW_MS)
		return false;
	rx.t_storm = k_now16();
	rx.rearms = 0u;
	return true;
}

/* INT0 back on after a watch was set; storm guard design:rx-rules */
static void rx_arm(void)
{
	if (rx_storm_window()) {
		rx.poll = false;
		hr_flags(0u, HRF_POLL);
	}
	if (rx.poll)
		return;
	if (++rx.rearms > RX_REARM_MAX) {
		rx.poll = true;
		hr_flags(HRF_POLL, 0u);
		hr_inc8(HR_STORM);
		return;
	}
	hr_inc16(HR_REARMS);
	k_int0_arm();
}

static void rx_watch(uint8_t what)
{
	hdmirx_clkdet_watch(what);
	rx_arm();
}

/*
 * no detector interrupt before a PHY lock: procedure F of the analog-CDR path counts the VCO
 * with the detector (seq/rx_clkdet.tsv), an armed unstable watch would fire on that count;
 * a bit the INT0 handler already took goes too, else the next pass re-arms it in RXS_PHY
 * (review 2026-12-13 of the band5 commits); rx_phy_locked() arms the watch again
 */
static void rx_watch_off(void)
{
	hdmirx_clkdet_watch(CLKDET_WATCH_NONE);
	(void)k_tmds_take();
}

#if HDMI2_IMAGE
/*
 * Two HDMI connectors, one receiver (spec/board/rtd2556t_97.md "Which connector is shown"). A
 * connector without a source gives its turn to the other one: with the select on auto, and with a
 * connector selected too, before the panel goes dark (power.md D4: no dark panel beside a source).
 * One that sends keeps the receiver, whatever comes to the other. Asleep each look is a turn
 */

/*
 * so long the connector whose picture went, the selected one or the first one after a start
 * is waited for: a source that changes its mode is away for up to a second. The no-signal time ends
 * later: with both at once the light went off for 1.5 s beside a source
 */
#define RX_PORT_STAY_MS 1500u
/* the turn of a connector where nothing has been seen: each is looked at twice a second */
#define RX_PORT_LOOK_MS 250u

STATIC_ASSERT(RX_PORT_STAY_MS + RX_PORT_LOOK_MS + RX_PORT_LOOK_MS < PWR_NOSIGNAL_MS,
	      "the other connector has its turn before the panel goes dark");
STATIC_ASSERT(RX_PORT_LOOK_MS > RX_LOOK_MS, "a turn is longer than a look of a sleeping receiver");

uint8_t XDATA svc_hdmi_sel;
uint8_t XDATA svc_hdmi_named;

/* rx.port_found (software codes) */
#define RX_PORT_NOTHING 0u
#define RX_PORT_VIDEO   1u /* video on its lanes, not measured yet */
#define RX_PORT_SHOWN   2u /* a picture or a refusal */

/* the connector in use as SVC_NAMED_*, and the one the select names: RX_PORT_SEL not with auto */
#define RX_PORT_NOW ((uint8_t)(RX_PORT3 ? SVC_NAMED_HDMI2 : SVC_NAMED_HDMI))
#define RX_PORT_SEL ((uint8_t)(svc_hdmi_sel - SVC_INPUT_HDMI))

static void rx_port_begin(uint16_t ms)
{
	rx.t_port = k_now16();
	rx.port_ms = ms;
}

/* the connector in use may give its turn away; not in a Standby, whose source is waited for */
#define rx_port_may() (RX_STANDBY ? 0u : 1u)

/* its turn is over */
static uint8_t rx_port_over(void)
{
	if (rx_port_may() == 0u || rx_since(rx.t_port) < rx.port_ms)
		return 0u;
	return 1u;
}

/* the verbs of the receiver to the other connector; its detector is unwatched (rx_port()) */
static void rx_port_swap(void)
{
	hdmirx_port_select(RX_PORT_NOW ^ 1u);
	hr_put8(HR_PORT, RX_PORT_NOW);
	rx.port_found = RX_PORT_NOTHING;
	rx.port_ms = RX_PORT_LOOK_MS;
}

/*
 * the other connector's turn: its set-up from the power groups on. The hot plug of both is high
 * once RXS_HPD is over, so its low time is not waited for again
 */
static void rx_port_next(void)
{
	rx_watch_off();
	rx_port_swap();
	if (rx.state > RXS_HPD)
		rx.port_came = 1u;
	chip_pwr_again(); /* the steps from the first one; the groups stay on */
	rx_go(RXS_PWR, RX_NEXT_TICK_MS);
}

/*
 * a picture or a refusal: this connector has the name now. Found beside the selected one, the
 * select is auto from now on (power.md D4)
 */
static void rx_port_found(void)
{
	rx.port_found = RX_PORT_SHOWN;
	svc_hdmi_named = RX_PORT_NOW;
	if (svc_hdmi_sel != SVC_INPUT_AUTO && RX_PORT_SEL != RX_PORT_NOW)
		svc_hdmi_sel = SVC_INPUT_AUTO;
}

/*
 * its source went: it is waited for, from the no-signal origin on, which is up to a second old
 * (rx_input_gone()); without one that was seen the turn goes on
 */
static void rx_port_lost(void)
{
	if (rx.port_found != RX_PORT_SHOWN)
		return;
	rx.port_found = RX_PORT_NOTHING;
	rx_port_begin(RX_PORT_STAY_MS);
	rx.t_port = rxp.t_nosig;
}

/*
 * the first video of a turn: the measure has the time it needs, with a failed one or two, before
 * the turn ends or the panel goes dark. Once in a turn: a source that is never measured is no
 * picture
 */
static void rx_port_video(void)
{
	if (rx.port_found != RX_PORT_NOTHING)
		return;
	rx.port_found = RX_PORT_VIDEO;
	rxp.t_nosig = k_now16();
	rx_port_begin(RX_PORT_STAY_MS);
}

/* the set-up is over, the turn begins; true: a connector just come to (rx_st_hpd()) */
static bool rx_port_up(void)
{
	rx.t_port = k_now16();
	if (rx.port_came != 0u) {
		rx.port_came = 0u;
		return true;
	}
	rx.port_ms = RX_PORT_STAY_MS;
	return false;
}

/*
 * the hot plug goes low now (rx_replug()): a set-up under way waits for its low time. Return: true
 * when there is one, which raises the line at its end
 */
static bool rx_port_low(void)
{
	if (rx.port_came == 0u)
		return false;
	rx.port_came = 0u;
	if (rx.state == RXS_HPD)
		rx_wait(RX_HPD_LOW_MS);
	return true;
}

/* at most the time that is left of a turn */
static uint16_t rx_port_left(uint16_t ms)
{
	uint16_t gone = rx_since(rx.t_port);

	if (rx_port_may() == 0u)
		return ms;
	if (gone >= rx.port_ms)
		return RX_NEXT_TICK_MS;
	gone = rx.port_ms - gone;
	return gone < ms ? gone : ms;
}

#define RX_PORT_CAME (rx.port_came != 0u)
#else
#define rx_port_may()    0u
#define rx_port_over()   0u
#define rx_port_swap()   ((void)0)
#define rx_port_next()   ((void)0)
#define rx_port_found()  ((void)0)
#define rx_port_lost()   ((void)0)
#define rx_port_video()  ((void)0)
#define rx_port_up()     false
#define rx_port_low()    false
#define rx_port_left(ms) (ms)
#define RX_PORT_CAME     false
#endif

/*
 * ms until the next no-signal step (svc/svc_hdmi_pwr.c) or the other connector's turn, at least one
 * tick; RX_NOSIGNAL_MS with a published timing
 */
static uint16_t rx_nosig_left(void)
{
	if (rx.have_input)
		return RX_NOSIGNAL_MS;
	return rx_port_left(svc_hdmi_pwr_left());
}

/* P11: the display's power group goes last, after the clocks (the order) */
#if CHIP_SLEEP_DISPLAY
static void rx_display_off(void)
{
	pnl_group_gone();
	chip_pwr_down(CHIP_PWR_DISPLAY);
}
#else
#define rx_display_off() ((void)0)
#endif

/*
 * RXS_SLEEP (spec/power/power.md P9): the receiver's power groups off until the next look. The
 * clock detector reports no source without them, so nothing is watched
 */
static void rx_sleep(void)
{
	rx_watch_off();
	svc_dp_rx_off();
	svc_vga_rx_off();
	chip_pwr_down(CHIP_PWR_HDMI_RX);
	/* not after a key wake (the panel needs the RUN clock), not with a USB-C source attached */
	if (RX_MAY_SLEEP) {
		svc_clk_sleep(); /* P10 */
		rx_display_off();
	}
	rx_go(RXS_SLEEP, RX_SLEEP_MS);
}

/* in RXS_WAIT_CLK: the hold of svc_input_hdmi_free(); a constant 0 without the DP receiver */
#if SILMA_DP
#define RX_ON_FREE (rx.step == RXC_FREE)
#else
#define RX_ON_FREE false
#endif

/* the detector watch of RXS_WAIT_CLK */
#define RX_WAIT_WATCH (RX_ON_FREE ? CLKDET_WATCH_NONE : CLKDET_WATCH_STABLE)

/*
 * detector armed for "count stable"; the wait ends at the next no-signal step (rx_power_save). In
 * power saving with the display clock stopped the receiver sleeps instead.
 */
static void rx_wait_clock(void)
{
	uint16_t ms = rx_nosig_left();

	/*
	 * power.md C3: a source gone for the no-signal time ends the CEC standby, not the saving;
	 * OF2: nor does it end an off by the POWER key
	 */
	if (RX_STANDBY && !RX_KEY_OFF && rx_since(rxp.t_nosig) >= PWR_NOSIGNAL_MS)
		rxp.st &= (uint8_t)~RXPW_STANDBY;
	if (RX_MAY_SLEEP) {
		rx_sleep();
		return;
	}
	if (rx_port_over() != 0u) { /* also after a lock that failed again and again */
		rx_port_next();
		return;
	}
	(void)k_tmds_take();
	if (RX_STANDBY) {
		/* power.md C2: the clock is there, a look at it every RX_SLEEP_MS */
		rx_watch(CLKDET_WATCH_NONE);
		rx_go(RXS_WAIT_CLK, RX_SLEEP_MS);
		rx.t_step = (uint16_t)(rx.t_step - RX_NOSIGNAL_MS);
		return;
	}
	if (svc_input_hdmi_free()) {
		rx_watch(CLKDET_WATCH_NONE); /* its interrupt would come again and again */
		rx_go(RXS_WAIT_CLK, RX_FREE_POLL_MS);
		rx.step = RXC_FREE;
		return;
	}
	rx_watch(CLKDET_WATCH_STABLE);
	if (ms > RX_NOSIGNAL_MS)
		ms = RX_NOSIGNAL_MS;
	rx_go(RXS_WAIT_CLK, rx.poll ? RX_POLL_MS : ms);
}

/*
 * spec/power/power.md P2a, P2, KW4, KW6: the no-signal step (svc/svc_hdmi_pwr.c). In any state that
 * is still looking for a timing: an input outside the mode list (RXS_OOR) keeps the panel on and
 * shows no card, a published one too (in a DP build only an HDMI input that may be shown,
 * svc_input_hdmi_counts(), power.md D3), and so do the tries before the clock wait
 */
static void rx_power_save(void)
{
	if (svc_hdmi_pwr_look() ||
	    ((rx.have_input || rx.state == RXS_OOR) && svc_input_hdmi_counts()) ||
	    (rx.state < RXS_WAIT_CLK && rx.tries < RX_TRIES))
		return;
	svc_hdmi_pwr_step();
}

/*
 * spec/power/power.md P4a: the wake at the measure start; the no-signal time starts again here,
 * so a measure that ends without a timing shows the card and saves again only after the full
 * times (no quick panel power cycle)
 */
static void rx_wake_early(void)
{
	rxp.t_nosig = k_now16();
	svc_hdmi_pwr_wake(); /* rxp.st = 0 */
}

/*
 * The published timing is gone (every EV_IN_LOST path): searching LED, the no-signal time starts
 * (spec/power/power.md P1). From RXS_GLITCH it counts from the glitch entry: the picture is black
 * since then (a source display off, its count held, escalates GLITCH_ESCALATE_MS later,
 *). The published record says so (the OSD info rows show dashes); its timing
 * stays for rx_publish()'s same-rate look.
 */
static void rx_input_gone(void)
{
	if (!rx.have_input)
		return;
	rx.have_input = false;
	SVC_IN_HDMI.known = false;
	if (!svc_input_hdmi_counts())
		return; /* DP build: not shown, so no picture went (power.md D3) */
	rxp.t_nosig = (rx.state == RXS_GLITCH) ? rx.t_park : k_now16();
	rxp.st &= (uint8_t)~RXPW_CARDED;
	k_post(SVC_LED, EV_RUN);
}

/*
 * The on-line timing watch of INT0 (design:events E1, chip_hdmi_irq_watch()) runs exactly while a
 * picture is shown in RXS_LOCKED, when the glitch triggers count (design:glitch): EV_DISP_ARMED
 * arms it (svc_disp's arm block has just cleared the flags), every way out of the shown picture
 * masks it, and EV_MEAS arms what is left after its look.
 */
static void rx_meas_watch(void)
{
	chip_hdmi_irq_watch(rx.state == RXS_LOCKED && svc_hdmi_glitch_is_shown());
}

/* the picture no longer counts as shown: the glitch triggers and the INT0 watch stop */
static void rx_unshow(void)
{
	if (svc_hdmi_glitch_is_shown())
		chip_hdmi_irq_watch(false);
	svc_hdmi_glitch_shown(false);
}

/* RXS_LOST: video out off, widest window, detector restarted, back to RXS_WAIT_CLK */
static void rx_lost(uint8_t err)
{
	rx.err = err;
	rx.same_count = 0u;
	rx.cdr_tries = 0u;
	rx_unshow();
	svc_hdmi_glitch_unmute(); /* another source may come */
	rx.quiet = false;
	svc_hdmi_lq_stop();
	svc_hdmi_lab_drop();
	svc_hdmi_tcrc_drop();
	hr_state(RXS_LOST, err);
	hr_inc16(HR_LOSSES);
	svc_hdmi_ring_ev(LAB_RING_EV_LOSS, err, &rx.measured);
	hr_flags(0u, HRF_CLOCK | HRF_PHY | HRF_LINK | HRF_HDMI);
	hr_time(HR_T_LOSS);
	hdmirx_mac_video_out(false);
	rx_deep_lost();
	hdcp_rx_lost(); /* key ready off: the next Aksv computes afresh (spec/hdcp/README.md H9) */
	svc_input_hdmi_idle(err); /* DP build: a barred DP input may have the receive path again */
	svc_input_hdmi(EV_IN_LOST);
	rx_input_gone();
	rx_port_lost();
	hdmirx_clkdet_init(); /* also the loss restart (INTERFACES section 5) */
	rx_wait_clock();
}

#if SVC_RX_REPLUG
/*
 * EV_REPLUG (design:vrr): variable refresh or Turn picture switched, or no frame memory answered
 * (svc/svc_mem.c). The hot-plug line goes low, the EDID gets or loses its AMD VRR block or the
 * timings of 70 to 75 Hz, and the lock is made anew: a source that takes no notice of the line gets
 * the new setting too. The line rises as at the start, in RXS_HPD, or with the next look of a
 * receiver that sleeps (rx_st_sleep()). Before the first rise the new bytes are enough
 */
#define REPLUG_VRR() (svc_set_get(SV_FREESYNC) != 0u ? EDID_FEAT_VRR : 0u)
#if SILMA_FRAMEMEM
#define REPLUG_NO_MEMORY() (svc_mem_state == MEM_FAILED)
#else
#define REPLUG_NO_MEMORY() 0
#endif
static void rx_replug(void)
{
	board_hdmi_hpd(false);
	/*
	 * what only a rate of the panel's own shows comes out of the memory and cannot be turned. A
	 * copy that does not read back: not served, ERR_EDID is set (ip/ddc/ddc_feat.c). Two calls:
	 * a variable for the features costs a byte of XDATA
	 */
	if (REPLUG_NO_MEMORY() || svc_set_get(SV_PICTURE_TURN) != 0u)
		(void)ddc_edid_features(REPLUG_VRR() | EDID_FEAT_NO_FAST);
	else
		(void)ddc_edid_features(REPLUG_VRR());
	ddc_second();
	if (rx_port_low() || rx.state <= RXS_HPD)
		return;
	if (rx.state == RXS_SLEEP) {
		rx_sleep(); /* the whole time again, also from a look that has begun */
		return;
	}
	if (rx.state > RXS_WAIT_CLK)
		rx_lost(E_OK);
	if (rx.state == RXS_SLEEP || rx_port_low())
		return;
	rx_watch_off();
	rx_go(RXS_HPD, RX_HPD_LOW_MS);
}

#define rx_hpd_back() board_hdmi_hpd(true)
#else
#define rx_replug()   ((void)0)
#define rx_hpd_back() ((void)0)
#endif

#if HDMI2_IMAGE
#define RX_MEASURE_SRC (RX_PORT3 ? MEASURE_SRC_HDMI2 : MEASURE_SRC_HDMI)

/*
 * EV_RX_PORT: another select. Auto keeps the connector in use, and one without a picture has only a
 * short turn left. A selected one that is not in use takes the receiver at once: the other one ends
 * as at a loss, with its detector unwatched (kernel/isr_exint0.c counts on its enables being 0);
 * terminations and hot plug stay, so its source notices nothing and the way back needs no new list
 * of timings. The selected one is set up from its power groups on, in a receiver that sleeps with
 * the next look. Before the first set-up the choice alone is enough
 */
static void rx_port(void)
{
	if (svc_hdmi_sel == SVC_INPUT_AUTO) {
		if (rx.port_found == RX_PORT_NOTHING)
			rx.port_ms = RX_PORT_LOOK_MS;
		if (rx.state == RXS_WAIT_CLK)
			rx_wait(RX_NEXT_TICK_MS);
		return;
	}
	svc_hdmi_named = RX_PORT_SEL;
	if ((rxp.st & RXPW_SAVING) == 0u && !rx.have_input)
		rxp.t_nosig = k_now16(); /* the selected one has the whole no-signal time */
	if (RX_PORT_SEL == RX_PORT_NOW) {
		if (rx.port_found == RX_PORT_NOTHING)
			rx_port_begin(RX_PORT_STAY_MS);
		return;
	}
	if (rx.state > RXS_WAIT_CLK && rx.state != RXS_SLEEP)
		rx_lost(E_OK);
	if (RX_PORT_SEL == RX_PORT_NOW) {
		; /* the loss has ended the turn already (rx_wait_clock()) */
	} else if (rx.state == RXS_SLEEP) {
		rx_watch_off();
		rx_sleep(); /* the whole time again; its look is the other one's (rx_st_sleep()) */
	} else if (rx.state > RXS_OFF) {
		rx_port_next();
	} else {
		rx_port_swap();
	}
	rx_port_begin(RX_PORT_STAY_MS);
}
#else
#define RX_MEASURE_SRC MEASURE_SRC_HDMI
#define rx_port()      ((void)0)
#endif

/*
 * RXS_OOR: the input is outside M1b; stays until its clock is gone or leaves the window
 * (rx_st_oor()). It is a signal that cannot be shown, so it wakes a saving panel and ends a key
 * wake like a measured one (spec/power/power.md P4b): the refused card says why it is black
 */
static void rx_oor(uint8_t err)
{
	if (RX_STANDBY) {
		/* power.md C2: the source sends, nobody wants to see it */
		rxp.t_nosig = k_now16();
		rx_lost(err);
		return;
	}
	rx.err = err;
	rx.quiet = false;
	svc_hdmi_lq_stop();
	svc_hdmi_lab_drop();
	svc_hdmi_tcrc_drop();
	svc_hdmi_lab_settled();
	rx_input_gone();
	rx_port_found();
	if (svc_input_hdmi_counts())
		rx_wake_early();
	hdmirx_mac_video_out(false);
	hdmirx_deep_off();
	svc_input_hdmi_idle(err); /* DP build: not showable, the receive path is not needed */
	svc_input_hdmi(EV_IN_LOST);
	hdmirx_clkdet_window(tmds_window_lo(rx.clk_count), tmds_window_hi(rx.clk_count));
	rx_watch(CLKDET_WATCH_UNSTABLE);
	rx_go(RXS_OOR, rx.poll ? RX_POLL_MS : RX_OOR_LOOK_MS);
}

/*
 * BL-166: the check polls fast while the boot clock steps run (MODE_BOOT, RUN at ~57 ms) and
 * display group A comes up (~44 ms) in an emu2 release boot; the 500 ms period held the receiver
 * start to ~513 ms after the MCU start. In RUN with group A down it keeps the 500 ms period: a
 * board without group A must not run the check every 5 ms for good (the release simulator smoke
 * test, group A absent, saw its passes move: a flash window open at its 400 ms look, /WP high).
 * The slow power retry after RX_TRIES failures looks at the same period, so the no-signal steps
 * (rx_power_save()) and a key wake do not wait for the retry (one 10 s wait asked for the card
 * and the power saving together, 12.6 s after a start on the emulator without the power groups)
 */
static void rx_st_off(void)
{
	uint8_t mode = k_get_mode();

	if (rx.tries > RX_TRIES) {
		rx.tries--;
	} else if (mode == MODE_BOOT) {
		rx_wait(RX_GA_POLL_MS);
		return;
	} else if (mode == MODE_RUN && k_display_up()) {
		/* MODE_RUN (design:rx-rules safe mode, debug hold-off), display group A up */
		rx_go(RXS_PWR, RX_NEXT_TICK_MS);
		return;
	}
	rx_wait(RX_OFF_POLL_MS);
}

static void rx_st_pwr(void)
{
	uint8_t result = chip_pwr_up_step(CHIP_PWR_HDMI_RX);

	if (result == STEP_DONE) {
		rx.tries = 0u;
		rx_go(RXS_INIT, RX_NEXT_TICK_MS);
	} else if (result != STEP_FAIL) {
		rx_wait(result);
	} else {
		rx.err = chip_pwr_error();
		/*
		 * No receiver register access without the groups (design:rx-rules power groups
		 * first): stay in RXS_OFF and retry, slowly after RX_TRIES failures; power saving
		 * applies then (rx_power_save()). Found in the M1b close review: RXS_OOR with the
		 * timer stopped was a dead end.
		 */
		rx_go(RXS_OFF, RX_RETRY_MS);
		if (++rx.tries >= RX_TRIES) {
			rx.tries = RX_TRIES + RX_SLOW_LOOKS;
			rx_wait(RX_OFF_POLL_MS);
		}
	}
}

static void rx_st_init(void)
{
	hdmirx_phy_init();
	hdmirx_mac_init(BOARD_HDMI_PORT);
	hdmirx_clkdet_init();
	chip_hdmi_irq_route(); /* INT0 class: only the detector's sources */
	/* HDCP 1.4 after every receiver init, which writes the HDCP enables 0 (design:hdcp) */
	(void)hdcp_rx_load();
	(void)k_tmds_take();
	hr_flags(HRF_INIT, 0u);
	svc_dp_rx_up(); /* the shared receive path is set: a DP build may answer its source now */
	svc_vga_rx_up();
	/* HPD has been low since crt0; the low time still counts from here (design) */
	rx_go(RXS_HPD, RX_PORT_CAME ? RX_NEXT_TICK_MS : RX_HPD_LOW_MS);
}

static void rx_st_hpd(void)
{
	hdmirx_phy_term(true);
	board_hdmi_hpd(true);
	hr_flags(HRF_HPD, 0u);
	hr_time(HR_T_HPD);
	if (!rx_port_up()) /* the no-signal time goes on over the turns of two connectors */
		rxp.t_nosig = k_now16();
	rx_wait_clock();
}

static void rx_clock_stable(void)
{
	hr_flags(HRF_CLOCK, 0u);
	hr_time(HR_T_CLOCK);
	svc_input_hdmi(EV_IN_STABLE);
	rx_go(RXS_PHY, RX_NEXT_TICK_MS);
}

/*
 * A clock without the interrupt: the detector keeps the count of a clock that is gone, at every
 * latch, over its restart and over the power-off of the receiver's groups; the
 * clock lane's own counter reads 0 without a clock (read with the groups on)
 */
static bool rx_clock_live(uint16_t count)
{
	return count != 0u &&
	       hdmirx_mac_lane_count(HDMIRX_LANE_CLOCK, tmds_rate_100khz(count)) != 0u;
}

/* the same for a count that must also be inside a band row */
static bool rx_clock_in_band(uint16_t count)
{
	return tmds_band(tmds_rate_100khz(count)) != TMDS_BAND_NONE && rx_clock_live(count);
}

static void rx_st_wait_clk(void)
{
	uint16_t count;
	uint16_t ms;

	/* a DP build's hold of a clock without data; after RX_NOSIGNAL_MS it is tried as below */
	if (RX_ON_FREE && rx_since(rx.t_step) < RX_NOSIGNAL_MS) {
		if (svc_input_hdmi_still(rx.clk_count)) {
			rx_power_save();
			rx_wait(RX_FREE_POLL_MS);
		} else {
			rx_wait_clock();
		}
		return;
	}
	if (rx.poll && rx_clock_live(hdmirx_clkdet_count())) {
		rx_clock_stable();
		return;
	}
	/* the end of a turn; a clock whose interrupt is missing, as below, is tried first */
	if (rx_port_over() != 0u) {
		if (rx_clock_in_band(hdmirx_clkdet_count())) {
			hdmirx_clkdet_watch(CLKDET_WATCH_NONE);
			rx_clock_stable();
		} else {
			rx_port_next();
		}
		return;
	}
	rx_power_save();
	if (rx.poll) {
		rx_arm(); /* leaves the storm guard when its window ended */
		rx_wait(RX_POLL_MS);
		return;
	}
	if (rx_since(rx.t_step) < RX_NOSIGNAL_MS) { /* a no-signal step came first */
		ms = (uint16_t)(RX_NOSIGNAL_MS - rx_since(rx.t_step));
		if (rx_nosig_left() < ms)
			ms = rx_nosig_left();
		rx_wait(ms);
		return;
	}
	/*
	 * No "count stable" interrupt within RX_NOSIGNAL_MS (seq/rx_clkdet.tsv). A
	 * live count inside a band row means the clock is there and only the interrupt is missing:
	 * go on without it (count 3654 at 28 restarts in a row, no stable
	 * interrupt). Otherwise restart the detector and watch again.
	 */
	count = hdmirx_clkdet_count();
	hr_put16(HR_COUNT_NOW, count);
	hr_det_state(HR_DET_STATE);
	if (rx_clock_in_band(count)) {
		hr_inc8(HR_POLL_LOCKS);
		hdmirx_clkdet_watch(CLKDET_WATCH_NONE);
		rx_clock_stable();
		return;
	}
	hr_inc8(HR_DET_RESTARTS);
	hdmirx_clkdet_init();
	rx_wait_clock();
}

/*
 * RXS_SLEEP: every RX_SLEEP_MS (or at a key wake) the groups come up for one look: the receiver's
 * init, then a stable clock within RX_LOOK_MS (else a live count inside a band row, as in
 * RXS_WAIT_CLK; the first count alone may be a part of one), then the PHY lock and the lane check.
 * HPD stays high. A look that finds no video ends in rx_wait_clock(), which sleeps again
 */
static void rx_st_sleep(void)
{
	uint8_t result;

	if (rx.step == RXZ_LOOK) {
		rx_watch_off();
		if (rx_clock_in_band(hdmirx_clkdet_count()))
			rx_clock_stable();
		else
			rx_wait_clock();
		return;
	}
	if (rx.step == RXZ_OFF) {
		if (!svc_clk_wake()) { /* P10: no look without the RUN clock, the next one tries */
			rx_sleep();
			return;
		}
		if (rx_port_may() != 0u)
			rx_port_swap(); /* each look is the other connector's */
		if (HR_ON) {            /* the detector without the groups, for the record */
			hr_put16(HR_COUNT_NOW, hdmirx_clkdet_count());
			hr_det_state(HR_DET_STATE);
		}
		rx.step = RXZ_UP;
	}
	result = chip_pwr_up_step(CHIP_PWR_HDMI_RX);
	if (result == STEP_FAIL) {
		rx.err = chip_pwr_error();
		rx_sleep(); /* again at the next look: nothing may use the receiver now */
	} else if (result != STEP_DONE) {
		rx_wait(result);
	} else {
		rx_st_init();
		hdmirx_phy_term(true);
		rx_hpd_back();
		rx_go(RXS_SLEEP, RX_LOOK_MS); /* not its HPD low time: HPD is high */
		rx.step = RXZ_LOOK;
		rx_watch(CLKDET_WATCH_STABLE);
	}
}

/* RXS_SLEEP, a detector interrupt: only a look waits for one */
static void rx_sleep_irq(uint8_t irq)
{
	if (rx.step != RXZ_LOOK)
		return;
	if ((irq & CLKDET_IRQ_STABLE) != 0u)
		rx_clock_stable();
	else
		rx_watch(CLKDET_WATCH_STABLE);
}

/* count -> rate -> band -> lock_begin; the lock steps follow (INTERFACES L6) */
static void rx_phy_begin(void)
{
	rx.clk_count = hdmirx_clkdet_count();
	if (rx.clk_count == 0u) {
		if (rx_since(rx.t_step) >= RX_COUNT_WAIT_MS)
			rx_lost(E_RX_STALE);
		else
			rx_wait(RX_NEXT_TICK_MS);
		return;
	}
	rx.rate_100khz = tmds_rate_100khz(rx.clk_count);
	rx.band = tmds_band(rx.rate_100khz);
	hr_count(rx.clk_count, rx.rate_100khz, rx.band);
	if (rx.band == TMDS_BAND_NONE) {
		rx_oor(E_RATE);
		return;
	}
	hdmirx_phy_lock_begin(rx.band, rx.clk_count);
	rx.step = RXP_LOCK;
	rx_wait(RX_NEXT_TICK_MS);
}

/* the PHY is locked: MAC side and tracking window, then the verify */
static void rx_phy_locked(void)
{
	/* MAC side of the lock (seq/rx_phy_lock.tsv), then the tracking window */
	hdmirx_mac_input_restart();
	hdmirx_clkdet_window(tmds_window_lo(rx.clk_count), tmds_window_hi(rx.clk_count));
	rx_watch(CLKDET_WATCH_UNSTABLE);
	hr_flags(HRF_PHY, 0u);
	hr_time(HR_T_PHY);
	hr2_learn(); /* the end of the learning: searched, cached or none (design:cdr-learning) */
	rx_go(RXS_VERIFY, RX_SETTLE_MS);
}

/* the search fails by its own bound before the quiet bound of the park counts the input lost */
STATIC_ASSERT(LEARN_SEARCH_BOUND_MS <= LQ_QUIET_BOUND_MS, "the search bound fits the quiet bound");

/* RXP_LEARN: the search or the cached cell (svc_hdmi_learn.c); past its bound the input is lost */
#if CHIP_RX_LINK_QUALITY
static void rx_phy_learn(void)
{
	uint8_t result = svc_hdmi_learn_step();

	if (result == STEP_FAIL) {
		rx_lost(E_RX_STALE);
		return;
	}
	if (result != STEP_DONE) {
		rx_wait(result);
		return;
	}
	/* LQ_QUIET_BOUND_MS again for the verify and measure of the return */
	rx.t_quiet = k_now16();
	rx_phy_locked();
}
#else
#define rx_phy_learn() rx_lost(E_RX_STALE) /* never reached: no search begins on this chip */
#endif

static void rx_st_phy(void)
{
	uint8_t result;
	bool search;

	if (rx.step == RXP_BEGIN) {
		rx_phy_begin();
		return;
	}
	if (rx.step == RXP_LEARN) {
		rx_phy_learn();
		return;
	}
	result = hdmirx_phy_lock_step();
	if (result == STEP_FAIL) {
		hr_inc16(HR_PHY_FAILS);
		rx_lost(hdmirx_phy_error());
		return;
	}
	if (result != STEP_DONE) {
		rx_wait(result);
		return;
	}
	hr_put8(HR_CDR_PATH, hdmirx_phy_cdr_path());
	/*
	 * (design:cdr-learning, design:readapt-timing; whether it pays off: LAB L2c): the
	 * grid search only under a level-2 park (rx.quiet: level 2 or a BAD first window,
	 * spec/video/lq_limits.tsv bad_proxy) or after an analog-path lane-check loss of this row
	 * (rx.cdr_row, rx_verify_lanes()), else the cached cell of this rate and row
	 * (spec/video/learn_limits.tsv cache_entries).
	 */
	search = rx.quiet || rx.cdr_row == rx.band;
	rx.cdr_row = TMDS_BAND_NONE;
	if (svc_hdmi_learn_begin(rx.rate_100khz, rx.band, search)) {
		hr2_learn(); /* the begin: HR2 learn_state SEARCH or CACHED while it runs */
		/* the search has its own bound, LEARN_SEARCH_BOUND_MS */
		rx.t_quiet = k_now16();
		rx.step = RXP_LEARN;
		rx_wait(RX_NEXT_TICK_MS);
		return;
	}
	rx_phy_locked();
}

/*
 * every data lane within 1/64 of the clock lane, counted by the same counter
 * (seq/rx_mac_verify.tsv, reference build format scan step)
 */
static void rx_verify_lanes(void)
{
	uint8_t lane;
	bool ok = true;

	rx.lanes[HDMIRX_LANE_CLOCK] = hdmirx_mac_lane_count(HDMIRX_LANE_CLOCK, rx.rate_100khz);
	for (lane = HDMIRX_LANE_RED; lane < HDMIRX_LANE_CLOCK; lane++) {
		rx.lanes[lane] = hdmirx_mac_lane_count(lane, rx.rate_100khz);
		/* two HR bytes per lane, in lane counter order */
		hr_put16((uint8_t)(HR_LANE_R + (uint8_t)(lane << 1)), rx.lanes[lane]);
		if (!tmds_lane_ok(rx.lanes[lane], rx.lanes[HDMIRX_LANE_CLOCK]))
			ok = false;
	}
	hr_put16(HR_LANE_CLK, rx.lanes[HDMIRX_LANE_CLOCK]);
	if (!ok && hdmirx_phy_on_analog() && rx.cdr_tries < RX_CDR_RECHECKS + RX_CDR_RELOCKS) {
		rx.cdr_tries++;
		if (rx.cdr_tries <= RX_CDR_RECHECKS) {
			rx_wait(RX_CDR_RECHECK_MS); /* the lane check again */
			return;
		}
		rx_watch_off();
		rx_go(RXS_PHY, RX_NEXT_TICK_MS);
		return;
	}
	if (!ok) {
		/*
		 * design:cdr-learning: data lanes off the clock on the analog-CDR path
		 * (band_cols.tsv path ANALOG) are the worst bad first second of the row, lost
		 * before any LQ window: the next lock of the row searches. (run
		 * 20261211T171048, D209 row B4A: lanes 117 vs clock 133 on every link, cache misses
		 * only, no search ever ran). The CMU path keeps the link-up rule (a Pi power-off
		 * also ends in E_CDR there).
		 */
		rx.cdr_row = hdmirx_phy_on_analog() ? rx.band : TMDS_BAND_NONE;
		rx_lost(E_CDR);
		return;
	}
	rx.cdr_tries = 0u;
	rx.no_avi = 0u;
	hdmirx_mac_detect_restart();
	rx.step = RXV_SIGNAL;
	rx.t_step = k_now16();
	rx_wait(RX_LOCK_POLL_MS);
}

static void rx_video_on(void)
{
	hdmirx_mac_video_out(true);
	if ((rx.avi[AVI_COLOUR_BYTE] & AVI_COLOUR_MASK) != AVI_COLOUR_RGB)
		hdmirx_mac_porch_ycc();
	hr_flags((uint8_t)(HRF_LINK | (rx.signal == HDMIRX_SIGNAL_HDMI ? HRF_HDMI : 0u)), 0u);
	hr_time(HR_T_INPUT);
	rx_go(RXS_MEASURE, RX_NEXT_TICK_MS);
}

/*
 * AVI: RGB, YCbCr 4:4:4 or 4:2:2 (design:ycc); general control packet: 8 bpc or none (a 4:2:2
 * source sends its 12 bits in the same 24, without a depth code). E_OK, the refusal or E_PKT (no
 * AVI since the last detection restart, and not taken without one yet). Images with
 * HDMIRX_DEEP_IMAGE take 10 and 12 bits (design:hdmi-deep)
 */
static uint8_t rx_format(void)
{
	uint8_t bpc;

	if (hdmirx_mac_avi(rx.avi))
		rx.no_avi = 0u;
	else if (rx.no_avi == 0u)
		return E_PKT;
	hr_avi(rx.avi);
	bpc = hdmirx_mac_colour_depth();
	hr_put8(HR_BPC, bpc);
	if ((rx.avi[AVI_COLOUR_BYTE] & AVI_COLOUR_MASK) == AVI_COLOUR_MASK)
		return E_FMT_CS;
	if (rx_depth_bad(bpc))
		return E_FMT_DEPTH;
	return E_OK;
}

#if HDMIRX_DEEP_IMAGE
/*
 * the start of the pixel clock, then the video path with the deep colour path on. DP builds: a DP
 * stream makes its clock by the same generator, so this goes on only while the receive path is the
 * HDMI input's (svc_input_hdmi_path(), as for the measure). Until then the packets are looked at
 * again, and the clock starts anew
 */
static void rx_verify_deep(void)
{
	uint8_t r = HDMIRX_DEEP_BUSY;

	if (svc_input_hdmi_path() == SVC_PATH_HDMI)
		r = hdmirx_deep_step(rx.rate_100khz, rx.bpc);
	else
		rx.step = RXV_PACKETS;
	if (r == HDMIRX_DEEP_FAIL) {
		/* refused, and not tried again on this link (rx_st_oor()) */
		rx.deep_bad = 1u;
		rx_oor(E_FMT_DEPTH);
	} else if (r == HDMIRX_DEEP_OK) {
		rx_video_on();
		hdmirx_deep_on();
	} else {
		rx_wait(RX_STEP_POLL_MS);
	}
}

STATIC_ASSERT(RX_STEP_POLL_MS > HDMIRX_DEEP_STEP_MS, "the PLL's time after each step");
#else
#define rx_verify_deep() ((void)0)
#endif

/*
 * No AVI InfoFrame, from a DVI source or an HDMI one that sends none (design:range): RGB, no
 * repetition, no picture aspect, no video code (so full range), not the last source's
 */
static void rx_avi_none(void)
{
	rx.no_avi = 1u;
	hdmirx_mac_avi_none(rx.avi);
}

STATIC_ASSERT(AVI_COLOUR_RGB == 0u && AVI_VIC_IT == 0u, "AVI bytes of 0: RGB, full range");

static void rx_verify_packets(void)
{
	uint8_t err;

	if (rx.signal != HDMIRX_SIGNAL_HDMI) {
		rx_avi_none();
		(void)rx_depth_bad(HDMIRX_BPC_8);
		hdmirx_deep_off();
		rx_video_on(); /* DVI: RGB 8 bpc by definition */
		return;
	}
	err = rx_format();
	if (err == E_PKT) {
		if (rx_since(rx.t_step) < RX_PKT_MS) {
			rx_wait(RX_LOCK_POLL_MS);
			return;
		}
		rx_avi_none();
		err = rx_format(); /* the depth has a packet of its own */
	}
	if (err != E_OK) {
		rx_oor(err); /* a colour format or depth nobody takes here */
		return;
	}
	hdmirx_deep_off(); /* another depth or clock starts anew */
	if (rx_is_deep()) {
		rx.step = RXV_DEEP;
		rx_verify_deep();
		return;
	}
	rx_video_on();
}

/* signal kind (DVI after RX_HDMI_MS without the HDMI flag), then R G B H V seen */
static void rx_st_verify(void)
{
	uint8_t seen;

	if (rx.step == RXV_LANES) {
		rx_verify_lanes();
		return;
	}
	if (rx.step == RXV_PACKETS) {
		rx_verify_packets();
		return;
	}
	if (HDMIRX_DEEP_IMAGE && rx.step == RXV_DEEP) {
		rx_verify_deep();
		return;
	}
	if (rx.step == RXV_SIGNAL) {
		/* mode bit once, from the final kind (key P02.AF.dvi) */
		rx.signal = hdmirx_mac_signal(rx_since(rx.t_step) >= RX_HDMI_MS);
		hr_put8(HR_SIGNAL, rx.signal);
		if (rx.signal != HDMIRX_SIGNAL_NONE) {
			rx.step = RXV_SYNC;
			rx.t_step = k_now16();
		}
		rx_wait(RX_LOCK_POLL_MS);
		return;
	}
	seen = hdmirx_mac_sync_seen();
	hr_put8(HR_SEEN, seen);
	if ((seen & (HDMIRX_SEEN_DATA | HDMIRX_SEEN_SYNCS)) ==
	    (HDMIRX_SEEN_DATA | HDMIRX_SEEN_SYNCS)) {
		rx.sync_bad = 0u;
		rx.step = RXV_PACKETS;
		rx.t_step = k_now16();
		rx_wait(RX_NEXT_TICK_MS);
	} else if (rx_since(rx.t_step) < RX_SYNC_MS) {
		rx_wait(RX_LOCK_POLL_MS);
	} else if ((seen & HDMIRX_SEEN_DATA) != HDMIRX_SEEN_DATA) {
		rx_lost(E_VIDEO);
	} else if (++rx.sync_bad < RX_SYNC_LOCKS) {
		rx_lost(E_FMT); /* the PHY again first */
	} else {
		rx_oor(E_FMT); /* data without both syncs: DE-only input, not M1b */
	}
}

/*
 * RX_FRAMES frame periods + slack, inside RX_FRAME_MIN_MS..RX_FRAME_MAX_MS (design); the frame
 * period by the long division (few quotient bits, lib/long_div.h)
 */
static uint16_t rx_frame_wait_ms(void)
{
	uint32_t ms = RX_FRAME_MAX_MS;

	LDIV.d = rx.reference.pixel_khz;
	if (LDIV.d != 0u) {
		LDIV.n = (uint32_t)rx.reference.h_total * rx.reference.v_total;
		long_div_far();
		ms = LDIV.q * RX_FRAMES + RX_FRAME_SLACK_MS;
	}
	if (ms < RX_FRAME_MIN_MS)
		ms = RX_FRAME_MIN_MS;
	if (ms > RX_FRAME_MAX_MS)
		ms = RX_FRAME_MAX_MS;
	return (uint16_t)ms;
}

/* byte copy between XDATA structs (no generic pointer, no runtime helper) */
/* the newest result becomes the reference */
static void rx_take_reference(void)
{
	XDATA_COPY(rx.reference, rx.measured);
	rx.field = rx.field_now;
}

/* both field latches cleared: the next look is two input V syncs or more away (design:interlace) */
static void rx_field_clear(void)
{
	hdmirx_mac_field_clear();
	measure_field_clear();
}

#if POLICY_BOB
/* before a measure: nothing known of the fields (the first pop has a field check, design:interlace)
 */
static void rx_field_begin(void)
{
	rx_field_clear();
	rx.looks = 0u;
	rx.late = MEASURE_LATE_OFF;
	rx.flip = 0u;
	measure_field_delay(MEASURE_LATE_OFF);
}

#define RX_IN_FLIP() (SVC_IN_HDMI.field |= rx.flip)
#else
#define rx_field_begin() rx_field_clear()
#define RX_IN_FLIP()     ((void)0)
#endif

/*
 * The field check of a pop (spec/video/interlace.md D3; reference build the same,
 * its clears): with HS and VS in the stream the MAC's even / odd
 * latch, else the capture's field latch; both cleared again for the next pop, which comes two
 * input V syncs later (measure_poll()). Every pop of the stable measure repeats it, so one stray
 * latch cannot make a progressive input interlaced. Without bob the MAC's latches are cleared once,
 * before the measure (rx_field_begin()), and gather until it ends: the check may not touch the
 * stream between two pops, and an error since then says progressive.
 */
static void rx_field_check(void)
{
	rx.field_now = SVC_FIELD_NONE;
	if ((hdmirx_mac_sync_seen() & HDMIRX_SEEN_SYNCS) == HDMIRX_SEEN_SYNCS) {
		if (hdmirx_mac_field_toggled())
			rx.field_now = SVC_FIELD_MAC;
	} else if (measure_field_toggled()) {
		rx.field_now = SVC_FIELD_CAPTURE;
	}
	if (POLICY_BOB)
		rx_field_clear();
	else
		measure_field_clear();
}

#if SILMA_VRR
/*
 * a source with variable refresh gives another V total in every frame (design:vrr): with the
 * setting On it is not compared, and the shortest frame becomes the reference
 */
static uint8_t rx_vary_same(void)
{
	uint16_t v = rx.measured.v_total;
	uint8_t same = 0u;

	if (!svc_vrr_on())
		return 0u;
	rx.measured.v_total = rx.reference.v_total;
	if (video_timing_same_rate(&rx.measured, &rx.reference))
		same = 1u;
	rx.measured.v_total = v;
	return same;
}

/* the on-line watch of the published timing; a V total that varies is no change (design:vrr) */
static void rx_watch_start(void)
{
	measure_watch_start(&rx.reference);
	if (svc_vrr_on())
		measure_watch_follow();
}
#else
#define rx_vary_same()   0u
#define rx_vary_rest()   0u
#define rx_watch_start() measure_watch_start(&rx.reference)
#endif

#if SILMA_VRR && SVC_VRR_LOST_LINE
/*
 * In HDMI mode the first line of a picture is missing in the measure whenever the V total of the
 * frame before it was another one, so a source that varies measures one line
 * low, now and then or always. No format with variable refresh has an odd height: the newest timing
 * and window get the line back (a window not measured yet: no harm)
 */
static void rx_vary_whole(void)
{
	if (!svc_vrr_on())
		return;
	if (rx.measured.v_active & 1u) {
		rx.measured.v_active++;
		svc_vrr_short = 1u;
	}
	if (!((rx.active_win.v_end - rx.active_win.v_start) & 1u))
		rx.active_win.v_start--;
}
#else
#define rx_vary_whole() ((void)0)
#endif

/*
 * the newest pop shows the reference's mode: the same field check and the same timing; an
 * interlaced input's V total may read either field (spec/video/interlace.md D6): the shorter
 * field stays the reference (R1)
 */
static bool rx_measure_same(void)
{
	/* without bob the field check decides nothing: the exact rule of a progressive input */
	if (POLICY_BOB && rx.field_now != rx.field)
		return false;
	if (video_timing_same(&rx.measured, &rx.reference))
		return true;
	if (!POLICY_BOB || rx.field_now == SVC_FIELD_NONE) {
		if (!rx_vary_same())
			return false;
	} else if (!video_timing_same_field(&rx.measured, &rx.reference)) {
		return false;
	}
	if (rx.measured.v_total < rx.reference.v_total) {
		rx.reference.v_total = rx.measured.v_total;
		rx.reference.v_period = rx.measured.v_period;
	}
	return true;
}

/* @result: MEASURE_* of the failed step (MEASURE_BUSY = waited out), kept in HR 50-55 */
static void rx_measure_fail(uint8_t result)
{
	hr_put8(HR_MEAS_STEP, rx.step);
	hr_put8(HR_MEAS_RESULT, result);
	hr_put16(HR_MEAS_H_TOTAL, rx.measured.h_total);
	hr_put16(HR_MEAS_V_TOTAL, rx.measured.v_total);
	hr_inc16(HR_MEAS_FAILS);
	svc_hdmi_ring_ev(LAB_RING_EV_MEAS_FAIL, (uint8_t)(rx.step * LAB_RING_ARG_STEP_MUL + result),
			 &rx.measured);
	/* design:cdr-learning: the first measure of this lock failed, the learned cell goes */
	if (!rx.have_input)
		(void)svc_hdmi_learn_lost();
	rx_lost(E_MEAS);
}

/*
 * Pixel clock of the newest result = the count's interval middle, not the 100 kHz band rate
 * (design:measure). The count is taken again: the one of the PHY lock may be of the change to the
 * source's clock (3690 and 3695 for a clock of 3654), inside the tracking window
 * but 1 % off for the plan. That one stays the middle of the window; a count outside the window is
 * left to the loss path.
 */
static void rx_pixel_clock(void)
{
	uint16_t count = hdmirx_clkdet_count();

	if (count < tmds_window_lo(rx.clk_count) || count > tmds_window_hi(rx.clk_count))
		count = rx.clk_count;
	rx.measured.pixel_khz = tmds_rate_khz(count, rx.bits);
}

/* the repetition factor the AVI names, 1 = none */
static uint8_t rx_avi_repeat(void)
{
	return (uint8_t)((rx.avi[AVI_REPEAT_BYTE] & AVI_REPEAT_MASK) + 1u);
}

/*
 * A source below 25 MHz sends every pixel more than once and says so in the AVI (480i, 576i, 240p).
 * The receiver takes the copies out by itself (P02.CA[51] prdsam), so the measure
 * counts the pixels of the picture and their clock is that part of the TMDS clock. The measure says
 * whether it is so: its H total and line rate have to give the divided clock, else all is as sent.
 */
static void rx_repeated(void)
{
	/* the factor of now: the receiver goes by it, and a source may name it late */
	uint8_t pb5 = hdmirx_mac_avi_repeat();

	if (pb5 != HDMIRX_AVI_NO_BYTE)
		rx.avi[AVI_REPEAT_BYTE] = pb5;
	rx.bits = (uint8_t)(RX_BPC * rx_avi_repeat());
	if (!video_timing_counting(&rx.measured, RX_PIXEL(rx.clk_count, rx.bits),
				   POP_CLK_TOL_SHIFT))
		rx.bits = RX_BPC;
}

/*
 * a result: equal to the last one counts, another one starts the count again. Exact equality
 * (video_timing_same()): the published timing is the plan's source, so a one-line V total jitter
 * restarts the count instead of entering the plan (HR 36 V total min
 * 1546 and plan DV 1546 for the 1545-line mode with the +-1 slack here)
 */
static void rx_measure_take(void)
{
	measure_read(&rx.measured);
	rx_vary_whole();
	rx_repeated();
	rx_pixel_clock();
	rx_field_check();
	if (rx.same_count != 0u && rx_measure_same()) {
		if (!POLICY_BOB) /* a fact for the OSD alone: only when every look says so */
			rx.field &= rx.field_now;
		rx.reference.pixel_khz = rx.measured.pixel_khz; /* not compared: the newest */
		rx.same_count++;
	} else {
		/*
		 * Settle window (spec/video/rx_timing.tsv meas_settle): t_step restarts on
		 * every result, so without this bound an input whose results never repeat stays in
		 * RXS_MEASURE with no E_MEAS count (bench1/DIAG-N60.md: 0.8
		 * s measuring without a fail after an escalation). HR 50-51 = step RXM_POLL, result
		 * MEASURE_DONE marks this case.
		 */
		if (rx_since(rx.t_meas) >= MEAS_SETTLE_MS) {
			rx_measure_fail(MEASURE_DONE);
			return;
		}
		svc_hdmi_ring_ev(LAB_RING_EV_MEAS_NEW, rx.same_count, &rx.measured);
		rx_take_reference();
		rx.same_count = 1u;
	}
	if (rx.same_count >= RX_SAME_NEEDED) {
		measure_active_start();
		rx.frame_wait = rx_frame_wait_ms();
		rx.step = RXM_WINDOW;
	}
	rx.t_step = k_now16();
	rx_wait(RX_LOCK_POLL_MS);
}

STATIC_ASSERT(RX_POLL_MS >= MEASURE_RESET_MS && RX_STEP_POLL_MS >= MEASURE_RESET_MS,
	      "a bad pop stops the measure, the next look starts it again");

/*
 * period of the RXS_LOCKED / RXS_GLITCH look: the storm guard poll is the shorter one, and the one
 * of a parked picture, whose return waits for good results (no frame missed, as RX_LOCK_POLL_MS)
 */
static uint16_t rx_watch_ms(void)
{
	return rx.poll || rx.state == RXS_GLITCH ? RX_POLL_MS : RX_STEP_POLL_MS;
}

/* design:aspect: the policy takes the AVI picture aspect field as read (an input without AVI: 0) */
STATIC_ASSERT(AVI_PIC_4_3 == POLICY_PIC_4_3 && AVI_PIC_16_9 == POLICY_PIC_16_9,
	      "picture aspect ids are the AVI M1:M0 values");

/* the measured timing, the AVI facts and the event that publish an input to the display */
static void rx_publish(void)
{
	/*
	 * Back from a level-2 re-set on the same timing: the stored plan again (design:link-watch);
	 * any other publish is a link-up (its first window may start the learning,
	 * design:cdr-learning)
	 */
	rx.link_up = !(rx.quiet && video_timing_same_rate(&SVC_IN_HDMI.t, &rx.reference));
	hr_timing(&rx.reference, &rx.active_win);
	hr_inc16(HR_LOCKS);
	svc_hdmi_ring_ev(LAB_RING_EV_PUBLISH, (uint8_t)rx.link_up, &rx.reference);
	hr_time(HR_T_MEASURE);
	XDATA_COPY(SVC_IN_HDMI.t, rx.reference);
	svc_vrr_publish();
	rx.reference.v_total = SVC_IN_HDMI.t.v_total;
	XDATA_COPY(SVC_IN_HDMI.w, rx.active_win);
	RX_IN_DEEP();
	SVC_IN_HDMI.pixel_rep = rx_avi_repeat();
	if (rx.bits == RX_BPC && SVC_IN_HDMI.pixel_rep != 1u)
		SVC_IN_HDMI.pixel_rep |= SVC_REP_KEPT;
	SVC_IN_HDMI.field = rx.field;
	RX_IN_FLIP();
	SVC_IN_HDMI.pic_aspect = (uint8_t)(rx.avi[AVI_PIC_BYTE] & AVI_PIC_MASK);
	/* design:range: a DVI input sends no AVI and is full-range RGB */
	SVC_IN_HDMI.fmt = 0u;
	if (rx.signal == HDMIRX_SIGNAL_HDMI)
		SVC_IN_HDMI.fmt = svc_hdmi_avi_fmt(rx.avi);
	if (rx.signal == HDMIRX_SIGNAL_HDMI)
		svc_hdmi_glitch_hdr();
	else
		svc_hdmi_glitch_unmute();
	SVC_IN_HDMI.src_polarity = hdmirx_mac_sync_signs(); /* the source's: t has DE-made */
	SVC_IN_HDMI.known = true;
	svc_input_hdmi(rx.link_up ? EV_IN_TIMING : EV_IN_SHOW);
	rx.have_input = true;
	rx_port_found();
	if (svc_input_hdmi_counts()) /* DP build: a held timing wakes nothing (D3) */
		svc_hdmi_pwr_wake(); /* P4, KW7 */
	rx.quiet = false;
	svc_hdmi_lab_settled();
	rx_watch_start();
	svc_hdmi_glitch_watch(rx.signal);
	rx_go(RXS_LOCKED, rx_watch_ms());
}

/*
 * another depth code than the one taken, or the first AVI: the packets again on the locked link
 * (rx_packets_late()).
 * Not from the lane check, whose detection restart might drop the code once more
 */
static void rx_depth_again(void)
{
	hdmirx_mac_video_out(false);
	rx.same_count = 0u;
	rx_go(RXS_VERIFY, RX_NEXT_TICK_MS);
	rx.step = RXV_PACKETS;
}

/*
 * the syncs the capture counts from, before each measure (keys P02.A7.de_only, P02.AF.hs_inv,
 * vs_inv): made from DE, the invert bits as reference build. A V sync made from DE moves with the
 * blank, so with variable refresh On (design:vrr) the source's own syncs, turned high-going: the
 * capture counts from the rising edge, the start of the sync, which leaves the plan more lines
 */
static void rx_syncs(void)
{
	uint8_t signs;

	if (svc_vrr_on()) {
		signs = hdmirx_mac_sync_signs();
		hdmirx_mac_de_only(0u);
		hdmirx_mac_sync_invert(!(signs & VIDEO_HSYNC_POSITIVE),
				       !(signs & VIDEO_VSYNC_POSITIVE));
		return;
	}
	hdmirx_mac_de_only(1u);
	hdmirx_mac_sync_invert(RX_SYNC_INVERT_H, RX_SYNC_INVERT_V);
}

#if POLICY_BOB
/*
 * fields looked at for one answer: two would do, but a main loop that is late by a field
 * would then see the same one twice
 */
#define RX_FIELD_LOOKS 4u

/*
 * An interlaced input has a V start for each field (spec/video/interlace.md D5).
 * One line apart: one field's V sync is delayed by a line, the other's when the starts then still
 * differ. With that, or with equal starts, the sense of the compensation is the other one than by
 * the latch alone. 0 = rx.active_win holds the start of both fields, 1 = one more result is awaited
 */
static uint8_t rx_field_starts(void)
{
	uint16_t v = rx.active_win.v_start;

	if (rx.field == SVC_FIELD_NONE)
		return 0u;
	/* the pops of the measure, two V syncs apart, may all be of the longer field (D6, R1) */
	measure_read(&rx.measured);
	(void)rx_measure_same();
	if (rx.looks == 0u || v < rx.v_first)
		rx.v_first = v;
	if (rx.looks == 0u || v > rx.v_last)
		rx.v_last = v;
	if (++rx.looks < RX_FIELD_LOOKS) {
		measure_active_again();
	} else {
		rx.looks = 0u;
		if (rx.v_first == rx.v_last) {
			rx.flip = SVC_FIELD_FLIP;
			return 0u;
		}
		if (rx.late == MEASURE_LATE_OTHER ||
		    (rx.late == MEASURE_LATE_OFF && rx.v_last - rx.v_first != 1u))
			return 0u; /* no rule for it: a picture, its fields a line apart */
		rx.late++;
		v = rx.late;
		if (rx.field == SVC_FIELD_CAPTURE)
			v |= MEASURE_LATE_INSIDE;
		measure_field_delay((uint8_t)v);
		measure_active_start();
	}
	rx.t_step = k_now16();
	rx_wait(RX_LOCK_POLL_MS);
	return 1u;
}
#else
#define rx_field_starts() 0u
#endif

static void rx_st_measure(void)
{
	uint8_t result;
	uint8_t src;

	/*
	 * DP builds: no measure while the DP input holds the receive path (it would measure the DP
	 * stream, spec/dp/README.md "Input select"); it starts over when the path is back. A
	 * constant SVC_PATH_HDMI in the other builds.
	 */
	result = svc_input_hdmi_path();
	if (result != SVC_PATH_HDMI) {
		rx.step = RXM_START;
		if (result == SVC_PATH_DP) {
			rx_wait(RX_STEP_POLL_MS);
			return;
		}
	}
	if (RX_STANDBY) {
		/* power.md C2: the source sends video, nobody wants to see it */
		rxp.t_nosig = k_now16();
		rx_lost(E_OK);
		return;
	}
	/* another depth, or the first AVI; or the path is back, and a DP stream has had the clock
	 */
	if (rx_packets_late() || (rx_is_deep() && result != SVC_PATH_HDMI)) {
		rx_depth_again();
		return;
	}
	if (rx.step == RXM_START) {
		/* digital port of the connector; the fast bit above the measure clock limit */
		src = RX_MEASURE_SRC;
		if (RX_PIXEL(rx.rate_100khz, RX_BPC) >= CHIP_MEAS_DIV2_100KHZ)
			src |= MEASURE_SRC_FAST;
		rx_syncs();
		measure_start(src);
		/*
		 * spec/power/power.md P4a: video on the data lanes (DE seen, not the clock alone)
		 * wakes a saving panel now, so its power-on runs beside the measure (BL-166 wake)
		 */
		if ((rxp.st & RXPW_SAVING) != 0u && svc_input_hdmi_counts())
			rx_wake_early();
		rx_port_video();
		rx.field_now = SVC_FIELD_NONE;
		rx_field_begin();
		rx.step = RXM_POLL;
		rx.t_step = k_now16();
		rx.t_meas = rx.t_step;
		rx_wait(MEASURE_RESET_MS);
		return;
	}
	if (rx.step == RXM_POLL) {
		result = measure_poll();
		if (result == MEASURE_DONE)
			rx_measure_take();
		else if (result == MEASURE_ERROR || rx_since(rx.t_step) >= MEASURE_WAIT_MS)
			rx_measure_fail(result);
		else
			rx_wait(RX_LOCK_POLL_MS);
		return;
	}
	if (measure_active_read(&rx.active_win)) {
		rx_vary_whole();
		if (rx_field_starts())
			return;
		if (video_window_fits(&rx.active_win, &rx.reference))
			rx_publish();
		else
			rx_measure_fail(MEASURE_DONE);
	} else if (rx_since(rx.t_step) >= rx.frame_wait) {
		rx_measure_fail(MEASURE_BUSY);
	} else {
		rx_wait(RX_LOCK_POLL_MS);
	}
}

/*
 * (design:glitch): a clock that moved by more than count >> 9 since the lock locks again:
 * 0.4 MHz at 210 MHz, below the step between two VCO bands (2.2 to 3.1 MHz)
 */
#define RX_MOVED_SHIFT 9u

/*
 * the source's clock is not the one of the PHY lock, but still inside the tracking window: not 0
 * (no bool: the DP images have no RAM bit left)
 */
static uint8_t rx_clock_moved(void)
{
	uint16_t count = hdmirx_clkdet_count();
	uint16_t moved = count > rx.clk_count ? count - rx.clk_count : rx.clk_count - count;

	if (count == 0u || moved <= (rx.clk_count >> RX_MOVED_SHIFT))
		return 0u;
	return 1u;
}

/*
 * Timing change or escalation: black (EV_IN_LOST) and a new measure on the locked link; @state
 * RXS_VERIFY after a packet trigger (f) or a new pixel format in RXS_OOR: the format is verified
 * again first (design:glitch). A clock that moved locks the PHY again before both: the VCO band and
 * the tracking window are of the old clock (design:glitch).
 */
static void rx_remeasure(uint8_t state)
{
	rx.err = E_MEAS;
	rx.same_count = 0u;
	hr2_flags(0u, HR2_FLAG_IN_GLITCH);
	rx_unshow();
	svc_hdmi_lq_stop();
	svc_hdmi_tcrc_drop(); /* a re-measure ends a LAB C5 3D like a loss */
	rx_input_gone();
	svc_input_hdmi(EV_IN_LOST);
	if (rx_clock_moved() != 0u) {
		rx_watch_off();
		state = RXS_PHY;
	}
	rx_go(state, RX_NEXT_TICK_MS);
}

#if SILMA_VRR
/* a source refused for its V totals (rx_vary_storm()) is measured until it rests; 1 = it rests */
static uint8_t rx_vary_rest(void)
{
	if (rx.err != E_MEAS || measure_watch_poll(&rx.measured) != MEASURE_WATCH_POP ||
	    !svc_vrr_settled(rx.measured.v_total))
		return 0u;
	rx_remeasure(RXS_MEASURE);
	return 1u;
}
#endif

/*
 * RXS_OOR: the count must stay inside its window and the clock must run: a source switched off can
 * leave its count in the detector without an interrupt, and the panel would stay
 * on for it. The lane counter is asked twice before the input counts as lost. While the input is
 * there the no-signal time does not run, and the refused card is asked for until it is taken.
 * A source can change its pixel format on the same clock (BL-455): an AVI and a colour depth the
 * verify takes, or the HDMI flag gone (DVI: RGB), have the format verified again on the locked link
 */
static void rx_st_oor(void)
{
	uint16_t count = hdmirx_clkdet_count();

	if (count != 0u &&
	    (count < tmds_window_lo(rx.clk_count) || count > tmds_window_hi(rx.clk_count))) {
		rx_lost(E_OK);
		return;
	}
	if (!rx_clock_live(rx.clk_count) && !rx_clock_live(rx.clk_count)) {
		rx_lost(E_OK);
		return;
	}
	if ((rx.err == E_FMT_CS || rx.err == E_FMT_DEPTH) &&
	    (!hdmirx_mac_hdmi_flag() || rx_format() == E_OK)) {
		rx_remeasure(RXS_VERIFY);
		return;
	}
	/*
	 * refused for want of syncs, and they are there now: a source that starts its clock before
	 * its picture and keeps the clock (an FPGA core while it loads)
	 */
	if (rx.err == E_FMT && (hdmirx_mac_sync_seen() & HDMIRX_SEEN_SYNCS) == HDMIRX_SEEN_SYNCS) {
		rx_remeasure(RXS_VERIFY);
		return;
	}
	if (rx_vary_rest())
		return;
	if (svc_input_hdmi_counts()) {
		rxp.t_nosig = k_now16();
		if (rx.step == RXO_CARD && svc_disp_oor_card())
			rx.step = RXO_STAY;
	}
	if (rx.poll)
		rx_arm();
	rx_wait(rx.poll || rx.err == E_MEAS ? RX_POLL_MS : RX_OOR_LOOK_MS);
}

#if SILMA_VRR
/*
 * V totals outside the window again and again (design:vrr): one refusal with its card instead of a
 * black flash each time. The receiver output stays on, the measure needs its syncs
 */
static uint8_t rx_vary_storm(void)
{
	if (!svc_vrr_storm())
		return 0u;
	hr2_flags(0u, HR2_FLAG_IN_GLITCH);
	rx_unshow();
	rx_oor(E_MEAS);
	if (rx.state == RXS_OOR)
		hdmirx_mac_video_out(true);
	return 1u;
}
#else
#define rx_vary_storm() 0u
#endif

uint8_t svc_hdmi_ddcci_state(void) BANKED
{
	uint8_t st = 0u; /* no bool: the DP images have no RAM bit left */

	if (!svc_in.known || svc_in.t.h_total == 0u || svc_in.t.v_total == 0u ||
	    svc_in.t.pixel_khz == 0u)
		st = MCCS_TIMING_UNSTABLE;
	if (svc_disp_refused())
		st |= MCCS_TIMING_OUT_OF_RANGE;
	else if (rx.state == RXS_OOR && svc_input_hdmi_counts() != 0u)
		st |= MCCS_TIMING_OUT_OF_RANGE;
	return st;
}

/*
 * RXS_GLITCH entry: svc_disp parks black; no HPD, DPLL, scaler or stream write here, of the PHY
 * only the freeze of an open level-1 window (design:readapt-timing)
 */
static void rx_glitch(void)
{
	svc_hdmi_lq_level1_end();
	/* a glitch after a return that showed no picture belongs to the same black time */
	if (svc_hdmi_glitch_is_shown() || rx_since(rx.t_park) >= PWR_NOSIGNAL_MS)
		rx.t_park = k_now16();
	if (svc_hdmi_glitch_is_shown())
		chip_hdmi_irq_watch(false); /* the glitch entry ends the shown picture */
	svc_hdmi_glitch_enter(&rx.measured);
	rx_go(RXS_GLITCH, RX_POLL_MS);
}

/*
 * design:cdr-learning: a glitch before the first window of a link-up has passed drops the learned
 * cell, and the input locks again on the default band row; without a learned cell, or later, it is
 * a glitch as any other
 */
#if CHIP_RX_LINK_QUALITY
static void rx_glitch_or_lost(void)
{
	if ((rx.link_up || svc_hdmi_lq_first() != 0u) && svc_hdmi_learn_lost() != 0u)
		rx_lost(E_MEAS);
	else
		rx_glitch();
}
#else
#define rx_glitch_or_lost() rx_glitch() /* no learned cell on this chip */
#endif

/* RXS_GLITCH: the N_ok return, the escalation or one more look (design:glitch) */
static void rx_glitch_step(uint8_t vote)
{
	uint8_t next = svc_hdmi_glitch_step(vote, &rx.reference, rx_since(rx.t_step));

	if (next == GLITCH_RESUME) {
		/*
		 * a source silent for a moment, its count held, stops the
		 * on-line measure by the V sync timeout. The armed watchdog takes a stopped measure
		 * for a lost input: black six times a second until the input is lost. So it
		 * starts again before the return arms the watchdog
		 */
		rx_watch_start();
		rx_go(RXS_LOCKED, rx_watch_ms());
	} else if (next != GLITCH_WAIT) {
		rx_remeasure(next == GLITCH_REVERIFY ? RXS_VERIFY : RXS_MEASURE);
	} else {
		rx_wait(rx_watch_ms());
	}
}

/*
 * Level 2 of the link-quality monitor (design:link-watch, proxy criterion only): svc_disp
 * parks black (EV_IN_QUIET), the PHY is set again with the lock verbs (whole band row), then the
 * lane check and the measure; rx_publish() posts EV_IN_SHOW on the same timing. LQ_QUIET_BOUND_MS
 * after the start without that return the input counts as lost.
 */
static void rx_quiet(void)
{
	rx.quiet = true;
	rx.t_quiet = k_now16();
	rx_unshow();
	svc_hdmi_lq_stop();
	svc_hdmi_tcrc_drop(); /* the level-2 re-set re-locks the PHY: a LAB C5 3D ends */
	svc_input_hdmi(EV_IN_QUIET);
	/*
	 * design:link-watch / reference build link-quality step: the PHY again, from a count taken
	 * now: the clock may have moved inside its window since the lock. rx_go only arms the
	 * kernel timer; the begin sets the step and the wait after it.
	 */
	rx_watch_off();
	rx_go(RXS_PHY, RX_NEXT_TICK_MS);
	rx_phy_begin();
}

/*
 * Link-quality look of a shown picture: a LAB C5 39 level 1 that is due (test L2b) starts first,
 * then the monitor's feed. The LAB hook is constant false outside LAB builds. LQ_ACT_LEVEL2 also
 * comes for a BAD first window after a link-up (design:cdr-learning): both park and run the
 * learning search.
 */
static uint8_t rx_lq_look(void)
{
	if (SVC_HDMI_LAB_LQ_HOST) /* LAB C5 3C: the host reads the counts (test L2) */
		return LQ_ACT_NONE;
	if (svc_hdmi_lab_l1_due())
		svc_hdmi_lq_level1();
	return svc_hdmi_lq_feed();
}

/*
 * A look at a locked input that found nothing: a source can turn the signs of its syncs long after
 * the mode change, and a glitch that heals by itself publishes nothing, so the
 * published signs follow it here. In a DP build the shown record is a copy
 */
#if SILMA_DP || SILMA_VGA_IN
#define RX_SHOW_SIGNS()                                                 \
	do {                                                            \
		if (svc_input_hdmi_counts())                            \
			svc_in.src_polarity = SVC_IN_HDMI.src_polarity; \
	} while (0)
#else
#define RX_SHOW_SIGNS() ((void)0)
#endif

static void rx_good_look(void)
{
	SVC_IN_HDMI.src_polarity = hdmirx_mac_sync_signs();
	RX_SHOW_SIGNS();
	rx_wait(rx_watch_ms());
}

/*
 * RXS_LOCKED and RXS_GLITCH: the count must stay inside its window (else the loss path); the
 * glitch triggers count only with the clock stable (design:glitch). Agreeing pops on another
 * timing measure again at once, from either state.
 */
static void rx_st_locked(void)
{
	uint16_t count = hdmirx_clkdet_count();
	uint8_t vote;

	if (count != 0u &&
	    (count < tmds_window_lo(rx.clk_count) || count > tmds_window_hi(rx.clk_count))) {
		if (rx.state == RXS_GLITCH)
			hr2_flags(HR2_FLAG_CLK_LOST, HR2_FLAG_IN_GLITCH);
		rx_lost(E_OK);
		return;
	}
	if (rx.poll)
		rx_arm();
	else
		(void)rx_storm_window();
	hdcp_rx_poll();       /* status export only (design:hdcp) */
	svc_hdmi_tcrc_tick(); /* LAB C5 3D: one poll of a running TMDS CRC-48 */
	/* LAB sweep armed (design:lab-sweep): glitch look paused, link quality counts only (L16) */
	if (svc_hdmi_lab_armed()) {
		(void)svc_hdmi_lq_feed();
		if (svc_hdmi_lab_tick() == RX_LAB_RESEARCH)
			rx_lost(E_OK);
		else
			rx_wait(rx_watch_ms());
		return;
	}
	/*
	 * DP builds (spec/dp/README.md "Input select"; @vote holds the path answer first): while
	 * the DP input holds the receive path the measure and the watch see the DP stream: the look
	 * waits (the clock check above stays) and the held timing stays published; a shown picture
	 * parks first (the capture sees the DP stream) once the input service says so (not inside
	 * its grace; a picture it kept is armed again by EV_DISP_ARMED). When the path is back the
	 * on-line watch starts again on the held timing: a picture that stayed shown without a new
	 * plan returns from its park by the glitch class (RXS_GLITCH again, N_ok pops); else
	 * RXS_LOCKED with the glitch class not armed (the display path's new plan arms it). A
	 * constant SVC_PATH_HDMI in the other builds.
	 */
	vote = svc_input_hdmi_path();
	if (vote == SVC_PATH_DP) {
		if (rx.state == RXS_LOCKED && svc_hdmi_glitch_is_shown() && svc_input_hdmi_park())
			rx_glitch();
		else
			rx_wait(rx_watch_ms());
		return;
	}
	if (SILMA_VGA_IN && vote == SVC_PATH_ANEW) {
		/* the analog input had the capture input; the no-signal time is not the park's */
		rx.t_park = k_now16();
		rx_remeasure(RXS_MEASURE);
		return;
	}
	if (vote != SVC_PATH_HDMI && !rx_is_deep()) {
		rx_watch_start();
		svc_hdmi_glitch_watch(rx.signal);
		if (vote == SVC_PATH_KEEP && rx.state == RXS_GLITCH) {
			rx_go(RXS_GLITCH, RX_POLL_MS); /* the escalation time from now */
			return;
		}
		hr2_flags(0u, HR2_FLAG_IN_GLITCH);
		rx_go(RXS_LOCKED, rx_watch_ms());
		return;
	}
	/* another depth; or the path is back, and a DP stream has had the clock of this one */
	if (vote != SVC_PATH_HDMI || (rx.state == RXS_LOCKED && rx_packets_late())) {
		if (vote != SVC_PATH_HDMI)
			rx.t_park = k_now16(); /* the no-signal time is not the DP picture's */
		rx_remeasure(RXS_VERIFY);      /* black, as at any new format */
		if (rx.state == RXS_VERIFY)    /* else a new lock, the packets come after it */
			rx_depth_again();
		return;
	}
	vote = count != 0u ?
		       svc_hdmi_glitch_look(&rx.measured, &rx.reference, RX_PIXEL(count, rx.bits)) :
		       RX_LOOK_NONE;
	if (rx_vary_storm())
		return;
	if (vote == POP_CHANGE)
		rx_remeasure(RXS_MEASURE);
	else if (rx.state == RXS_GLITCH)
		rx_glitch_step(vote);
	else if (vote == POP_BAD || vote == POP_WAIT || svc_hdmi_glitch_faults() ||
		 svc_hdmi_glitch_packets())
		rx_glitch_or_lost();
	else if (svc_hdmi_glitch_is_shown() && rx_lq_look() == LQ_ACT_LEVEL2)
		rx_quiet();
	else
		rx_good_look();
}

/*
 * The watch of the state again after an interrupt that changed nothing. When the storm guard
 * starts here, the states that wait for the detector go on by polling: their timer still runs for
 * the interrupt-driven wait (RXS_WAIT_CLK slept 650 ms after the clock was back)
 */
static void rx_watch_again(uint8_t what)
{
	rx_watch(what);
	if (rx.poll && (rx.state == RXS_WAIT_CLK || rx.state >= RXS_LOCKED))
		rx_wait(RX_POLL_MS);
}

/*
 * Unstable interrupt: a loss only when the count has left the tracking window, else the watch
 * again (seq/rx_clkdet.tsv; the interrupt came 3 ms after the
 * PHY lock while the count stayed 3654). In the storm guard the end states go on by polling.
 */
static void rx_unstable(void)
{
	uint16_t count = hdmirx_clkdet_count();

	hr_put16(HR_ALARM_COUNT, count);
	hr_det_state(HR_ALARM_STATE);
	if (count < tmds_window_lo(rx.clk_count) || count > tmds_window_hi(rx.clk_count)) {
		rx_lost(E_OK);
		return;
	}
	hr_inc8(HR_FALSE_ALARMS);
	rx_watch_again(CLKDET_WATCH_UNSTABLE);
}

/* EV_IRQ: the handler masked and acknowledged; act here, re-arm (design:rx-rules storm guard) */
static void rx_on_irq(void)
{
	uint8_t irq = k_tmds_take();

	hr_inc16(HR_IRQS);
	/*
	 * the MAC's pending flag (source display off) is no detector source, so it comes as irq 0
	 * or hidden behind one; left up it brings INT0 back at every arming
	 */
	hdmirx_mac_irq_ack();
	if (rx.state == RXS_SLEEP) {
		rx_sleep_irq(irq);
		return;
	}
	if ((irq & CLKDET_IRQ_UNSTABLE) != 0u && rx.state >= RXS_PHY)
		rx_unstable();
	else if ((irq & CLKDET_IRQ_STABLE) != 0u && rx.state == RXS_WAIT_CLK)
		rx_clock_stable();
	else if (rx.state == RXS_WAIT_CLK)
		rx_watch_again(RX_WAIT_WATCH); /* stale: the watch of the state again */
	else if (rx.state > RXS_PHY)
		rx_watch_again(CLKDET_WATCH_UNSTABLE);
}

/*
 * EV_MEAS (design:events E1): the INT0 handler masked the on-line timing watch and left its flags
 * latched (the input sync error enable is masked here first, chip_irq.h). INT0 back on as after
 * every entry (the watch of the state again, as for an interrupt that changed nothing), then the
 * look of RXS_LOCKED now, the poll's own path (equal behaviour, earlier), then the watch again for
 * the sources whose flags are still clear. The poll stays.
 */
static void rx_on_meas(void)
{
	hr_inc8(HR_MEAS_IRQS);
	chip_hdmi_irq_watch(false); /* the page-00 enable: the handler may not write it */
	if (rx.state == RXS_WAIT_CLK)
		rx_watch_again(RX_WAIT_WATCH);
	else if (rx.state > RXS_PHY)
		rx_watch_again(CLKDET_WATCH_UNSTABLE);
	if (rx.state == RXS_LOCKED && svc_hdmi_glitch_is_shown())
		rx_st_locked();
	rx_meas_watch();
}

static void rx_start(void)
{
	hr_init();
	rx.err = E_OK;
	rx.poll = false;
	rx.rearms = 0u;
	rx.same_count = 0u;
	rx.tries = 0u;
	rxp.st = 0u;
	rx.have_input = false;
	rx.cdr_row = TMDS_BAND_NONE;
	rx.cdr_tries = 0u;
	rx.t_storm = k_now16();
	svc_hdmi_learn_init();
	ddc_second();
	rx_go(RXS_OFF, RX_NEXT_TICK_MS); /* the first board check at once (BL-166) */
}

/*
 * EV_LAB (LAB builds, design:lab-sweep): a newly armed sweep parks the picture black and holds the
 * link-quality monitor at counting only (the L16 score source); a disarm or C5 30 has restored the
 * sweep registers (page 1D and the page-02 row): a whole re-search.
 */
static void rx_lab_act(uint8_t act)
{
	if (act == RX_LAB_PARK) {
		rx_unshow();
		svc_hdmi_lq_hold();
		svc_input_hdmi(EV_IN_QUIET);
	} else if (act == RX_LAB_RESEARCH && rx.state >= RXS_WAIT_CLK) {
		/* not before the receiver is up: rx_lost() writes the detector */
		rx_lost(E_OK);
	}
}

#if SVC_STANDBY_IMAGE
/*
 * EV_CEC, EV_POWER_KEY, and EV_KEY after a Standby (spec/power/power.md C1, C4, C5, OF1, OF3):
 * asleep, the published timing goes like at a loss; awake, the receiver looks for the source at
 * once
 */
static void rx_standby(uint8_t ev)
{
	if (ev == EV_POWER_KEY || (ev == EV_CEC && svc_cec_sleep())) {
		svc_hdmi_pwr_standby();
		if (SVC_POWER_KEY && ev == EV_POWER_KEY)
			rxp.st |= RXPW_STANDBY | RXPW_KEYOFF; /* also when it saves already */
		if (rx.state > RXS_WAIT_CLK && rx.state != RXS_SLEEP)
			rx_lost(E_OK);
		return;
	}
	if (!svc_hdmi_pwr_view() || rx.poll)
		return;
	if (rx.state == RXS_WAIT_CLK || (rx.state == RXS_SLEEP && rx.step == RXZ_OFF))
		rx_wait(RX_NEXT_TICK_MS);
}
#else
#define rx_standby(ev) ((void)(ev))
#endif

/*
 * a look now, before the state's own timer: a clock wait (up to RX_NOSIGNAL_MS) takes its next
 * timer from rx_nosig_left(), a sleeping receiver comes up; every other state steps by itself
 */
static void rx_look_now(void)
{
	if ((rx.state == RXS_WAIT_CLK && !rx.poll) || (rx.state == RXS_SLEEP && rx.step == RXZ_OFF))
		rx_wait(RX_NEXT_TICK_MS);
}

/*
 * The events outside the state steps: EV_START, EV_IRQ, EV_DISP_ARMED, EV_LAB. Then the bound of a
 * level-2 re-set (design:link-watch, LQ_QUIET_BOUND_MS): only EV_TIMER reaches it, and it must
 * catch every state the re-set can stall in (PHY lock, lane check, measure, a clock wait after a
 * drop), so it sits before the state switch, not in one state step. True = event handled.
 */
static bool rx_on_event(uint8_t ev)
{
	if (ev == EV_START) {
		rx_start();
		return true;
	}
	if (ev == EV_IRQ) {
		rx_on_irq();
		return true;
	}
	if (ev == EV_MEAS) {
		rx_on_meas();
		return true;
	}
	if ((SVC_CEC_IMAGE && ev == EV_CEC) || (SVC_POWER_KEY && ev == EV_POWER_KEY) ||
	    (ev == EV_KEY && RX_STANDBY)) {
		rx_standby(ev);
		return true;
	}
	if (SVC_RX_REPLUG && ev == EV_REPLUG) {
		rx_replug();
		return true;
	}
	if (HDMI2_IMAGE && ev == EV_RX_PORT) {
		rx_port();
		return true;
	}
	if (ev == EV_KEY) {
		if (svc_hdmi_pwr_key()) /* a key wake */
			rx_look_now();
		return true;
	}
	if (ev == EV_LAB) {
		/* C5 3D first: svc_hdmi_lab_cmd() frees k_lab_req for every LAB code */
		svc_hdmi_tcrc_cmd(rx.state == RXS_LOCKED);
		rx_lab_act(svc_hdmi_lab_cmd(rx.state == RXS_LOCKED));
		return true;
	}
	if (svc_input_pwr_look(ev)) {
		/* DP build only: the DP input became shown, or a source came to the USB-C port */
		rx_power_save();
		rx_look_now();
		return true;
	}
	if (ev == EV_DISP_ARMED) {
		svc_hdmi_glitch_shown(rx.state == RXS_LOCKED);
		rx_meas_watch();
		if (svc_hdmi_glitch_is_shown()) {
			svc_hdmi_lq_start(rx.rate_100khz, rx.link_up);
			k_post(SVC_LED, EV_LED_ACTIVE); /* picture active (spec/power/power.md P6)
							 */
		}
		rx.link_up = false;
		return true;
	}
	if (rx.quiet && rx_since(rx.t_quiet) >= LQ_QUIET_BOUND_MS) {
		rx_lost(E_RX_STALE);
		return true;
	}
	return false;
}

/**
 * svc_hdmi_run() - event entry of the HDMI receiver service
 * @ev: EV_START, EV_TIMER, EV_IRQ, EV_DISP_ARMED (kernel/k.h; it also starts the link-quality
 *      monitor) or, in DP builds, EV_IN_PWR (the input service: power look now)
 *
 * Context: main (kernel dispatch); one state step per event, no wait longer than a verb's own
 * bounded poll.
 */
void svc_hdmi_run(uint8_t ev)
{
	hdcp_rx_aksv(); /* an Aksv while INT0 is off: answered within one event (design:hdcp) */
	if (rx_on_event(ev))
		return;
	rx_power_save();
	if (rx.state == RXS_SLEEP) {
		rx_st_sleep();
		return;
	}
	switch (rx.state) {
	case RXS_OFF:
		rx_st_off();
		break;
	case RXS_PWR:
		rx_st_pwr();
		break;
	case RXS_INIT:
		rx_st_init();
		break;
	case RXS_HPD:
		rx_st_hpd();
		break;
	case RXS_WAIT_CLK:
		rx_st_wait_clk();
		break;
	case RXS_PHY:
		rx_st_phy();
		break;
	case RXS_VERIFY:
		rx_st_verify();
		break;
	case RXS_MEASURE:
		rx_st_measure();
		break;
	case RXS_LOCKED:
	case RXS_GLITCH:
		rx_st_locked();
		break;
	default: /* RXS_OOR */
		rx_st_oor();
		break;
	}
}
