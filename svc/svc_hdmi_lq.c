// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Link-quality monitor of the HDMI input (design:link-watch, reference build link-quality steps):
 * one proxy sample every LQ_POLL_MS (the CH0 character-error update flag) and the MAC bit errors
 * with it, one window every LQ_WINDOW_MS (their sums, PHY lane error counts for the export only),
 * the class and the level-2 limiter of lib/link_quality. Level 1 runs here on a MARGINAL class
 * (design:readapt-timing); level 2 starts on the proxy criterion only. The receiver service feeds
 * it from its RXS_LOCKED look, so it never runs while the picture is parked, except the LAB sweep
 * park: counts only (svc_hdmi_lq_hold()). DEBUG: HR D0-DD (svc/hr_lq.h) and HR2 12-13, 17-18, 1B
 * (svc/hr2.h) through the HR hooks; release writes nothing of it. HR2 CED bytes and suspension
 * counts follow in gamma.
 */
#include "ip/hdmi_rx/mac.h"
#include "ip/hdmi_rx/phy.h"
#include "kernel/k.h"
#include "lib/link_quality.h"
#include "lib/lq_limits.h" /* LQ_LEVEL1_ENABLE */
#include "svc/hr_lq.h"
#include "svc/rx_timing.h"
#include "svc/svc_hdmi_hr.h"
#include "svc/hr2.h"
#include "svc/svc_hdmi_lq.h"

#if CHIP_RX_LINK_QUALITY

/* proxy samples per window */
#define LQ_WINDOW_POLLS (LQ_WINDOW_MS / LQ_POLL_MS)
/* unit change, TMDS rate in 100 kHz steps -> MHz (the CED bound counts MHz) */
#define LQ_100KHZ_PER_MHZ 10u
/* HR lane error words follow each other */
#define HR_LQ_LANE_STEP (HR_LQ_PHY_ERR_L1 - HR_LQ_PHY_ERR_L0)
/* saturation value of the 16-bit sums and ages */
#define LQ_U16_MAX ((uint16_t)~0u)

static struct {
	bool on;        /* started and not stopped */
	bool proxy_off; /* the CH0 flag stayed set after LQ_PROXY_REARM_MAX re-arms */
	bool hold;      /* LAB sweep armed: windows export the counts, no class, no action */
	bool readapt;   /* a level-1 adaptation window is open */
	bool first;     /* the next window is the first one after a link-up (design:cdr-learning) */
	bool retune;    /* last level-2 came from the limiter, not the design:cdr-learning rule */
	uint8_t ra_wait;     /* ms until the level-1 window may close */
	uint16_t t_ra;       /* tick of the last level-1 step */
	uint8_t polls;       /* proxy samples in the current window */
	uint8_t lines;       /* bit-error line count of the last MAC sample (export) */
	uint8_t stuck;       /* re-arms in a row after which the flag still read set */
	uint16_t t_poll;     /* tick of the last proxy sample */
	uint16_t secs;       /* monitored seconds (windows, wrapping), time base of the limiter */
	uint16_t last_try_s; /* secs at the last level-2 try (HR age) */
	struct lq_sample w;  /* counts of the current window */
	struct lq_state cls; /* class and limiter state */
	uint16_t lane[HDMIRX_PHY_ERR_WORDS]; /* PHY error words of the last window */
} XDATA lq;

/**
 * svc_hdmi_lq_start() - set the counters up and begin a new INIT span
 * @rate_100khz: TMDS clock of the locked band, 100 kHz units (CED error-count bound)
 * @link_up: true = a link-up published a new timing: a BAD first window asks for the learning
 *           search (design:cdr-learning); false = the return from a level-2 re-set
 *
 * The bench order of the reference build link-quality steps (ip verbs); called at every ACTIVE
 * entry, so a return from a glitch or a level-2 re-set starts INIT again (design:link-watch: INIT
 * after a suspension).
 *
 * Context: main (svc_hdmi, EV_DISP_ARMED in RXS_LOCKED).
 */
