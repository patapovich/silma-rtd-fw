// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DP receiver service of the DP build (make DP=1 only): brings the USB-C block up, sets the AUX
 * channel and the USB-C port up as soon as the kernel runs its boot or run mode (the block needs
 * only its own power group), turns the AUX replies on once the HDMI receiver has set the shared
 * receive PHY group and receive path up (svc_dp_rx_up(), the end of its init: the DP input shares
 * the PHY group, and the HDMI receiver's MAC set-up writes the path select to HDMI, so a DP link
 * accepted before that init would lose the path), then tells the source HPD high and answers its
 * link training from the main loop, once per pass (svc_dp_pass(), called by the kernel's pass; an
 * empty inline of svc/svc.h in other builds). Until the replies are on the source sees HPD low, so
 * it never trains against lanes that cannot lock. No event, no timer: the AUX interrupt route is
 * open, so the service polls. A pass may be longer than the source's 100 us read interval
 * (spec/dp/dpcd_caps.tsv): the source then reads the previous answer and repeats its request, which
 * costs it a loop (emu2 matrix of the DP milestone: every cell trains first time; pass time on the
 * chip not measured, belief).
 *
 * The service talks to the input through its verbs (ip/in/in.h, in_dp_*). Each new video
 * description of the input gets the input's own verdict, a refusal with its facts
 * (design:refusal-facts). The display path
 * takes the DP input as it takes the HDMI input's (M4 beta-1 plan, decision 4): a description the
 * input itself accepts is published in svc_in_dp with EV_IN_TIMING to the input service
 * (svc/svc_input.c, the one owner of the display feed), which shows it; the display path makes
 * the same policy decision (a refusal there shows like the HDMI input's, design:refusal-facts).
 * A pixel format the input does not take and the loss of the stream post EV_IN_LOST, as the HDMI
 * receiver's out-of-range and loss do, once they have stood for DP_HOLD_MS (a shown picture parks
 * at once, EV_IN_GLITCH). Attributes the input refuses are told after the same time with their
 * reason (svc_input_dp_refused(), svc_dp_refusal()): the input service shows the refused card and
 * the link stays, or takes them as a loss. The input service decides whether a
 * training takes the receive path (in_dp_path_hold(), its input select); when the source ends its
 * training without a link the path goes back to the HDMI receiver (in_dp_path_release()), so a new
 * HDMI source can be measured; so it does when a source that took the path writes nothing of a
 * training for DP_PATH_MS (a link setting alone, or a source gone in the middle of a training:
 * neither changes the input's status; or a trained link that was lost, whose source is asked to
 * look at its link by an HPD interrupt, and by an HPD low when it does not). A trained link that
 * brings no stream for DP_STREAM_MS is told to the input service as a lost input: in auto an HDMI
 * source then takes the path, without one the link stays. When the input service gives the path to
 * the DP input while its link is not up (a select, the HDMI input lost), the source is told HPD low
 * for DP_HPD_LOW_MS and high again, so it trains again (a low longer than 2 ms is an
 * unplug); a new USB-C partner ends the input service's bar on the DP input (svc_input_dp_plug()).
 *
 * Receiver order (M4 beta-1 plan): the HDMI receiver owns the receive PHY group. Run mode
 * begins only after the display group A and the switch to the run clock (svc/svc_clk.c), and the
 * group's clock dividers take that clock's PLL (chip/rl6492/chip.c), so the replies start no
 * earlier than the run mode without a new boot order (emu2: replies 3 ms after the HDMI init).
 */
