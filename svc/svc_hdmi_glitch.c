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
#include "ip/hdmi_rx/mac_vary.h"
#include "ip/measure/measure.h"
#include "ip/scaler/scaler.h"
#include "kernel/k.h"
#include "lib/disp_plan.h"     /* HZ_PER_KHZ */
#include "lib/policy_limits.h" /* POLICY_BOB */
#include "lib/video_timing.h"
#include "svc/svc.h"
#include "svc/avi_fields.h"
#include "svc/rx_timing.h"
#include "svc/svc_hdmi_hr.h"
#include "svc/hr2.h"
#include "lib/settings_values.h"
#include "lib/vary_image.h"
#include "lib/xcopy.h"
#include "svc/svc_hdmi_lab.h"
#include "svc/svc_hdmi_glitch.h"
#include "svc/svc_vrr.h"

/* the next source starts as SDR */
#if !SILMA_HDR_IN
#define GLITCH_HDR() ((void)0)
#define HDR_FORGET() ((void)0)
#elif SILMA_STUDY
#define HDR_FORGET()                                    \
	do {                                            \
		if (SVC_IN_HDMI.hdr_held == 0u)         \
			SVC_IN_HDMI.hdr = SVC_HDR_NONE; \
	} while (0)
#else
#define HDR_FORGET() (SVC_IN_HDMI.hdr = SVC_HDR_NONE)
#endif
#if SILMA_HDR_IN
#define GLITCH_HDR() glitch_hdr()
#endif
#if HDMIRX_VARY_IMAGE
#define GLITCH_VARY() glitch_vary()
#define VARY_FORGET() vary_put(0u)
#else
#define GLITCH_VARY() ((void)0)
#define VARY_FORGET() ((void)0)
#endif

#define MUTE_CLEAR_BITS 3u /* two counts share a byte: XDATA is short */
#define HDR_MISS_BITS   5u /* the rest of the byte */
STATIC_ASSERT((AVMUTE_CLEAR_CHECKS >> MUTE_CLEAR_BITS) == 0u, "the checks fit gl.mute_clear");

/* gl.pkt_trig: the look before found another format too (no HR2_TRIG_* has this bit) */
#define PKT_HELD 0x80u
STATIC_ASSERT((HR2_TRIG_FORMAT & PKT_HELD) == 0u, "the held bit is free");

/* the trigger is a word for HR2 and the LAB ring only: no code for it in a release image */
#if SILMA_DEBUG
#define TRIG_SET(t) (gl.trig = (t))
#define TRIG_GET()  (gl.trig)
#else
#define TRIG_SET(t) ((void)(t))
#define TRIG_GET()  0u
#endif

/*
 * a source that varies its frame rate and loses the first line of its frames (scaler_loose): the
 * flags of the syncs are no trigger, and pops that do not count or show another timing are none
 * for ODD_RUN_MS; POP_AGREE pops that agree on another timing still are a timing change
 */
#define GLITCH_MAY_LOOSE (SILMA_VRR && SVC_VRR_LOST_LINE)
#if GLITCH_MAY_LOOSE
/*
 * (twice the longest run seen, 127 ms): a run of such pops ends the
 * picture when it lasts longer, and never one alone
 */
#define ODD_RUN_MS       250u
#define GLITCH_LOOSE()   (scaler_loose != 0u)
#define RANGE_COUNTED(r) (GLITCH_LOOSE() ? (uint8_t)((r) & MEASURE_RANGE_OVERFLOW) : (uint8_t)(r))
#else
#define GLITCH_LOOSE()   false
#define RANGE_COUNTED(r) (r)
#endif

