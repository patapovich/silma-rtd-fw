// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Glitch class of the HDMI input (design:glitch-return, beta-2; split out of svc/svc_hdmi.c like
 * svc/svc_hdmi_lq.c): the debounce of the on-line measure pops, the read-only fault triggers
 * (b)-(e) and the N_ok return count. A glitch with the clock stable parks the picture black
 * through svc_disp (EV_IN_GLITCH, backlight on); N_ok pops on the held timing bring it back
 * (EV_IN_RESUME). The receiver service owns the states and the timer and calls in here from its
 * RXS_LOCKED / RXS_GLITCH step. DEBUG: HR2 02, 05, 10, 11 (svc/hr2.h) through the HR hooks.
 */
#include "ip/hdmi_rx/mac.h"
#include "ip/measure/measure.h"
#include "ip/scaler/scaler.h"
#include "kernel/k.h"
#include "lib/disp_plan.h" /* HZ_PER_KHZ */
#include "lib/video_timing.h"
#include "svc/svc.h"
#include "svc/rx_timing.h"
#include "svc/svc_hdmi_hr.h"
#include "svc/hr2.h"
#include "svc/svc_hdmi_lab.h"
#include "svc/svc_hdmi_glitch.h"

static struct {
	struct pop_vote vote; /* debounce of the watch pops (RXS_LOCKED) */
	uint16_t t_pop;       /* tick of the newest watch pop, good or bad */
	uint8_t nok;          /* pops on the held timing in RXS_GLITCH */
	uint8_t range_seen;   /* MEASURE_RANGE_* bits seen at the last look */
	bool shown;         /* svc_disp armed its faults (EV_DISP_ARMED): they count as triggers */
	uint8_t trig;       /* HR2_TRIG_* of the last trigger seen (HR2 DB1F at the glitch entry) */
	bool hdmi;          /* the published input is HDMI: the packet watch runs */
	uint16_t t_pkt;     /* tick of the last packet-watch look */
	uint8_t pkt_seen;   /* HDMIRX_PKT_AVI / _GCP seen since the timing was published */
	uint8_t pkt_trig;   /* HR2_TRIG_FORMAT / _PACKET of the last look, 0 = clean */
	uint8_t mute_clear; /* looks in a row with the AV mute clear while SVC_IN_HDMI.avmute */
	uint8_t mute_count; /* AV mute entries since boot (HR2 DB3E, saturating) */
	const uint8_t XDATA *avi; /* the receiver's accepted AVI bytes (rx.avi), not a copy */
	uint8_t avi_now[HDMIRX_AVI_BYTES]; /* AVI bytes of the newest look */
} XDATA gl;

/**
 * svc_hdmi_glitch_watch() - start the vote on a newly published timing
 *
 * @signal: HDMIRX_SIGNAL_* of the input (HDMI: the packet watch runs; DVI has no packets, its
 *	    look reads the HDMI flag only)
 * @avi: AVI bytes 1-5 accepted in RXS_VERIFY (the format the packet watch compares with); the
 *	 caller's own state, kept by reference: it changes only in the next RXS_VERIFY, which
 *	 ends with a new call here
 *
 * The range flags seen now are the baseline: only a new bit counts as a trigger (design:glitch).
 * An AV mute of the source stays on over a new measure (SVC_IN_HDMI.avmute, the mode change of an
 * HDMI source runs inside its mute); a DVI input sends no packets, no look could end it.
 *
 * Context: main (svc_hdmi, after measure_watch_start() of the published timing).
 */
void svc_hdmi_glitch_watch(uint8_t signal, const uint8_t XDATA *avi)
{
	gl.vote.agree = 0u;
	gl.t_pop = k_now16();
	gl.shown = false;
	gl.range_seen = measure_range_flags();
	gl.hdmi = signal == HDMIRX_SIGNAL_HDMI;
	gl.pkt_seen = 0u;
	gl.pkt_trig = 0u;
	gl.avi = avi;
	if (!gl.hdmi)
		svc_hdmi_glitch_unmute();
}

/**
 * svc_hdmi_glitch_shown() - mark whether svc_disp has armed its fault checks
 * @shown: true on EV_DISP_ARMED in RXS_LOCKED, false when the picture is parked or lost
 *
 * The AV mute state (SVC_IN_HDMI.avmute) stays: svc_disp shows a parked picture again with the
 * background forced while the mute is on, and the looks after EV_DISP_ARMED end it as usual (a
 * resume shows no content of a muted source for up to PKT_WATCH_MS).
 *
 * Context: main (svc_hdmi).
 */