void svc_hdmi_lq_start(uint16_t rate_100khz, bool link_up)
{
	lq.first = link_up;
	lq.retune = false;
	hdmirx_mac_ced_start(rate_100khz / LQ_100KHZ_PER_MHZ);
	hdmirx_mac_bed_start();
	hdmirx_phy_errors_on(true);
	lq.cls.level1 = LQ_LEVEL1_ENABLE;
	lq_begin(&lq.cls);
	lq.on = true;
	lq.hold = false;
	lq.proxy_off = false;
	hr2_put8(HR2_CLEAR_TRIAL, 0u); /* the HR2 CLEAR_* bits follow this span */
	lq.polls = 0u;
	lq.stuck = 0u;
	lq.w.proxy = 0u;
	lq.w.bed_errors = 0u;
	lq.t_poll = k_now16();
}

/**
 * svc_hdmi_lq_level1_end() - close an open level-1 adaptation window now
 *
 * A glitch stops the looks that would close it: the equaliser must not go on adapting on a
 * disturbed signal (design:readapt-timing). The step after an open window is STEP_DONE.
 *
 * Context: main (svc_hdmi, glitch entry; svc_hdmi_lq_stop()).
 */
void svc_hdmi_lq_level1_end(void)
{
	if (lq.readapt)
		(void)hdmirx_phy_readapt_step();
	lq.readapt = false;
}

/**
 * svc_hdmi_lq_stop() - counting off (reference build input loss step); the limiter state is kept
 *
 * Context: main (svc_hdmi, input loss or a new measure).
 */
void svc_hdmi_lq_stop(void)
{
	if (!lq.on)
		return;
	lq.on = false;
	lq.hold = false;
	svc_hdmi_lq_level1_end();
	hdmirx_mac_ced_stop();
	hdmirx_phy_errors_on(false);
}

/**
 * svc_hdmi_lq_hold() - keep counting for the LAB sweep, without class or action
 *
 * A newly armed CDR / EQ sweep (design:lab-sweep, test L16) parks the picture; the sweep is scored
 * from the PHY lane and MAC bit-error counts of HR D0-D9, so the windows keep closing and exporting
 * them, but the class, the limiter and level 1 / level 2 stay out until svc_hdmi_lq_start() or
 * svc_hdmi_lq_stop(). No-op when counting is off (no picture was shown before the arm). The flag
 * stays in this file in release too: the monitor may not ask a LAB hook of another service
 * (docs/code_style_examples.md 59); release cost 39 B code + 1 B XDATA (build 2026-12-11).
 *
 * Context: main (svc_hdmi, EV_LAB park, LAB builds).
 */
void svc_hdmi_lq_hold(void)
{
	lq.hold = lq.on;
}

/*
 * One proxy sample. A set flag counts and re-arms the counting; when the flag still reads set
 * right after the re-arm LQ_PROXY_REARM_MAX times in a row, the proxy is off for this span
 * (reference build link-quality step).
 */
static void lq_proxy_sample(void)
{
	uint8_t flags = hdmirx_mac_ced_flags();

	if (lq.proxy_off || (flags & HDMIRX_CED_FLAG_CH0) == 0u)
		return;
	lq.w.proxy++;
	hdmirx_mac_ced_rearm();
	if ((hdmirx_mac_ced_flags() & HDMIRX_CED_FLAG_CH0) == 0u) {
		lq.stuck = 0u;
		hr2_clear_trial(HR2_CLEAR_OK);
	} else if (++lq.stuck >= LQ_PROXY_REARM_MAX) {
		lq.proxy_off = true;
		hr2_clear_trial(HR2_CLEAR_PROXY_OFF);
	}
}

/* one MAC bit-error sample (the last counting period) into the sum of the window, saturating */
static void lq_bed_sample(void)
{
	uint8_t n = hdmirx_mac_bed_errors(&lq.lines);

	if (n > UINT8_MAX - lq.w.bed_errors)
		lq.w.bed_errors = UINT8_MAX;
	else
		lq.w.bed_errors += n;
}

/* level 1 (design:readapt-timing): one step of hdmirx_phy_readapt_step(), the next after its wait
 */