static struct {
	struct pop_vote vote; /* debounce of the watch pops (RXS_LOCKED) */
	uint16_t t_pop;       /* tick of the newest watch pop, good or bad */
	uint8_t nok;          /* pops on the held timing in RXS_GLITCH */
	uint8_t range_seen;   /* MEASURE_RANGE_* bits seen at the last look */
	bool shown; /* svc_disp armed its faults (EV_DISP_ARMED): they count as triggers */
#if SILMA_DEBUG
	uint8_t trig; /* HR2_TRIG_* of the last trigger seen (HR2 DB1F at the glitch entry) */
#endif
	bool hdmi;        /* the published input is HDMI: the packet watch runs */
	uint16_t t_pkt;   /* tick of the last packet-watch look */
	uint8_t pkt_seen; /* HDMIRX_PKT_AVI / _GCP seen since the timing was published */
	uint8_t pkt_trig; /* HR2_TRIG_FORMAT / _PACKET of the last look, 0 = clean; PKT_HELD */
	uint8_t mute_clear : MUTE_CLEAR_BITS; /* looks in a row: mute clear, avmute set */
	/* cppcheck-suppress unusedStructMember ; only an image with the setting HDR counts */
	uint8_t hdr_miss : HDR_MISS_BITS;  /* looks in a row without a DRM InfoFrame */
	uint8_t mute_count;                /* AV mute entries since boot (HR2 DB3E, saturating) */
	uint8_t avi_now[HDMIRX_AVI_BYTES]; /* AVI bytes of the newest look */
#if HDMIRX_VARY_IMAGE
	uint8_t vary; /* HR2_VARY_*: what the source says about variable refresh */
#endif
#if GLITCH_MAY_LOOSE
	bool odd_pop;   /* scaler_loose: the last pop was such a one */
	uint16_t t_odd; /* tick of the first one of its run */
#endif
} XDATA gl;

#if HDMIRX_VARY_IMAGE
static void vary_put(uint8_t v)
{
	gl.vary = v;
	hr2_put8(HR2_VARY, v);
}
#endif

/* static helpers: a BANKED function must not end with a BANKED call (docs/banking.md) */
static void glitch_unmute(void)
{
	SVC_IN_HDMI.avmute = false;
	gl.mute_clear = 0u;
	HDR_FORGET();
	VARY_FORGET();
}

static void glitch_tell(void)
{
	svc_input_hdmi(EV_IN_GLITCH);
}

/**
 * svc_hdmi_glitch_watch() - start the vote on a newly published timing
 *
 * @signal: HDMIRX_SIGNAL_* of the input (HDMI: the packet watch runs; DVI has no packets, its
 *	    look reads the HDMI flag only)
 *
 * The packet watch compares with the AVI facts in SVC_IN_HDMI: published before this call.
 * The range flags seen now are the baseline: only a new bit counts as a trigger (design:glitch).
 * An AV mute of the source stays on over a new measure (SVC_IN_HDMI.avmute, the mode change of an
 * HDMI source runs inside its mute); a DVI input sends no packets, no look could end it.
 *
 * Context: main (svc_hdmi, after measure_watch_start() of the published timing).
 */