void svc_hdmi_glitch_shown(bool shown)
{
	gl.shown = shown;
	gl.mute_clear = 0u;
	gl.t_pkt = k_now16();
}

/**
 * svc_hdmi_glitch_unmute() - forget the AV mute of the source
 *
 * On a loss (another source may come) and on a DVI input. No event: the caller's EV_IN_LOST or
 * EV_IN_TIMING already forces the background, svc_disp reads svc_in.avmute when it shows.
 *
 * Context: main (svc_hdmi).
 */
void svc_hdmi_glitch_unmute(void)
{
	SVC_IN_HDMI.avmute = false;
	gl.mute_clear = 0u;
}

/*
 * AV mute of one look (see spec/seq/rx_pkt_watch.tsv; @bits: HDMIRX_PKT_*): SVC_IN_HDMI.avmute and
 * EV_IN_AVMUTE, the background only through svc_disp. No bool parameter: bit parameters take
 * the bit area of the internal RAM (LAB link).
 */
static void glitch_avmute(uint8_t bits)
{
	if ((bits & HDMIRX_PKT_AVMUTE) != 0u) {
		gl.mute_clear = 0u;
		if (SVC_IN_HDMI.avmute)
			return;
		SVC_IN_HDMI.avmute = true;
		if (gl.mute_count != UINT8_MAX)
			gl.mute_count++;
		hr2_put8(HR2_AVMUTE_COUNT, gl.mute_count);
		svc_input_hdmi(EV_IN_AVMUTE);
	} else if (SVC_IN_HDMI.avmute && ++gl.mute_clear >= AVMUTE_CLEAR_CHECKS) {
		SVC_IN_HDMI.avmute = false;
		svc_input_hdmi(EV_IN_AVMUTE);
	}
}

/* AVI bytes 1-5 of this window differ from the accepted ones (no AVI in the window: false) */
static bool glitch_avi_changed(void)
{
	uint8_t i;

	if (!hdmirx_mac_avi(gl.avi_now))
		return false;
	for (i = 0u; i < HDMIRX_AVI_BYTES; i++) {
		if (gl.avi_now[i] != gl.avi[i])
			return true;
	}
	return false;
}

/*
 * One packet-watch look every PKT_WATCH_MS (see spec/seq/rx_pkt_watch.tsv). HDMI input: flag gone
 * or other AVI bytes = HR2_TRIG_FORMAT; AVI or general control packet seen before and missing now =
 * HR2_TRIG_PACKET (belief, no yet). Between looks the last result stands.
 * Order (binding): the AVI read (hdmirx_mac_avi()) comes BEFORE hdmirx_mac_packet_watch(),
 * whose clears drop the AVI seen flag the read needs. A look reads registers and may post
 * EV_IN_AVMUTE (glitch_avmute()); both callers (svc_hdmi_glitch_packets()
 * in RXS_LOCKED, svc_hdmi_glitch_step() in RXS_GLITCH) run in the main loop, at most one per
 * receiver look. A DVI input has no packets: its look reads the HDMI flag only, and the flag up
 * (a change to HDMI without a clock loss) is HR2_TRIG_FORMAT (design:link-watch DVI look).
 */
static uint8_t glitch_pkt_look(void)
{
	uint8_t bits;

	if ((uint16_t)(k_now16() - gl.t_pkt) < PKT_WATCH_MS)
		return gl.pkt_trig;
	gl.t_pkt = k_now16();
	if (!gl.hdmi) {
		gl.pkt_trig = hdmirx_mac_hdmi_flag() ? HR2_TRIG_FORMAT : 0u;
		return gl.pkt_trig;
	}
	gl.pkt_trig = glitch_avi_changed() ? HR2_TRIG_FORMAT : 0u; /* read before the clears */
	bits = hdmirx_mac_packet_watch();
	if ((bits & HDMIRX_PKT_HDMI) == 0u)
		gl.pkt_trig = HR2_TRIG_FORMAT;
	if (gl.pkt_trig == 0u &&
	    (gl.pkt_seen & (uint8_t)~bits & (HDMIRX_PKT_AVI | HDMIRX_PKT_GCP)) != 0u)
		gl.pkt_trig = HR2_TRIG_PACKET;
	gl.pkt_seen |= bits & (HDMIRX_PKT_AVI | HDMIRX_PKT_GCP);
	glitch_avmute(bits);
	return gl.pkt_trig;
}

