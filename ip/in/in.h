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
#include "lib/input_image.h"  /* SILMA_VGA_IN */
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

/* in_dp_field results (the codes of struct svc_in_timing.field, svc/svc.h) */
#define IN_FIELD_NONE    0u
#define IN_FIELD_MAC     1u
#define IN_FIELD_CAPTURE 2u

#if POLICY_BOB
/**
 * in_dp_field() - whether the accepted stream is interlaced, and who tells its fields apart
 *
 * Images with bob only (design:interlace). Context: main.
 *
 * Return: IN_FIELD_NONE for a progressive stream; IN_FIELD_MAC when the receiver's field signal
 * goes with the picture, IN_FIELD_CAPTURE when the capture finds the field itself.
 */
uint8_t in_dp_field(void);
#endif
#endif /* SILMA_DP */

#if SILMA_VGA_IN
/* the analog kind (ip/vga/in_vga.c, spec/vga/README.md): in the emulator only so far */

/**
 * in_vga_power_up() - the sync processor on, the search for a signal begins
 *
 * The converter stays off until syncs are there. The input group's supply is the HDMI receiver's,
 * so this comes after its init. Context: main, once, in run mode.
 */
void in_vga_power_up(void);

/**
 * in_vga_power_down() - the search ends: sampling clock, converter and sync processor off
 *
 * Before the input group loses its power. in_vga_power_up() starts anew; the adjustments that are
 * kept (lib/vga_store.h) stay.
 * Context: main.
 */
void in_vga_power_down(void);

/**
 * in_vga_away() - no source sends syncs
 *
 * H sync alone is no signal either, once a search has tried it.
 * Context: main.
 *
 * Return: 1: the input may lose its power until the next look, 0: syncs are there, or edges that
 * may be some.
 */
uint8_t in_vga_away(void);

/**
 * in_vga_lock_step() - one look of the input's step machine
 *
 * Context: main, once per main loop pass after in_vga_power_up().
 *
 * Return: IN_ST_*: NONE no signal, CLOCK syncs found, LOCKED sampling with a trial clock (it waits
 * for the capture input or measures), VIDEO a mode, or a signal refused (in_vga_error()).
 */
uint8_t in_vga_lock_step(void);

/**
 * in_vga_path_hold() - whether this input may take the scaler's capture input
 * @held: 1 = no: the search stops before its first measure; 0 = yes
 *
 * One it already has stays (in_vga_path_release()). The input service decides. Context: main.
 */
void in_vga_path_hold(uint8_t held) BANKED;

/**
 * in_vga_path_release() - the scaler's capture input back to the HDMI receiver
 *
 * Context: main.
 */
void in_vga_path_release(void) BANKED;

/**
 * in_vga_path() - this input has the scaler's capture input
 *
 * Context: main.
 *
 * Return: 1 or 0.
 */
uint8_t in_vga_path(void) BANKED;

/**
 * in_vga_status() - IN_ST_* of the last in_vga_lock_step()
 *
 * Context: main.
 */
uint8_t in_vga_status(void) BANKED;

/**
 * in_vga_error() - why there is no picture
 *
 * Context: main.
 *
 * Return: E_OK with a mode, E_VIDEO without a signal, E_CLK (the sampling clock did not lock),
 * E_MEAS (no steady frame) or E_POLICY (refused: in_vga_policy_in()).
 */
uint8_t in_vga_error(void);

/**
 * in_vga_info() - RGB with 8 bits a colour
 * @info: written always
 *
 * Context: main.
 *
 * Return: E_OK, or E_VIDEO without a description.
 */
uint8_t in_vga_info(struct in_info XDATA *info);

/* in_vga_meas_src() - the input's source code of the off-line measure */
#define in_vga_meas_src() MEAS_OFFLINE_SOURCE_SOURCE_VGA_ADC

/**
 * in_vga_gen() - a counter that moves with every new description and every loss of one
 *
 * Context: main.
 */
uint8_t in_vga_gen(void);