#include "svc/svc.h"
#include "svc/svc_mon.h"
#include "chip/chip.h"  /* chip_dp_rx_ready() */
#include "ip/ddc/ddc.h" /* ddc_dp_edid_forget() */
#include "ip/in/in.h"
#include "ip/typec/typec.h"    /* the USB-C port as a sink */
#include "kernel/k.h"          /* k_get_mode() */
#include "lib/mode_policy.h"   /* struct policy_in, struct mode_decision */
#include "lib/policy_limits.h" /* POLICY_PIC_NONE */
#include "lib/pd.h"            /* pd_sink_hpd(): the HPD level told to the source */
#include "lib/records.h"       /* MODE_RUN, E_OK */
#include "lib/xcopy.h"         /* XDATA_COPY */
#if SILMA_DEBUG
#include "kernel/kirq.h"    /* k_int1_off(): every gate bit write with INT1 masked */
#include "kernel/kshared.h" /* k_tc_up: the debug slave's peek gate TC */
/*
 * DEBUG DP builds: once the replies are on, the USB-C group (pages 66, 7F, B7) is up for good and
 * the receive PHY group (page 1C) except while the HDMI receiver sleeps (power.md P9), so the
 * debug slave may read their register rows then (gate TC, debug_peek_allow_dp.tsv);
 * written with INT1 masked as every gate bit (spec/edp/debug_panel.md, "The gates")
 */
#define TC_GATE(open)           \
	do {                    \
		k_int1_off();   \
		k_tc_up = open; \
		k_int1_on();    \
	} while (0)
#else
#define TC_GATE(open) ((void)(open))
#endif

/* service phases */
#define DP_WAIT_RUN 0u /* not in run mode yet (safe mode, debug hold-off): nothing touched */
#define DP_WAIT_RX  1u /* AUX set up, replies off: the HDMI receiver's init has not run yet */
#define DP_RUN      2u /* replies on, training answered */
#define DP_FAIL     3u /* the USB-C group did not come up: the input stays off */

/*
 * HPD low time that makes the source train again (DP1.2 counts a low longer than 2 ms
 * as an unplug; over USB-C each level goes out in its own Attention, so the low
 * must outlast one PD message exchange)
 */
#define DP_HPD_LOW_MS 100u

/*
 * time the receive path stays with a DP source that has no link and writes nothing of a
 * training. A training source writes every few ms (the status is read 100 / 400 us after a write,
 * DPCD 0x00E = 0), so this is far above its gaps, and with the HDMI receiver's measure
 * after it still below the time of the "No signal" card (spec/power/power.md). Too short a time
 * costs little: the source's next training write takes the path again.
 */
#define DP_PATH_MS 500u

/*
 * time a trained link has to bring a stream before the input service hears it as lost. A
 * source starts its stream right after its training (belief: no source measured). Too short is
 * the worse side: with an HDMI source present a slow source then loses the path and does not come
 * back by itself, while a long time only keeps that HDMI source waiting once.
 */
#define DP_STREAM_MS 5000u

/*
 * time a refused description, or the loss of an accepted one, stands before the input
 * service hears it: with an HDMI source present it bars the DP input for good, and the first
 * description of a stream may be wrong. The factory firmware gives a trained
 * link without a stream the same time
 */
#define DP_HOLD_MS 1000u

/*
 * time without a training write after which the source's next training counts as a new one
 * (svc_input_dp_quiet()). A laptop whose links were lost trained again every 230 ms
 *, one whose picture was refused every 2.1 to 2.2 s: with a
 * shorter time each of these took the receive path from a shown HDMI input.
 */
#define DP_QUIET_MS 5000u

/*
 * time the source keeps the display in power down (DPCD 0x600) that makes its next training
 * a new one at once: a laptop that set another mode did so for 188 to 236 ms, one that only trained
 * its link again for 8 to 9 ms
 */
#define DP_SLEEP_MS 50u

/*
 * time a source may train again and again without an accepted description before the input
 * service hears it as lost: every try takes the receive path, so an HDMI input is neither measured
 * nor shown meanwhile. It is told at the next try, so a link that stands is left alone. One lost
 * link, or a source that goes down its list of rates and lane counts (3 to 5 tries in 25 to 40 ms
 * on the emulator), is over far sooner.
 */
#define DP_TRY_MS 3000u

/*
 * time after the last training write of a lost link until the source is told. A source that
 * trained again within one pass read the status bytes of its last link, which said "done": the pass
 * then finds a link setting without a pattern, and nothing more comes (
 * spec/dp/README.md "Missed trainings"). A source that goes on sends its pattern 1 within 1 ms.
 */