void svc_hdmi_glitch_watch(uint8_t signal) BANKED
{
	gl.vote.agree = 0u;
	gl.t_pop = k_now16();
	gl.shown = false;
	gl.range_seen = measure_range_flags();
	gl.hdmi = signal == HDMIRX_SIGNAL_HDMI;
	gl.pkt_seen = 0u;
	gl.pkt_trig = 0u;
	if (!gl.hdmi)
		glitch_unmute();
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
void svc_hdmi_glitch_shown(bool shown) BANKED
{
	gl.shown = shown;
	gl.mute_clear = 0u;
	gl.t_pkt = k_now16();
}

/**
 * svc_hdmi_glitch_unmute() - forget the AV mute and the transfer function of the source
 *
 * On a loss (another source may come) and on a DVI input. No event: the caller's EV_IN_LOST or
 * EV_IN_TIMING already forces the background, svc_disp reads svc_in.avmute when it shows.
 *
 * Context: main (svc_hdmi).
 */
void svc_hdmi_glitch_unmute(void) BANKED
{
	glitch_unmute();
}

#if SILMA_HDR_IN
/* (a sink keeps the last values for about 2 s): then the input is SDR again */
#define HDR_MISS_LOOKS (HDR_KEEP_MS / PKT_WATCH_MS)
STATIC_ASSERT((HDR_MISS_LOOKS >> HDR_MISS_BITS) == 0u, "the looks fit gl.hdr_miss");
STATIC_ASSERT(HDMIRX_HDR_SDR == SVC_HDR_NONE && HDMIRX_HDR_PQ == SVC_HDR_PQ &&
		      HDMIRX_HDR_HLG == SVC_HDR_HLG,
	      "the codes of the MAC are those of svc_in");

#if SILMA_DP || SILMA_VGA_IN
#define HDR_PUBLISH()                                 \
	do {                                          \
		if (svc_input_hdmi_counts())          \
			svc_in.hdr = SVC_IN_HDMI.hdr; \
	} while (0)
#else
#define HDR_PUBLISH() ((void)0)
#endif

/* a forced transfer function (C5 49 1F) stays */
#if SILMA_STUDY
#define HDR_IS_HELD() (SVC_IN_HDMI.hdr_held != 0u)
#else
#define HDR_IS_HELD() false
#endif

/* the body of svc_hdmi_glitch_hdr() */
static void glitch_hdr(void)
{
	uint8_t v;

	/* cppcheck-suppress knownConditionTrueFalse ; only a study image holds it */
	if (HDR_IS_HELD())
		return;
	v = svc_set_get(SV_HDR); /* Off = 0 = SVC_HDR_NONE */
	if (v != 0u) {
		v = hdmirx_mac_hdr();
		if (v != HDMIRX_HDR_NO_PACKET) {
			gl.hdr_miss = 0u;
		} else if (gl.hdr_miss < HDR_MISS_LOOKS) {
			gl.hdr_miss++;
			return;
		}
		if (v == HDMIRX_HDR_NO_PACKET)
			v = SVC_HDR_NONE;
	}
	if (SVC_IN_HDMI.hdr == v)
		return;
	SVC_IN_HDMI.hdr = v;
	HDR_PUBLISH();
	k_post(SVC_SET, EV_SET_PICTURE);
}

/**
 * svc_hdmi_glitch_hdr() - the transfer function of the source into SVC_IN_HDMI.hdr (design:hdr)
 *
 * With the setting HDR Off nothing is read or written. A change is no glitch: the picture stays
 * and svc_disp_pic changes its colour stages (EV_SET_PICTURE).
 *
 * Context: main (svc_hdmi: at a publish, then in every packet look).
 */
void svc_hdmi_glitch_hdr(void) BANKED
{
	glitch_hdr();
}
#endif

#if HDMIRX_VARY_IMAGE
STATIC_ASSERT(HDMIRX_VARY_SEEN == HR2_VARY_SEEN && HDMIRX_VARY_ON == HR2_VARY_ON &&
		      HDMIRX_VARY_AGE == HR2_VARY_AGE,
	      "the codes of the MAC are those of the export");

/* what the source says about variable refresh (design:vrr "What the source says") */
static void glitch_vary(void)
{
	uint8_t v = 0u;

	if (svc_vrr_on() != 0u)
		v = hdmirx_vary_look(gl.vary);
	vary_put(v);
}

#define VARY_ON_ANY (HDMIRX_VARY_ON | (HDMIRX_VARY_ON << HDMIRX_VARY_HALF))

/**
 * svc_hdmi_varies() - whether the shown HDMI source varies its refresh rate (the row VRR of the
 * page Signal)
 *
 * Its packets say so, or its V total moves: a source may vary it without a word.
 *
 * Return: 1 = yes; 0 = no, with both settings Off, or another input counts.
 *
 * Context: main (svc_osd).
 */
uint8_t svc_hdmi_varies(void) BANKED
{
	if (!svc_input_hdmi_counts())
		return 0u;
	if (svc_vrr_moved() != 0u)
		return 1u;
	if ((gl.vary & VARY_ON_ANY) != 0u)
		return 1u;
	return 0u;
}
#endif

/*
 * AV mute of one look (see seq/rx_pkt_watch.tsv; @bits: HDMIRX_PKT_*): SVC_IN_HDMI.avmute and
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

STATIC_ASSERT(AVI_VIC_IT == 0u && AVI_VIC_VGA == 1u, "the VICs up to VGA are the full range ones");

/* the range an RGB source sends (design:range); these read gl.avi_now: XDATA is short in DP images
 */
static bool glitch_avi_limited(void)
{
	uint8_t q = (uint8_t)(gl.avi_now[AVI_QUANT_BYTE] & AVI_QUANT_MASK);

	if (q == AVI_QUANT_LIMITED)
		return true;
	/* plain returns: a computed bool takes one of the 128 bits of the internal RAM */
	if (q == AVI_QUANT_FULL || gl.avi_now[AVI_VIC_BYTE] <= AVI_VIC_VGA)
		return false;
	return true;
}

/* the matrix of a YCbCr source (design:ycc): SVC_FMT_YCC_* */
static uint8_t glitch_avi_matrix(void)
{
	uint8_t v = (uint8_t)(gl.avi_now[AVI_MATRIX_BYTE] & AVI_MATRIX_MASK);
	uint16_t lines;

	if (v == AVI_MATRIX_709)
		return SVC_FMT_YCC_709;
	if (v == AVI_MATRIX_EXT) {
		v = (uint8_t)(gl.avi_now[AVI_EXT_BYTE] & AVI_EXT_MASK);
		if (v >= AVI_EXT_2020)
			return SVC_FMT_YCC_2020;
		return v == AVI_EXT_709 ? SVC_FMT_YCC_709 : SVC_FMT_YCC_601;
	}
	if (v == 0u) {
		lines = SVC_IN_HDMI.t.v_active;
		if (SVC_IN_HDMI.field != SVC_FIELD_NONE)
			lines += lines;
		if (lines > AVI_SD_LINES)
			return SVC_FMT_YCC_709;
	}
	return SVC_FMT_YCC_601;
}

/* no SVC_FMT_* value: a colour format RXS_VERIFY refuses */
#define AVI_FMT_NONE 0xFFu

/* the format gl.avi_now says */
static uint8_t glitch_avi_fmt(void)
{
	uint8_t v = (uint8_t)(gl.avi_now[AVI_COLOUR_BYTE] & AVI_COLOUR_MASK);
	uint8_t fmt = 0u;

	if (v == AVI_COLOUR_RGB)
		return glitch_avi_limited() ? SVC_FMT_LIMITED : 0u;
	if (v == AVI_COLOUR_422)
		fmt = SVC_FMT_HALF;
	else if (v != AVI_COLOUR_444)
		return AVI_FMT_NONE;
	if ((gl.avi_now[AVI_YCC_RANGE_BYTE] & AVI_YCC_RANGE_MASK) != AVI_YCC_RANGE_FULL)
		fmt |= SVC_FMT_LIMITED;
	return fmt | glitch_avi_matrix();
}

/**
 * svc_hdmi_avi_fmt() - what a pixel of an HDMI source means (design:range, design:ycc)
 * @avi: AVI bytes 1-5
 *
 * RGB: limited range by the AVI Q1:Q0 field when it says limited or full, else by the default of
 * the video format (VIC 0 = an IT timing and VIC 1 = 640x480 are full, every other VIC
 * limited). YCbCr: limited range unless YQ1:YQ0 says full, and the matrix by the colorimetry
 * fields, without them by the lines of the timing in SVC_IN_HDMI.
 *
 * Return: SVC_FMT_* bits of struct svc_in_timing.fmt; no such value for a refused colour format.
 *
 * Context: main (svc_hdmi).
 */
uint8_t svc_hdmi_avi_fmt(const uint8_t XDATA *avi) BANKED
{
	xdata_copy(gl.avi_now, avi, (uint8_t)sizeof(gl.avi_now));
	return glitch_avi_fmt();
}

/*
 * The AVI of this window says something else about the picture than what is published from the
 * accepted one (no AVI in the window: false). A source may write its VIC late
 * or change the content type or the colorimetry of an RGB picture while it stays as it is: no
 * reason for black.
 */
static bool glitch_avi_changed(void)
{
	if (!hdmirx_mac_avi(gl.avi_now))
		return false;
	if (glitch_avi_fmt() != SVC_IN_HDMI.fmt ||
	    (gl.avi_now[AVI_PIC_BYTE] & AVI_PIC_MASK) != SVC_IN_HDMI.pic_aspect ||
	    (uint8_t)((gl.avi_now[AVI_REPEAT_BYTE] & AVI_REPEAT_MASK) + 1u) !=
		    (SVC_IN_HDMI.pixel_rep & (uint8_t)~SVC_REP_KEPT))
		return true;
	return false;
}

/*
 * One packet-watch look every PKT_WATCH_MS (see seq/rx_pkt_watch.tsv). HDMI input: flag gone
 * or other AVI bytes = HR2_TRIG_FORMAT; AVI or general control packet seen before and missing now =
 * HR2_TRIG_PACKET (belief, no yet). Between looks the last result stands.
 * Order (binding): the AVI read (hdmirx_mac_avi()) comes BEFORE hdmirx_mac_packet_watch(),
 * whose clears drop the AVI seen flag the read needs. A look reads registers and may post
 * EV_IN_AVMUTE (glitch_avmute()); both callers (svc_hdmi_glitch_packets()
 * in RXS_LOCKED, svc_hdmi_glitch_step() in RXS_GLITCH) run in the main loop, at most one per
 * receiver look. A DVI input has no packets: its look reads the HDMI flag only, and the flag up
 * (a change to HDMI without a clock loss) is HR2_TRIG_FORMAT (design:link-watch DVI look).
 * A second look in a row with another format adds PKT_HELD: not one bad packet, the source changed.
 */
static uint8_t glitch_pkt_look(void)
{
	bool before = gl.pkt_trig != 0u && gl.pkt_trig != HR2_TRIG_PACKET;
	uint8_t bits;

	if ((uint16_t)(k_now16() - gl.t_pkt) < PKT_WATCH_MS)
		return gl.pkt_trig;
	gl.t_pkt = k_now16();
	if (!gl.hdmi) {
		gl.pkt_trig = hdmirx_mac_hdmi_flag() ? HR2_TRIG_FORMAT : 0u;
		if (before && gl.pkt_trig != 0u)
			gl.pkt_trig |= PKT_HELD;
		return gl.pkt_trig;
	}
	gl.pkt_trig = glitch_avi_changed() ? HR2_TRIG_FORMAT : 0u; /* read before the clears */
	GLITCH_VARY();                                             /* and this */
	bits = hdmirx_mac_packet_watch();
	if ((bits & HDMIRX_PKT_HDMI) == 0u)
		gl.pkt_trig = HR2_TRIG_FORMAT;
	if (before && gl.pkt_trig != 0u)
		gl.pkt_trig |= PKT_HELD;
	if (gl.pkt_trig == 0u &&
	    (gl.pkt_seen & (uint8_t)~bits & (HDMIRX_PKT_AVI | HDMIRX_PKT_GCP)) != 0u)
		gl.pkt_trig = HR2_TRIG_PACKET;
	gl.pkt_seen |= bits & (HDMIRX_PKT_AVI | HDMIRX_PKT_GCP);
	glitch_avmute(bits);
	GLITCH_HDR();
	return gl.pkt_trig;
}

/**
 * svc_hdmi_glitch_packets() - packet watch of RXS_LOCKED: AV mute and trigger (f)
 *
 * Runs while the picture is shown, one look every PKT_WATCH_MS (see
 * seq/rx_pkt_watch.tsv). The AV mute only forces the background (EV_IN_AVMUTE,
 * SVC_IN_HDMI.avmute); a format or packet anomaly with the clock stable is glitch
 * trigger (f) of design:glitch.
 *
 * Return: true when trigger (f) fired.
 *
 * Context: main (svc_hdmi, RXS_LOCKED).
 */
bool svc_hdmi_glitch_packets(void) BANKED
{
	if (!gl.shown || glitch_pkt_look() == 0u)
		return false;
	TRIG_SET(gl.pkt_trig & (uint8_t)~PKT_HELD);
	return true;
}

/**
 * svc_hdmi_glitch_is_shown() - whether the picture is shown with its fault checks armed
 *
 * Return: true after svc_hdmi_glitch_shown(true) until the next parking.
 *
 * Context: main (svc_hdmi).
 */
bool svc_hdmi_glitch_is_shown(void) BANKED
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
			     uint16_t count) BANKED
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
	/*
	 * the fields of an interlaced input differ by one line (spec/video/interlace.md D6);
	 * here, before @counting is known: behind it @counting takes a bit, and none is free
	 */
	if (POLICY_BOB && SVC_IN_HDMI.field != SVC_FIELD_NONE && pop->v_total == ref->v_total + 1u)
		pop->v_total = ref->v_total;
	counting = result == MEASURE_WATCH_POP &&
		   video_timing_counting(pop, count, POP_CLK_TOL_SHIFT);
	svc_vrr_fold(pop); /* design:vrr: V totals the display follows are the held timing */
	vote = video_pop_vote(&gl.vote, pop, ref, counting, POP_AGREE,
			      gl.shown ? POP_STEP_SHOWN : POP_AGREE);
