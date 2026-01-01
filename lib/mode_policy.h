/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Line-buffer mode policy core (design:mode-policy): from the measured input timing and the
 * requested geometry (the aspect setting, design:aspect) to the display window, the display totals
 * and clock, the frame-sync distance Dt and the confidence tier, or the reason why the line buffer
 * cannot show the input. Pure integer math, no register; chip and scaler limits of
 * spec/video/policy_limits.tsv (lib/policy_limits.h), panel limits of the panel's own file
 * (hw/panels/<panel>.conf, chosen at build time: design:panel-limits). The panel geometry
 * comes from the caller (panel profile), so the core holds no panel number. Host test:
 * tests/host/test_mode_policy.c against vectors generated from the reference model.
 */
#ifndef SILMA_LIB_MODE_POLICY_H
#define SILMA_LIB_MODE_POLICY_H

#include "port/compiler.h"
#include "lib/records.h" /* bool, E_* */
#include "lib/policy_limits.h"

/*
 * images with the frame memory (SILMA_FRAMEMEM): a display rate other than the input's
 * (policy_in.store)
 */
#ifndef SILMA_FRAMEMEM
#define SILMA_FRAMEMEM 0
#endif

/**
 * struct policy_in - the measured input as the policy sees it
 * @pixel_khz: pixel clock, kHz (as transported, with pixel repetition)
 * @h_total: input H total, pixels
 * @v_total: input V total, lines (frame; interlaced: the field)
 * @h_active: active width, pixels (as transported)
 * @v_active: active height, lines (interlaced: lines per field)
 * @pixel_rep: pixel repetition factor of the AVI infoframe (1 = none)
 * @interlaced: the receiver's field check calls the input interlaced: the timing is one field
 * @bob: the image shows fields by bob (POLICY_BOB); without it an interlaced input is refused
 *       (POLICY_REASON_INTERLACE), with it each field is planned like a progressive frame but
 *       never without V scale-up (design:interlace)
 * @pic_aspect: picture aspect the source sends (POLICY_PIC_*: AVI M1:M0 field; another value =
 *              none)
 * @store: images with the frame memory: POLICY_STORE_*, what may be shown out of it
 */
struct policy_in {
	uint32_t pixel_khz;
	uint16_t h_total;
	uint16_t v_total;
	uint16_t h_active;
	uint16_t v_active;
	uint8_t pixel_rep;
	bool interlaced;
	bool bob;
	uint8_t pic_aspect;
#if SILMA_FRAMEMEM
	uint8_t store;
#endif
};

/**
 * struct policy_panel - panel geometry of the panel profile
 * @width: active width, pixels
 * @height: active height, lines
 * @dv_start: display V start, lines
 */
struct policy_panel {
	uint16_t width;
	uint16_t height;
	uint16_t dv_start;
};

/**
 * struct mode_decision - the plan the policy chose
 * @reason: POLICY_REASON_* (POLICY_REASON_NONE = a plan was found)
 * @path: POLICY_PATH_*
 * @tier: POLICY_TIER_* of the limits the plan needs
 * @win_x: window left edge on the panel, pixels
 * @win_y: window top edge on the panel, lines
 * @win_w: window width, pixels (even)
 * @win_h: window height, lines (even)
 * @cap_x: capture left edge inside the active input, pixels (centre crop)
 * @cap_y: capture top edge inside the active input, lines
 * @cap_w: capture width, input pixels (pixel repetition removed)
 * @cap_h: capture height, input lines
 * @dh: display H total, pixels
 * @dv: display V total, lines (input V total x V scale, rounded)
 * @dclk_khz: display clock, kHz
 * @lr_hz: display line rate, Hz
 * @dt_x256: frame-sync distance Dt, 1/POLICY_DT_UNIT input lines
 * @unit: POLICY_UNIT_* of @meas, @lim_lo and @lim_hi (design:refusal-facts; none with a plan)
 * @meas: the measured input value the refusal is about, in @unit. With a plan 0, but 1 in images
 *        with the frame memory for a picture that would keep its shape out of a proven memory
 * @lim_lo: lowest value the image takes, in @unit (0 = no lower limit)
 * @lim_hi: highest value the image takes, in @unit (0 = no upper limit)
 * @in_half: images with bob: 1 = the input is a field, on average half a line longer than its V
 *           total (that of the shorter field; spec/video/interlace.md B6), else 0
 * @own_rate: images with the frame memory: 0 = the display follows the input, line by line;
 *            POLICY_OWN_LINES = it follows the input's frames with longer lines, @dv of them, and
 *            the picture comes out of the memory; POLICY_OWN_BARS = the same for a window that is
 *            read faster than it is written, with as many columns as the memory is fast enough for
 *            (POLICY_OWN_PIXELS_S); else @dv, @dclk_khz and @lr_hz are a frame rate of the panel's
 *            own and the picture comes out of the memory, with at most this many columns /
 *            POLICY_OWN_COLUMNS or all of them (POLICY_OWN_ALL)
 */
struct mode_decision {
	uint8_t reason;
	uint8_t path;
	uint8_t tier;
	uint16_t win_x;
	uint16_t win_y;
	uint16_t win_w;
	uint16_t win_h;
	uint16_t cap_x;
	uint16_t cap_y;
	uint16_t cap_w;
	uint16_t cap_h;
	uint16_t dh;
	uint16_t dv;
	uint32_t dclk_khz;
	uint32_t lr_hz;
	uint16_t dt_x256;
	uint8_t unit;
	uint32_t meas;
	uint32_t lim_lo;
	uint32_t lim_hi;
#if POLICY_BOB
	uint8_t in_half;
#endif
#if SILMA_FRAMEMEM
	uint8_t own_rate;
#endif
};

#define POLICY_OWN_COLUMNS 8u    /* unit of mode_decision.own_rate */
#define POLICY_OWN_ALL     0xFFu /* every column of the input is stored */
#define POLICY_OWN_LINES   1u    /* less than any picture's columns */
#define POLICY_OWN_BARS    2u    /* the same */
/*
 * pixels a second the memory takes and gives together, counted by the line rates
 * of both sides (their blanks smooth it). A picture that needs more is stored with fewer columns
 */
#define POLICY_OWN_PIXELS_S 258000000ul

/* policy_in.store */
#define POLICY_STORE_NONE 0u /* not proven, or no memory: the line buffer alone */
#define POLICY_STORE_ON   1u /* proven, the input keeps its frame rate */
/* bits on top of POLICY_STORE_ON: the input may change its V blank (design:vrr) */
#define POLICY_STORE_VARY 4u
#define POLICY_STORE_TURN 8u /* and the picture is turned by 180 degrees */
/* proven, but no bars above and below; its V blank is chosen as with POLICY_STORE_VARY */
#define POLICY_STORE_FLAT 6u

/* mode_policy_step: the decision needs another step (no E_* code has this value) */
#define POLICY_MORE 0xFFu

void mode_policy_start(const struct policy_in XDATA *in, uint8_t aspect,
		       const struct policy_panel XDATA *pan) BANKED;
uint8_t mode_policy_step(struct mode_decision XDATA *out) BANKED;
uint8_t mode_policy_decide(const struct policy_in XDATA *in, uint8_t aspect,
			   const struct policy_panel XDATA *pan,
			   struct mode_decision XDATA *out) BANKED;

#endif /* SILMA_LIB_MODE_POLICY_H */