#define DP_MISSED_MS 20u

/*
 * time from that HPD interrupt, or from the source's last training write after it, until a
 * source that has not trained is told HPD low and high. The interrupt does not reach every source:
 * the generic USB-C driver of Linux 6.12 passes on the level alone. Longer than DP_HOLD_MS, so an
 * HDMI input that takes the lost one's place has done so
 */
#define DP_DEAF_MS 1200u
#if DP_DEAF_MS <= DP_HOLD_MS
#error "DP_DEAF_MS: the HDMI input takes the lost one's place after it"
#endif

/* svc_dp.lost */
#define LOST_NO   0u
#define LOST_LINK 1u /* a trained link was lost, its source not told yet */
#define LOST_TOLD 2u /* told by an HPD interrupt */

/**
 * struct svc_dp_state - the DP receiver service
 * @phase: DP_*
 * @rx_up: the HDMI receiver's init has run: PHY, MAC and receive path set
 * @err: the power-up result (DP_FAIL), else E_OK
 * @gen: in_dp_gen() of the description @verdict belongs to
 * @verdict: E_OK (the input takes it), E_POLICY (@dec says why not), E_VIDEO (no stream),
 *           E_FMT_CS (pixel format the capture path does not take)
 * @in: the policy's input of the description (valid when the input gave it)
 * @dec: why the input refused it (@verdict E_POLICY: the reason and its facts)
 * @fed: the input service has the DP input's timing (svc_in_dp, EV_IN_TIMING or a refused one it
 *       shows, no EV_IN_LOST since)
 * @hold: a refused description or the loss of the fed one waits since @t_hold (DP_HOLD_MS)
 * @t_hold: tick of the first refusal or of the loss
 * @lost: LOST_*, not LOST_NO: no training seen since the link was lost (dp_path())
 * @quiet: no training write for DP_QUIET_MS, or the display asleep for DP_SLEEP_MS
 * @asleep: the last pass saw the display asleep (in_dp_awake()), first at @t_sleep
 * @t_wrote: tick of the last pass with a training write
 * @t_try: tick of the last pass with a quiet source or an accepted description (DP_TRY_MS)
 * @hpd_low: the source is told HPD low for a new training since @t_hpd
 * @t_hpd: tick of that HPD low; with LOST_TOLD of the interrupt, or of a training write after it
 * @t_path: tick of the last pass that did not see the receive path held by a silent source
 * @idle: the link is trained and has brought no stream for DP_STREAM_MS (svc_dp_idle())
 * @t_stream: tick of the last pass without a trained link or with a stream on it, or of the last
 *            time the input service was told of a link without one
 */
static struct svc_dp_state {
	uint8_t phase;
	uint8_t rx_up;
	uint8_t err;
	uint8_t gen;
	uint8_t verdict;
	struct policy_in in;
	struct mode_decision dec;
	uint8_t fed;
	uint8_t hpd_low;
	uint16_t t_hpd;
	uint16_t t_path;
	uint8_t idle;
	uint16_t t_stream;
	uint8_t hold;
	uint16_t t_hold;
	uint8_t lost;
	uint8_t quiet;
	uint8_t asleep;
	uint16_t t_sleep;
	uint16_t t_wrote;
	uint16_t t_try;
} XDATA svc_dp;

/* the same, for the status codes of DDC/CI too (svc/svc_mon.h) */
struct svc_mon_dp XDATA svc_mon_dp;

/*
 * the USB-C port was seen detached, the link ended (the next attach is a new partner), or the
 * input stays off (DP_FAIL)
 */
uint8_t XDATA svc_dp_away;

static void dp_unfeed(void);

/* a count of the status codes: it stays at its end */
static void count_up(uint8_t XDATA *n)
{
	if (*n != U8_MAX)
		(*n)++;
}