static void lq_readapt(uint16_t now)
{
	if (!lq.readapt) /* a new level 1, asked by the class or by LAB C5 39 */
		hr_inc8(HR_LQ_READAPT_L1);
	lq.ra_wait = hdmirx_phy_readapt_step();
	lq.t_ra = now;
	lq.readapt = lq.ra_wait != STEP_DONE;
}

/* PHY error counts of the four lanes into lq.lane; return their sum (saturated) */
static uint16_t lq_lane_sum(void)
{
	uint16_t sum = 0u;
	uint8_t i;

	hdmirx_phy_errors(lq.lane);
	for (i = 0u; i < HDMIRX_PHY_ERR_LANES; i++) {
		if (lq.lane[i] > LQ_U16_MAX - sum)
			sum = LQ_U16_MAX;
		else
			sum += lq.lane[i];
	}
	return sum;
}

/**
 * svc_hdmi_lq_learn_poll() - one sample into a learning score window (design:cdr-learning)
 * @w: window the proxy sample counts into (polls, proxy); the MAC errors gather in the monitor
 *
 * The same sample and re-arm as the monitor's window (the monitor is stopped during the
 * search). Context: main, every LQ_POLL_MS of the window.
 */
void svc_hdmi_lq_learn_poll(struct learn_window XDATA *w) BANKED
{
	uint8_t seen = lq.w.proxy;

	lq_proxy_sample();
	if (lq.w.proxy != seen)
		w->proxy++;
	w->polls++;
	lq_bed_sample();
}

/**
 * svc_hdmi_lq_learn_drop() - start the MAC error sum of a score window at 0
 *
 * A sample holds the last counting period only, so what the settle time counted never comes into
 * the window. Context: main.
 */
void svc_hdmi_lq_learn_drop(void) BANKED
{
	lq.w.bed_errors = 0u;
}

/**
 * svc_hdmi_lq_learn_counts() - PHY error sum and MAC bit errors of a learning score window
 * @w: window out (phy_errors, bed_errors)
 *
 * The MAC errors are the sum of the window's samples; the PHY sum is for the LAB C5 3C export only,
 * the score leaves it out. Context: main.
 */
void svc_hdmi_lq_learn_counts(struct learn_window XDATA *w) BANKED
{
	w->phy_errors = lq_lane_sum();
	w->bed_errors = lq.w.bed_errors;
}

/**
 * svc_hdmi_lq_first() - does the first window after a link-up still run
 *
 * Context: main (svc_hdmi, a glitch of a locked link).
 * Return: 1 = it runs, 0 = it has passed or counting is off.
 */
uint8_t svc_hdmi_lq_first(void)
{
	return lq.on && lq.first ? 1u : 0u;
}

/**
 * svc_hdmi_lq_retune() - tell whether the level-2 park was a re-tune of the limiter
 * @now_s: out: the monitored seconds of that window (wrapping)
 *
 * The time base of the design:cdr-learning drop rule (learn_cache_retune()): the learning in code
 * bank 1 may not read the tick, so the monitor gives its own seconds (an earlier
 * choice undone). A design:cdr-learning search of a BAD first window is no re-tune (this flag
 * instead of a new action value, which spilled IRAM in the receiver look).
 *
 * Context: main (svc_hdmi_learn_begin() of a search, before svc_hdmi_lq_start()).
 * Return: true when the limiter asked for the level-2 re-set since the last start.
 */
bool svc_hdmi_lq_retune(uint16_t XDATA *now_s) BANKED
{
	*now_s = lq.secs;
	return lq.retune;
}

/* both exits of a window end: the next window is no first window and counts from zero */
static void lq_window_next(void)
{
	lq.first = false;
	lq.w.proxy = 0u;
	lq.w.bed_errors = 0u;
	lq.polls = 0u;
}

