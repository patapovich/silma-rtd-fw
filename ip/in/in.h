/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The input verb set (design:input-verbs): one set of verbs and codes for every kind of video
 * input, so the receiver policy treats an HDMI port and the USB-C DP input alike (one decide(),
 * the receiver rules of design:refusal-facts). Each kind implements the verbs in its own block as
 * in_<kind>_<verb>() (ip/dp_rx/in_dp.c: in_dp_*); a service that serves several kinds in one image
 * chooses the kind from the board's port list, without function pointers. The HDMI receiver still
 * talks to its blocks directly (svc/svc_hdmi.c); it moves behind these verbs with the input
 * service split (the first picture of the DP input), so the HDMI images stay as they are until
 * then.
 */
#ifndef SILMA_IP_IN_H
#define SILMA_IP_IN_H

#include "port/compiler.h"
#include "lib/records.h"      /* bool, E_* */
#include "lib/mode_policy.h"  /* struct policy_in, struct mode_decision */
#include "lib/video_timing.h" /* struct video_timing, struct video_window */

/* in_<kind>_status: how far the input got, the same codes for every kind */
#define IN_ST_NONE   0u /* no signal: nothing to lock to */
#define IN_ST_CLOCK  1u /* a signal, not locked yet (HDMI: clock seen; DP: a training runs) */
#define IN_ST_LOCKED 2u /* locked, no video description to show (DP: trained link, no stream) */
#define IN_ST_VIDEO \
	3u /* locked with a video description (accepted or refused: in_<kind>_error()) */

/* struct in_info.colour */
#define IN_COLOUR_RGB     0u
#define IN_COLOUR_YCC422  1u
#define IN_COLOUR_YCC444  2u
#define IN_COLOUR_Y_ONLY  3u /* one component only */
#define IN_COLOUR_UNKNOWN 4u /* not sent, or a reserved code */

/* in_<kind>_meas_src: the input has no source code of the off-line measure yet */
#define IN_MEAS_SRC_NONE 0xFFu

/**
 * struct in_info - what the input says about its pixels (the facts beside the timing)
 * @colour: IN_COLOUR_*
 * @depth: bits per component, 0 = unknown
 * @interlaced: the source marks the stream interlaced
 */
struct in_info {
	uint8_t colour;
	uint8_t depth;
	bool interlaced;
};

#if SILMA_DP
/* the DP kind: the USB-C DP input (ip/dp_rx/in_dp.c, DP builds) */

/**
 * in_dp_power_up() - power the USB-C block and set the AUX channel up, replies still off
 *
 * Context: main, once, in run mode.
 *
 * Return: E_OK, or the power group's E_* (the input stays off).
 */
uint8_t in_dp_power_up(void);

/**
 * in_dp_answer() - answer the source from now on (what the hot-plug line is to an HDMI source)
 *
 * After in_dp_power_up(), once the receive PHY's power group is up. Context: main, once.
 */
void in_dp_answer(void);

/**
 * in_dp_path_release() - the shared receive path back to the HDMI receiver
 *
 * The DP input takes the path when a link setting is accepted; this gives it back (the source
 * left or went silent, the cable is out, or the input service shows the HDMI input). A trained link
 * ends with it: the next in_dp_lock_step() answers IN_ST_NONE. A source that trains again, or goes
 * on with its training, takes it again.
 *
 * Context: main, after in_dp_power_up().
 */
void in_dp_path_release(void);

/**
 * in_dp_path_hold() - whether the DP input may take the shared receive path
 * @held: 1 = the path stays the HDMI receiver's (given back now); 0 = the DP input takes it with an
 *        accepted link setting (at once for one accepted while it was held)
 *
 * The input service owns the decision (svc/svc_input.c). Context: main, after in_dp_power_up().
 */
void in_dp_path_hold(uint8_t held);

/* in_dp_path_look results */
#define IN_PATH_HDMI 0u /* the HDMI receiver's, also at the last look */
#define IN_PATH_DP   1u /* the DP input's now: the HDMI measure would see the DP stream */
#define IN_PATH_BACK 2u /* the HDMI receiver's again: it was the DP input's since the last look */

/**
 * in_dp_path_look() - whose the shared receive path is, for the HDMI receiver's measure and watch
 *
 * A switch to DP and back between two looks still answers IN_PATH_BACK once (spec/dp/README.md
 * "Input select"). Context: main; before in_dp_power_up() the path is the HDMI receiver's.
 *
 * Return: IN_PATH_HDMI, IN_PATH_DP or IN_PATH_BACK.
 */
uint8_t in_dp_path_look(void);

/* in_dp_path_idle results */
#define IN_PATH_QUIET 0u /* no training write */
#define IN_PATH_IDLE  1u /* none, and the path is the DP input's without a link */
#define IN_PATH_WROTE 2u /* the source trains */