/* the facts of svc_in_dp a DP stream leaves open, and the source's signs of its timing */
static void dp_facts(void)
{
	svc_in_dp.pixel_rep = 1u;                      /* DP sends the transported size */
	svc_in_dp.pic_aspect = POLICY_PIC_NONE;        /* the stream attributes carry no aspect */
	svc_in_dp.avmute = false;                      /* no AV mute on the DP input */
	svc_in_dp.src_polarity = svc_in_dp.t.polarity; /* the stream attributes' signs */
	svc_dp.fed = 1u;
	svc_dp.hold = 0u;
}

#if POLICY_BOB
/* the input's codes of the field are the service's */
#if IN_FIELD_NONE != SVC_FIELD_NONE || IN_FIELD_MAC != SVC_FIELD_MAC || \
	IN_FIELD_CAPTURE != SVC_FIELD_CAPTURE
#error "IN_FIELD_* and SVC_FIELD_* differ"
#endif

static void feed_field(void)
{
	svc_in_dp.field = in_dp_field();
}
#else
#define feed_field() ((void)0)
#endif

/* the DP input's accepted description to the input service (svc/svc.h svc_in_dp) */
static void dp_feed(void)
{
	if (!in_dp_timing(&svc_in_dp.t, &svc_in_dp.w)) {
		dp_unfeed(); /* not reached: called for an accepted description only */
		return;
	}
	svc_in_dp.fmt = in_dp_fmt(); /* the same bits (svc/svc_disp_pic.c) */
	svc_in_dp.deep = in_dp_deep();
	feed_field();
	svc_in_dp.known = true;
	dp_facts();
	svc_input_dp(EV_IN_TIMING);
}

/*
 * the input service loses the DP input's timing, or hears of a refused description (each new
 * one): a stream without a description (E_VIDEO) is not a refusal
 */
static void dp_unfeed(void)
{
	if (svc_dp.fed == 0u && svc_dp.verdict == E_VIDEO)
		return;
	svc_dp.fed = 0u;
	svc_in_dp.known = false;
	svc_input_dp(EV_IN_LOST);
}

/*
 * the input service hears of a refused description: its timing where it has one (else the card
 * shows dashes), the reason by svc_dp_refusal(). Not shown: the input service took it as a loss
 */
static void dp_refuse(void)
{
	svc_in_dp.known = in_dp_refused(&svc_in_dp.t);
	dp_facts();
	if (svc_input_dp_refused() != 0u)
		return;
	svc_dp.fed = 0u;
	svc_in_dp.known = false;
}

/* a refusal or a loss begins to stand; a shown picture parks black meanwhile */
static void dp_hold_start(void)
{
	if (svc_dp.hold != 0u || (svc_dp.fed == 0u && svc_dp.verdict == E_VIDEO))
		return;
	svc_dp.hold = 1u;
	svc_dp.t_hold = k_now16();
	if (svc_dp.fed != 0u)
		svc_input_dp(EV_IN_GLITCH);
}

/* it has stood for DP_HOLD_MS, or the cable is out: the input service hears it */
static void dp_hold(void)
{
	if (svc_dp.hold == 0u)
		return;
	if (svc_dp_away == 0u && (uint16_t)(k_now16() - svc_dp.t_hold) < DP_HOLD_MS)
		return;
	svc_dp.hold = 0u;
	if (svc_dp.verdict == E_POLICY && svc_dp_away == 0u)
		dp_refuse();
	else
		dp_unfeed();
}

/*
 * the USB-C partner and the source's training: a new partner ends the input service's bar; a
 * receive path given to the DP input without a link up makes the source train again (HPD low,
 * then high after DP_HPD_LOW_MS once the low has reached the source). A request while a pulse
 * runs is covered by that pulse: the source trains at its high.
 */