/**
 * in_vga_policy_in() - as in_dp_policy_in() for the analog input
 * @p: filled on E_OK
 * @d: on E_POLICY only @d->reason and the refusal facts are written: syncs of another kind or no
 *     known timing (POLICY_REASON_STREAM), over the sampling clock (POLICY_REASON_LINK_BW)
 *
 * Context: main.
 *
 * Return: E_OK, E_VIDEO or E_POLICY.
 */
uint8_t in_vga_policy_in(struct policy_in XDATA *p, struct mode_decision XDATA *d);

/**
 * in_vga_timing() - the mode's timing and capture window, as in_dp_timing()
 * @t: the timing; its polarity is the source's
 * @w: the active window in capture coordinates
 *
 * Context: main.
 *
 * Return: true with both written for a mode the input takes.
 */
bool in_vga_timing(struct video_timing XDATA *t, struct video_window XDATA *w);

/**
 * in_vga_refused() - the timing of a refused signal, for the refused card
 * @t: the timing
 *
 * Context: main.
 *
 * Return: true with @t written when the timing is known (the sampling clock too slow for it).
 */
bool in_vga_refused(struct video_timing XDATA *t);

/* what can be adjusted (software codes) */
#define IN_VGA_CLOCK   0u /* clocks of a line, 0 ... 100, 50 the timing's own number */
#define IN_VGA_PHASE   1u /* sampling phase, 0 ... 63 */
#define IN_VGA_H       2u /* H place, 0 ... 100, 50 the timing's own */
#define IN_VGA_V       3u /* V place, the same */
#define IN_VGA_PICTURE 4u /* in_vga_auto(): clock, phase and place */
#define IN_VGA_COLOUR  5u /* in_vga_auto(): the levels, with a white in the picture */

/* in_vga_auto_result (software codes) */
#define IN_VGA_AUTO_NONE   0u /* not asked for since the start */
#define IN_VGA_AUTO_RUNS   1u
#define IN_VGA_AUTO_DONE   2u
#define IN_VGA_AUTO_DARK   3u /* the picture is dark: nothing changed */
#define IN_VGA_AUTO_UNSURE 4u /* it moves, or shows too little: the old values */

/**
 * in_vga_adjustable() - a picture of this input stands: the verbs below act
 *
 * Context: main.
 *
 * Return: 1 or 0.
 */
uint8_t in_vga_adjustable(void);

/**
 * in_vga_get() - an adjustment of the mode shown
 * @what: IN_VGA_CLOCK, IN_VGA_PHASE, IN_VGA_H or IN_VGA_V
 *
 * Context: main.
 *
 * Return: the value, 0 without a picture.
 */
uint8_t in_vga_get(uint8_t what);

/**
 * in_vga_put() - set an adjustment; it is kept for this mode
 * @what: as in_vga_get()
 * @v: the value
 *
 * A larger H value moves the picture to the right, a larger V value moves it up (2.2).
 * Context: main.
 *
 * Return: E_OK, E_ARG (no such value, or a clock the converter cannot make), E_BUSY (an adjustment
 * runs) or E_VIDEO (no picture).
 */
uint8_t in_vga_put(uint8_t what, uint8_t v);

/**
 * in_vga_auto() - the automatic adjustment begins
 * @what: IN_VGA_PICTURE or IN_VGA_COLOUR
 *
 * After the one that runs, if any. Context: main.
 *
 * Return: E_OK or E_VIDEO (no picture).
 */
uint8_t in_vga_auto(uint8_t what);

/**
 * in_vga_auto_result() - what became of the last in_vga_auto()
 *
 * Context: main.
 *
 * Return: IN_VGA_AUTO_*.
 */
uint8_t in_vga_auto_result(void);

/**
 * in_vga_kept() - a counter that moves when lib/vga_store.h has something to save
 *
 * Context: main.
 */
uint8_t in_vga_kept(void);

/* full-range RGB, 8 bits a colour: no conversion, no deep colour */
#define in_vga_fmt()  0u
#define in_vga_deep() false
#endif /* SILMA_VGA_IN */

#endif /* SILMA_IP_IN_H */