#if GLITCH_MAY_LOOSE
	if ((vote != POP_BAD && vote != POP_WAIT) || result == MEASURE_WATCH_IDLE || !gl.shown ||
	    !GLITCH_LOOSE()) {
		gl.odd_pop = false;
	} else if (!gl.odd_pop) {
		gl.odd_pop = true;
		gl.t_odd = gl.t_pop;
		return RX_LOOK_NONE;
	} else if ((uint16_t)(gl.t_pop - gl.t_odd) < ODD_RUN_MS) {
		return RX_LOOK_NONE;
	}
#endif
	if (result == MEASURE_WATCH_ERROR)
		TRIG_SET(HR2_TRIG_MEAS_ERROR);
	else if (result == MEASURE_WATCH_IDLE)
		TRIG_SET(HR2_TRIG_MEAS_IDLE);
	else if (!counting)
		TRIG_SET(HR2_TRIG_NOT_COUNTING);
	else if (vote == POP_WAIT)
		TRIG_SET(HR2_TRIG_OTHER_TIMING);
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
bool svc_hdmi_glitch_faults(void) BANKED
{
	/* LAB C5 3A (test L15): the ride-through leaves the VS over-range out; else all count */
	uint8_t range = (uint8_t)(measure_range_flags() & (uint8_t)~SVC_HDMI_LAB_RANGE_DROP);
	bool fresh = RANGE_COUNTED(range & (uint8_t)~gl.range_seen) != 0u;

	gl.range_seen = range;
	hr2_put8(HR2_RANGE_FLAGS, range);
	if (!gl.shown)
		return false;
	if (fresh) {
		TRIG_SET(HR2_TRIG_RANGE);
		return true;
	}
	if (!GLITCH_LOOSE() && scaler_faults() != SCALER_FAULT_NONE) {
		TRIG_SET(HR2_TRIG_SCALER_FAULT);
		return true;
	}
	if (scaler_watchdog_tripped()) {
		TRIG_SET(HR2_TRIG_WATCHDOG);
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
void svc_hdmi_glitch_enter(const struct video_timing XDATA *pop) BANKED
{
	/* before the arm (set-up or return tune) or after it: HR2 flag_armed */
	if (gl.shown) /* constant arguments: no spill temporary in the internal RAM */
		hr2_flags(HR2_FLAG_IN_GLITCH | HR2_FLAG_ARMED, HR2_FLAG_FAST | HR2_FLAG_CLK_LOST);
	else
		hr2_flags(HR2_FLAG_IN_GLITCH, HR2_FLAG_FAST | HR2_FLAG_CLK_LOST | HR2_FLAG_ARMED);
	gl.nok = 0u;
	gl.shown = false;
	hr2_bad(TRIG_GET(), pop);
	/* LAB: the event ring, an observer */
	svc_hdmi_ring_ev(LAB_RING_EV_GLITCH, TRIG_GET(), pop);
	TRIG_SET(0u); /* the next entry records only a trigger of its own look */
	hr2_glitch();
	glitch_tell();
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
 * N_ok pops on the held timing (its exact V total) in a row return (EV_IN_RESUME);
 * GLITCH_ESCALATE_MS after the first bad frame without that return the timing is measured again
 * (design:glitch). While a packet trigger (f) lasts no pop counts; at the bound the format is
 * verified again (GLITCH_REVERIFY). Good pops with another format at two looks in a row do not wait
 * for the bound: the held picture can not come back, the source sends another format (an AVI change
 * alone was black for 1.2-1.5 s, bl-180r). A packet-watch look runs inside (register
 * reads, AV mute events; order: glitch_pkt_look()).
 *
 * Return: GLITCH_WAIT, GLITCH_RESUME, GLITCH_ESCALATE or GLITCH_REVERIFY.
 *
 * Context: main (svc_hdmi, RXS_GLITCH).
 */
uint8_t svc_hdmi_glitch_step(uint8_t vote, const struct video_timing XDATA *ref,
			     uint16_t since_ms) BANKED
{
	if (vote == POP_SAME && glitch_pkt_look() == 0u && ++gl.nok >= glitch_nok_needed(ref)) {
		gl.range_seen = measure_range_flags();
		hr2_put8(HR2_NOK, gl.nok);
		hr2_flags(HR2_FLAG_FAST, HR2_FLAG_IN_GLITCH);
		svc_input_hdmi(EV_IN_RESUME);
		return GLITCH_RESUME;
	}
	if (vote == POP_SAME && (gl.pkt_trig & PKT_HELD) != 0u) {
		hr2_flags(0u, HR2_FLAG_FAST);
		return GLITCH_REVERIFY;
	}
	if (vote != POP_SAME && vote != RX_LOOK_NONE)
		gl.nok = 0u;
	if (since_ms >= GLITCH_ESCALATE_MS) {
		hr2_flags(0u, HR2_FLAG_FAST);
		return gl.pkt_trig != 0u ? GLITCH_REVERIFY : GLITCH_ESCALATE;
	}
	return GLITCH_WAIT;
}