static void dp_port(uint8_t st)
{
	uint8_t tc = typec_state();

	if (tc == TYPEC_DETACHED) {
		/* the receiver does not see the cable go: its link ends here */
		if (svc_dp_away == 0u)
			in_dp_path_release();
		svc_dp_away = 1u;
	} else if (tc == TYPEC_ATTACHED && svc_dp_away != 0u) {
		svc_dp_away = 0u;
		ddc_dp_edid_forget(); /* this source has not read it yet */
		svc_input_dp_plug();
		/*
		 * the lanes need the HDMI receiver's PHY group: a sleeping receiver comes up now
		 * (power.md P9), long before the source is told HPD high
		 */
		k_post(SVC_HDMI, EV_IN_PWR);
	}
	if (svc_input_dp_retrain() != 0u && st < IN_ST_LOCKED && svc_dp.hpd_low == 0u) {
		pd_sink_hpd(false, false);
		svc_dp.hpd_low = 1u;
		svc_dp.t_hpd = k_now16();
	}
	if (svc_dp.hpd_low == 0u || (uint16_t)(k_now16() - svc_dp.t_hpd) < DP_HPD_LOW_MS)
		return;
	/*
	 * the levels go out as Attentions (level based): a high set before the low
	 * was told would replace it unseen, so the high waits for the low, unless DP Alt Mode is
	 * not configured (no source on the lanes to tell)
	 */
	if (pd_sink_hpd_told() != 0u && pd_sink_dp(0) == PD_DP_CONFIGURED)
		return;
	svc_dp.hpd_low = 0u;
	pd_sink_hpd(true, false);
}

/*
 * The receive path back to the HDMI receiver from a source without a link that went silent. When it
 * had a link, it may still send its stream and not know: an HPD interrupt makes it read its link
 * status and train again, not while an HPD low is told (that trains it anyway) and not
 * when it put its display to sleep, which stops the lanes as well. A link that ended by the
 * source's own new training is told nothing, unless no pass saw that training run
 * (DP_MISSED_MS); nor is one that ended because the path is held for HDMI. A source that has not
 * trained DP_DEAF_MS after the interrupt trains at an HPD low and high, once per lost link.
 */
static void dp_path(void)
{
	uint8_t idle = in_dp_path_idle();

	/* a source told HPD low trains at the high, a new partner at its first one */
	if (svc_dp.hpd_low != 0u || svc_dp_away != 0u)
		svc_dp.lost = LOST_NO;
	/* from the first pass that sees it: a late pass inside a short power down is no sleep */
	if (in_dp_awake()) {
		svc_dp.asleep = 0u;
	} else {
		svc_dp.lost = LOST_NO;
		if (svc_dp.asleep == 0u) {
			svc_dp.asleep = 1u;
			svc_dp.t_sleep = k_now16();
		}
	}
	if (svc_dp.quiet != 0u || svc_dp.fed != 0u)
		svc_dp.t_try = k_now16();
	if (idle == IN_PATH_WROTE) {
		svc_dp.t_wrote = k_now16();
		svc_dp.quiet = 0u;
		if (svc_dp.lost == LOST_TOLD)
			svc_dp.t_hpd = svc_dp.t_wrote;
		if ((uint16_t)(svc_dp.t_wrote - svc_dp.t_try) >= DP_TRY_MS) {
			svc_dp.t_try = svc_dp.t_wrote;
			svc_input_dp(EV_IN_LOST);
		}
	} else if ((uint16_t)(k_now16() - svc_dp.t_wrote) >= DP_QUIET_MS ||
		   (svc_dp.asleep != 0u && (uint16_t)(k_now16() - svc_dp.t_sleep) >= DP_SLEEP_MS)) {
		svc_dp.quiet = 1u;
	}
	if (svc_dp.quiet != 0u)
		svc_input_dp_quiet();
	if (svc_dp.lost == LOST_TOLD && (uint16_t)(k_now16() - svc_dp.t_hpd) >= DP_DEAF_MS) {
		svc_dp.lost = LOST_NO;
		svc_input_dp_deaf();
	}
	if (idle != IN_PATH_IDLE) {
		if (idle == IN_PATH_QUIET && svc_dp.lost == LOST_LINK)
			svc_dp.lost = LOST_NO;
		svc_dp.t_path = k_now16();
		return;
	}
	if (svc_dp.lost == LOST_LINK && (uint16_t)(k_now16() - svc_dp.t_wrote) >= DP_MISSED_MS) {
		svc_dp.lost = LOST_TOLD;
		count_up(&svc_mon_dp.lost);
		svc_dp.t_hpd = k_now16();
		pd_sink_hpd(true, true);
	}
	if ((uint16_t)(k_now16() - svc_dp.t_path) >= DP_PATH_MS)
		in_dp_path_release();
}