/**
 * svc_hdmi_glitch_packets() - packet watch of RXS_LOCKED: AV mute and trigger (f)
 *
 * Runs while the picture is shown, one look every PKT_WATCH_MS (see
 * spec/seq/rx_pkt_watch.tsv). The AV mute only forces the background (EV_IN_AVMUTE,
 * SVC_IN_HDMI.avmute); a format or packet anomaly with the clock stable is glitch
 * trigger (f) of design:glitch.
 *
 * Return: true when trigger (f) fired.
 *
 * Context: main (svc_hdmi, RXS_LOCKED).
 */
bool svc_hdmi_glitch_packets(void)
{
	if (!gl.shown || glitch_pkt_look() == 0u)
		return false;
	gl.trig = gl.pkt_trig;
	return true;
}

/**
 * svc_hdmi_glitch_is_shown() - whether the picture is shown with its fault checks armed
 *
 * Return: true after svc_hdmi_glitch_shown(true) until the next parking.
 *
 * Context: main (svc_hdmi).
 */
bool svc_hdmi_glitch_is_shown(void)
{
	return gl.shown;
}

/**
 * svc_hdmi_glitch_look() - one look at the on-line watch (design:measure)
 * @pop: buffer for the newest pop (its pixel clock is taken from @ref)
 * @ref: the published timing
 * @count: clock detector count of this look (the pop must fit it)
 *
 * A source that goes off gives no more pops. The last one before that can still end a glitch, so
 * no pop for MEASURE_WAIT_MS, the bound of one result, counts as a bad pop (the
 * receiver stayed in RXS_LOCKED for 6 s with the source off, no power saving).
 *
 * Return: the POP_* vote of a new pop, POP_BAD without one for MEASURE_WAIT_MS, or RX_LOOK_NONE.
 *
 * Context: main (svc_hdmi, RXS_LOCKED / RXS_GLITCH).
 */
uint8_t svc_hdmi_glitch_look(struct video_timing XDATA *pop, const struct video_timing XDATA *ref,
			     uint16_t count)
{
	uint8_t result = measure_watch_poll(pop);
	bool counting;
	uint8_t vote;

	if (result == MEASURE_WATCH_NONE) {
		if ((uint16_t)(k_now16() - gl.t_pop) < MEASURE_WAIT_MS)
			return RX_LOOK_NONE;
		result = MEASURE_WATCH_IDLE; /* the measure gives nothing any more */
	}
	gl.t_pop = k_now16();
	pop->pixel_khz = ref->pixel_khz;
	counting = result == MEASURE_WATCH_POP &&
		   video_timing_counting(pop, count, POP_CLK_TOL_SHIFT);
	vote = video_pop_vote(&gl.vote, pop, ref, counting, POP_AGREE);
	if (result == MEASURE_WATCH_ERROR)
		gl.trig = HR2_TRIG_MEAS_ERROR;
	else if (result == MEASURE_WATCH_IDLE)
		gl.trig = HR2_TRIG_MEAS_IDLE;
	else if (!counting)
		gl.trig = HR2_TRIG_NOT_COUNTING;
	else if (vote == POP_WAIT)
		gl.trig = HR2_TRIG_OTHER_TIMING;
	return vote;
}

/**
 * svc_hdmi_glitch_faults() - fault triggers (b)-(e) of design:glitch, read only
 *
 * The on-line range flags, the scaler faults and the display watchdog count only after svc_disp
 * armed them (EV_DISP_ARMED): its arm block clears them, before that they hold the set-up
 * history and svc_disp judges them itself (the clean frames of its tune). A new range bit
 * counts; the bits seen at every look, shown or not, are the baseline.
 * (N60): storms of 5-26 glitches, 16-38 s black, each glitch escalated to
 * a new measure and a new return tune. The arm gating alone did not stop them: they came with
 * host reads every ~1.8 s and not without (pops that do not count and range bits alternate).
 *
 * Return: true when a trigger fired.
 *
 * Context: main (svc_hdmi, RXS_LOCKED).
 */
bool svc_hdmi_glitch_faults(void)
{
	/* LAB C5 3A (test L15): the ride-through leaves the VS over-range out; else all count */
	uint8_t range = (uint8_t)(measure_range_flags() & (uint8_t)~SVC_HDMI_LAB_RANGE_DROP);
	bool fresh = (range & (uint8_t)~gl.range_seen) != 0u;

	gl.range_seen = range;
	hr2_put8(HR2_RANGE_FLAGS, range);
	if (!gl.shown)
		return false;
	if (fresh) {
		gl.trig = HR2_TRIG_RANGE;
		return true;
	}
	if (scaler_faults() != SCALER_FAULT_NONE) {
		gl.trig = HR2_TRIG_SCALER_FAULT;
		return true;
	}
	if (scaler_watchdog_tripped()) {
		gl.trig = HR2_TRIG_WATCHDOG;
		return true;
	}
	return false;
}