/* window end: counts read, class, limiter; DEBUG export of the window */
static uint8_t lq_window_end(void)
{
	uint8_t i;
	uint8_t cls;
	uint8_t act;

	/* the lane counts are export only: no class (lib/link_quality.c) */
	hdmirx_phy_errors(lq.lane);
	for (i = 0u; i < HDMIRX_PHY_ERR_LANES; i++)
		hr_put16(HR_LQ_PHY_ERR_L0 + i * HR_LQ_LANE_STEP, lq.lane[i]);
	hr_put8(HR_LQ_BED_ERRORS, lq.w.bed_errors);
	hr_put8(HR_LQ_BED_LINES, lq.lines);
	/* LAB sweep: the counts are the score source (L16), the class must not act */
	if (lq.hold) {
		lq_window_next();
		return LQ_ACT_NONE;
	}
	/*
	 * Wraps: lq_action() and learn_cache_retune() take differences only (a saturated clock
	 * stopped the limiter after 18 h of picture).
	 */
	lq.secs++;
	cls = lq_window(&lq.cls, &lq.w);
	act = lq_action(&lq.cls, cls, lq.secs);
	hr_put8(HR_LQ_GRADE, cls);
	hr2_put8(HR2_PROXY, lq.w.proxy);
	hr2_put8(HR2_BAD_WINDOWS, lq.cls.bad_run);
	hr2_put8(HR2_CLASS, cls);
	hr2_glitch_tick();
	/* LQ_REASON_* bits are the HR2_REASON_* bits (same layout, spec/video/hr2.tsv reason) */
	hr2_put8(HR2_REASON, lq.cls.reason);
	if (act == LQ_ACT_LEVEL2) {
		hr_inc8(HR_LQ_READAPT_L2);
		lq.last_try_s = lq.secs;
		lq.retune = true;
	} else if (act == LQ_ACT_LEVEL1) {
		svc_hdmi_lq_level1();
	}
	hr_put16(HR_LQ_READAPT_AGE, lq.secs - lq.last_try_s);
	/*
	 * (design:cdr-learning; whether it pays off: LAB L2c): the first window after a
	 * link-up that meets the per-window BAD criterion (spec/video/lq_limits.tsv bad_proxy;
	 * bad_run counts it) asks for the level-2 park and PHY set, which runs the learning search
	 * (svc_hdmi), outside the level-2 limiter and its HR counts.
	 */
	if (lq.first && lq.cls.bad_run != 0u)
		act = LQ_ACT_LEVEL2;
	lq_window_next();
	return act;
}

/**
 * svc_hdmi_lq_level1() - start a level-1 re-adaptation now unless one runs
 *
 * Asked by the MARGINAL class (lq_window_end()) and by the receiver service when its LAB C5 39
 * force is due (test L2b); a request that meets a running level 1 is dropped (the tries are
 * seconds apart, a level 1 lasts milliseconds).
 *
 * Context: main (svc_hdmi; the LAB force before svc_hdmi_lq_feed() of the same look).
 */
void svc_hdmi_lq_level1(void)
{
	if (!lq.readapt)
		lq_readapt(k_now16());
}

/**
 * svc_hdmi_lq_feed() - take the proxy sample and close the window when they are due
 *
 * Called from every RXS_LOCKED look of a shown picture (every few ms); acts only every
 * LQ_POLL_MS (no own timer: the look already runs, and a parked picture is not fed).
 *
 * Context: main (svc_hdmi).
 * Return: LQ_ACT_LEVEL2 when the level-2 re-set is due, LQ_ACT_LEVEL1 when level 1 started
 * (run here: its window closes at a later look), else LQ_ACT_NONE.
 */
uint8_t svc_hdmi_lq_feed(void)
{
	uint16_t now;

	now = k_now16();
	if (lq.readapt && (uint16_t)(now - lq.t_ra) >= lq.ra_wait)
		lq_readapt(now);
	if (!lq.on || (uint16_t)(now - lq.t_poll) < LQ_POLL_MS)
		return LQ_ACT_NONE;
	/* a late look stretches the window a little (no catch-up bursts) */
	lq.t_poll = now;
	lq_proxy_sample();
	lq_bed_sample();
	if (++lq.polls < LQ_WINDOW_POLLS)
		return LQ_ACT_NONE;
	return lq_window_end();
}

#endif /* CHIP_RX_LINK_QUALITY */