/*
 * A trained link without a stream for DP_STREAM_MS: the input service hears a lost input, again
 * every DP_STREAM_MS of the same link (a select may have ended its bar since)
 */
static void dp_stream(uint8_t st)
{
	if (st != IN_ST_LOCKED) {
		svc_dp.idle = 0u;
	} else {
		if ((uint16_t)(k_now16() - svc_dp.t_stream) < DP_STREAM_MS)
			return;
		svc_dp.idle = 1u;
		svc_input_dp(EV_IN_LOST);
	}
	svc_dp.t_stream = k_now16();
}

/* the verdict of a new video description (main context, once per change) */
static void dp_verdict(void)
{
	svc_dp.gen = in_dp_gen();
	(void)in_dp_info(&svc_mon_dp.info);
	svc_dp.verdict = in_dp_policy_in(&svc_dp.in, &svc_dp.dec);
	if (svc_panel_none() != 0u)
		svc_dp.verdict = E_PANEL_DATA;
	if (svc_dp.verdict != E_OK) {
		dp_hold_start();
		return;
	}
	/*
	 * the receiver policy decides in the display path, in steps: all of it here took one pass
	 * of 31 ms, longer than a Linux source waits for a USB PD answer (
	 * spec/dp/README.md "Answer time")
	 */
	dp_feed();
}

/**
 * svc_dp_rx_up() - the HDMI receiver's init has run: the replies may start
 *
 * Called at the end of the HDMI receiver's init (group up, PHY, MAC and the receive path set),
 * also at each look of a sleeping receiver: the peek gate opens again.
 * Context: main.
 */
void svc_dp_rx_up(void) BANKED
{
	svc_dp.rx_up = 1u;
#if SILMA_DEBUG
	if (svc_dp.phase == DP_RUN)
		TC_GATE(1);
#endif
}

#if SILMA_DEBUG
/**
 * svc_dp_rx_off() - the HDMI receiver switches its power groups off now: the peek gate closes
 *
 * Page 1C lies in the PHY group, and a read of a dead power domain may stall the bus cycle.
 * Context: main.
 */
void svc_dp_rx_off(void) BANKED
{
	TC_GATE(0);
}
#endif

#if SILMA_AUDIO_OUT
/**
 * svc_dp_replug() - tell the source HPD low, so that it reads the EDID again
 *
 * For a changed EDID (svc/svc_audio_set.c). It drops a running picture: unlike
 * dp_port() it does not spare a link that is up, the source trains again after the pulse. A later
 * pass raises HPD, DP_HPD_LOW_MS after this. Before DP_RUN nobody raises it, and no source has read
 * the EDID yet; a pulse that runs already does the same.
 *
 * Context: main.
 */
void svc_dp_replug(void) BANKED
{
	if (svc_dp.phase != DP_RUN || svc_dp.hpd_low != 0u)
		return;
	in_dp_link_end();
	ddc_dp_edid_forget();
	pd_sink_hpd(false, false);
	svc_dp.hpd_low = 1u;
	svc_dp.t_hpd = k_now16();
}
#endif

/**
 * svc_dp_long() - a service event of some ms begins: a source that trains waits for the pass's end
 *
 * The display service's decision steps take 2.6 to 3.6 ms each, one a pass for about 55 ms. A
 * source that reads its status every 0.4 ms read the bytes from before its write five times in one
 * step and gave its link rate up (spec/dp/README.md "Long passes"). Context: main;
 * svc_dp_pass() of the same pass ends it.
 */
void svc_dp_long(void) BANKED
{
	if (svc_dp.phase == DP_RUN && svc_dp_away == 0u)
		in_dp_defer();
}

/**
 * svc_dp_idle() - the DP link is trained and has brought no stream for DP_STREAM_MS
 *
 * Context: main (the input service).
 *
 * Return: 1 until that link ends or brings a stream, else 0.
 */
uint8_t svc_dp_idle(void) BANKED
{
	return svc_dp.idle;
}