/**
 * svc_hdmi_glitch_enter() - RXS_GLITCH entry: svc_disp parks black (EV_IN_GLITCH)
 * @pop: the newest watch pop (its values go to the HR2 trigger record)
 *
 * No PHY, HPD, DPLL, scaler or stream write here (design:glitch); the caller starts the state.
 * DEBUG: the trigger and the pop go to HR2 DB0A-DB0F, DB1F-DB24 (M1b beta-2 bench diagnosis: about
 * 16 entries a minute on a stable N30 source with the trigger unknown).
 *
 * Context: main (svc_hdmi, RXS_LOCKED).
 */
void svc_hdmi_glitch_enter(const struct video_timing XDATA *pop)
{
	/* before the arm (set-up or return tune) or after it: HR2 flag_armed */
	if (gl.shown) /* constant arguments: no spill temporary in the internal RAM */
		hr2_flags(HR2_FLAG_IN_GLITCH | HR2_FLAG_ARMED, HR2_FLAG_FAST | HR2_FLAG_CLK_LOST);
	else
		hr2_flags(HR2_FLAG_IN_GLITCH, HR2_FLAG_FAST | HR2_FLAG_CLK_LOST | HR2_FLAG_ARMED);
	gl.nok = 0u;
	gl.shown = false;
	hr2_bad(gl.trig, pop);
	svc_hdmi_ring_ev(LAB_RING_EV_GLITCH, gl.trig, pop); /* LAB: the event ring, an observer */
	gl.trig = 0u; /* the next entry records only a trigger of its own look */
	hr2_glitch();
	svc_input_hdmi(EV_IN_GLITCH);
}

/* N_ok of design:glitch: GLITCH_NOK_FAST_FRAMES at GLITCH_NOK_EDGE_HZ or more, else the slow one */
static uint8_t glitch_nok_needed(const struct video_timing XDATA *ref)
{
	uint32_t frame = (uint32_t)ref->h_total * ref->v_total;

	if (ref->pixel_khz * HZ_PER_KHZ >= frame * GLITCH_NOK_EDGE_HZ)
		return GLITCH_NOK_FAST_FRAMES;
	return GLITCH_NOK_SLOW_FRAMES;
}

/**
 * svc_hdmi_glitch_step() - one RXS_GLITCH look
 * @vote: svc_hdmi_glitch_look() result of this look (RX_LOOK_NONE without a pop)
 * @ref: the held timing
 * @since_ms: time since RXS_GLITCH began (the first bad frame)
 *
 * N_ok pops on the held timing in a row return (EV_IN_RESUME); GLITCH_ESCALATE_MS after the
 * first bad frame without that return the timing is measured again (design:glitch). While a packet
 * trigger (f) lasts no pop counts; at the bound the format is verified again (GLITCH_REVERIFY).
 * A packet-watch look runs inside (register reads, AV mute events; order: glitch_pkt_look()).
 *
 * Return: GLITCH_WAIT, GLITCH_RESUME, GLITCH_ESCALATE or GLITCH_REVERIFY.
 *
 * Context: main (svc_hdmi, RXS_GLITCH).
 */
uint8_t svc_hdmi_glitch_step(uint8_t vote, const struct video_timing XDATA *ref, uint16_t since_ms)
{
	if (vote == POP_SAME && glitch_pkt_look() == 0u && ++gl.nok >= glitch_nok_needed(ref)) {
		gl.range_seen = measure_range_flags();
		hr2_put8(HR2_NOK, gl.nok);
		hr2_flags(HR2_FLAG_FAST, HR2_FLAG_IN_GLITCH);
		svc_input_hdmi(EV_IN_RESUME);
		return GLITCH_RESUME;
	}
	if (vote != POP_SAME && vote != RX_LOOK_NONE)
		gl.nok = 0u;
	if (since_ms >= GLITCH_ESCALATE_MS) {
		hr2_flags(0u, HR2_FLAG_FAST);
		return gl.pkt_trig != 0u ? GLITCH_REVERIFY : GLITCH_ESCALATE;
	}
	return GLITCH_WAIT;
}