/**
 * in_dp_path_idle() - the DP source's training writes, and a receive path they left behind
 *
 * Context: main, once after each in_dp_lock_step().
 *
 * Return: IN_PATH_WROTE when the source wrote something of a training since the last call,
 *         IN_PATH_IDLE when it did not and the path is the DP input's without a trained link, else
 *         IN_PATH_QUIET.
 */
uint8_t in_dp_path_idle(void);

/**
 * in_dp_awake() - the source keeps the display in normal power (DPCD 0x600)
 *
 * A source that puts its display to sleep stops its lanes too: that link is not a lost one.
 * Context: main.
 *
 * Return: true in normal power, false after the source wrote power down.
 */
bool in_dp_awake(void);

/**
 * in_dp_lock_step() - one pass of the input: the source's link training and its stream
 *
 * Context: main, once per main loop pass after in_dp_answer().
 *
 * Return: IN_ST_* after the pass.
 */
uint8_t in_dp_lock_step(void);

/**
 * in_dp_defer() - a long job runs now: a source without a link waits for the next in_dp_lock_step()
 *
 * Context: main, after in_dp_answer().
 */
void in_dp_defer(void);

/**
 * in_dp_link_end() - the link of now does not count any more: the source is told HPD low
 *
 * Context: main, after in_dp_answer().
 */
void in_dp_link_end(void);

/**
 * in_dp_status() - how far the input got
 *
 * Context: main.
 *
 * Return: IN_ST_*.
 */
uint8_t in_dp_status(void);

/**
 * in_dp_info() - the pixel facts of the stream
 * @i: the facts; colour unknown, depth 0 and not interlaced when the result is false
 *
 * Context: main.
 *
 * Return: true at IN_ST_VIDEO (also for a refused stream: its facts as sent).
 */
bool in_dp_info(struct in_info XDATA *i);

/**
 * in_dp_error() - the input's error code
 *
 * Context: main.
 *
 * Return: E_OK (accepted stream), E_VIDEO (no trained link or no stream) or E_MEAS (the stream's
 * description refused, in_dp_policy_in() gives the facts).
 */
uint8_t in_dp_error(void);

/**
 * in_dp_meas_src() - the off-line measure's source code of the input
 *
 * Context: any.
 *
 * Return: IN_MEAS_SRC_NONE: the off-line measure does not run on a DP stream, its attributes give
 * the timing (OF-DP-1).
 */
uint8_t in_dp_meas_src(void);

/**
 * in_dp_gen() - the change count of the input's video description
 *
 * Context: main.
 *
 * Return: a count that changes (and wraps: compare for inequality only) whenever
 * in_dp_policy_in() or in_dp_info() may give another answer.
 */
uint8_t in_dp_gen(void);

/**
 * in_dp_policy_in() - the stream as the mode policy takes it, or why it is refused
 * @p: filled on E_OK: the source's timing, no pixel repetition, its interlace mark
 * @d: on E_POLICY only @d->reason and the refusal facts are written (lib/dp_msa.h
 *     dp_msa_refusal()); other results leave it
 *
 * The receiver's part of the decision: a refused description gives the policy reason with the
 * facts, a pixel format the capture path does not take gives the HDMI receiver's codes, and an
 * accepted RGB stream goes to mode_policy_decide() with the panel of the image (the caller's).
 *
 * Context: main.
 *
 * Return: E_OK, E_VIDEO (no stream), E_POLICY (description refused) or E_FMT_CS (not RGB; RGB
 * is taken at any depth).
 */
uint8_t in_dp_policy_in(struct policy_in XDATA *p, struct mode_decision XDATA *d);

/**
 * in_dp_timing() - the accepted stream's timing and capture window, what the display path takes
 * @t: the timing (totals, active sizes, sync widths, polarity, pixel clock; the measure periods
 *     computed from them)
 * @w: the active window in capture coordinates, from the source's attributes (OF-DP-11)
 *
 * Context: main.
 *
 * Return: true with @t and @w written for an accepted description; false (nothing written) for
 * none or a refused one.
 */
bool in_dp_timing(struct video_timing XDATA *t, struct video_window XDATA *w);

/**
 * in_dp_refused() - the timing a refused stream describes, for the refused card
 * @t: the timing as in_dp_timing() gives it, without measure periods
 *
 * Context: main.
 *
 * Return: true with @t written for a stream refused although its description is one consistent
 * frame (the link too slow, no timing made for it); false (nothing written) for any other.
 */
bool in_dp_refused(struct video_timing XDATA *t);

/**
 * in_dp_fmt() - what a pixel of the stream means, by its attributes (design:range, design:ycc)
 *
 * Context: main.
 *
 * Return: the conversions its picture needs, COLOUR_CSC_* (ip/colour/csc.h); 0 for full-range RGB
 * and without an accepted stream.
 */
uint8_t in_dp_fmt(void);

/**
 * in_dp_deep() - the stream has more than 8 bits a component
 *
 * Context: main.
 *
 * Return: true for an accepted stream of 10, 12 or 16 bits a component, else false.
 */
bool in_dp_deep(void);
#endif /* SILMA_DP */

#endif /* SILMA_IP_IN_H */