/**
 * svc_dp_trains() - the source trains, or did so within DP_QUIET_MS and has not slept since
 *
 * Context: main (the input service).
 *
 * Return: 1 while that holds, else 0.
 */
uint8_t svc_dp_trains(void) BANKED
{
	return svc_dp.quiet == 0u ? 1u : 0u;
}

/**
 * svc_dp_refusal() - why the DP receiver refused the description it told last
 * @d: the reason and the facts of the refusal (design:refusal-facts) with no path; the rest of the
 *     decision is not meant
 *
 * Context: main (the input service, while its shown input is a refused DP description).
 */
void svc_dp_refusal(struct mode_decision XDATA *d) BANKED
{
	XDATA_COPY(*d, svc_dp.dec);
}

/**
 * svc_dp_pass() - one main loop pass of the DP receiver
 *
 * Context: main (the kernel's pass, after the services).
 */
void svc_dp_pass(void) BANKED
{
	uint8_t st;

	svc_input_pass();
	switch (svc_dp.phase) {
	case DP_WAIT_RUN:
		/*
		 * the run-mode rule of the receivers (design:rx-rules safe mode, debug hold-off):
		 * never in safe mode or during the hold-off. The USB-C block needs neither the
		 * display group nor the run clock, so the port comes up while the boot still brings
		 * the display up (the factory boot arms it at about 860 ms):
		 * the source's contract and DP Alt Mode are done by the time the receiver can reply
		 * (the kernel's first pass handles the clock service's start, which sets
		 * the hold-off, before this poll runs)
		 */
		if (k_get_mode() != MODE_RUN && k_get_mode() != MODE_BOOT)
			break;
		svc_dp.err = in_dp_power_up();
		if (svc_dp.err != E_OK) {
			svc_dp.phase = DP_FAIL;
			svc_dp_away = 1u; /* the input stays off: nobody to answer */
			break;
		}
		svc_dp.verdict = E_VIDEO;
		/* the port as a sink: the source's power contract and its video mode over USB PD */
		typec_setup();
		svc_dp.phase = DP_WAIT_RX;
		break;
	case DP_WAIT_RX:
		typec_pass(k_now16());
		if (svc_dp.rx_up != 0u && chip_dp_rx_ready()) {
			in_dp_answer();
			svc_dp.gen = in_dp_gen();
			/*
			 * the receiver replies from now on: the source is told HPD high (by an
			 * Attention, a hold time after DP Alt Mode is configured: lib/pd.h,
			 *). It stays high (the receiver never stops replying) but for
			 * the low pulse of a new training (dp_port()).
			 */
			pd_sink_hpd(true, false);
			/* a path decision before the replies needs no new training */
			(void)svc_input_dp_retrain();
			svc_dp.quiet = 1u; /* no training yet */
			svc_dp.phase = DP_RUN;
			/* the debug slave may read the receiver's pages from now on */
			TC_GATE(1);
		}
		break;
	case DP_RUN:
		typec_pass(k_now16());
		st = in_dp_lock_step();
		/*
		 * the source ended its training without a link: the receive path back to HDMI; a
		 * lost link keeps it for DP_PATH_MS (dp_path())
		 */
		if (st >= IN_ST_LOCKED && svc_mon_dp.status < IN_ST_LOCKED)
			count_up(&svc_mon_dp.links);
		if (st < IN_ST_LOCKED && svc_mon_dp.status >= IN_ST_LOCKED)
			svc_dp.lost = LOST_LINK;
		else if (st != IN_ST_NONE)
			svc_dp.lost = LOST_NO;
		else if (svc_mon_dp.status != IN_ST_NONE)
			in_dp_path_release();
		svc_mon_dp.status = st;
		dp_path();
		if (in_dp_gen() != svc_dp.gen)
			dp_verdict();
		dp_stream(st);
		svc_dp_hdr(svc_dp.hpd_low != 0u ? IN_ST_NONE : st);
		dp_port(st);
		dp_hold();
		break;
	default:
		/* DP_FAIL: the input stays off */
		break;
	}
}
