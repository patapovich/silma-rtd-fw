/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Main stream attributes of a DisplayPort source (the timing words, the stream clock ratio M / N
 * and the two MISC bytes the source sends once per frame, VESA DisplayPort 1.2 section 2.2.4):
 * Silma's check that the received values describe one possible frame that the trained link can
 * carry, and the pixel clock they imply. Pure: the DP input driver reads the values from the chip
 * and hands them in; the result is the input's timing in the receivers' common record
 * (lib/video_timing.h), for the receiver policy.
 */
#ifndef SILMA_LIB_DP_MSA_H
#define SILMA_LIB_DP_MSA_H

#include "port/compiler.h"
#include "lib/records.h"      /* bool */
#include "lib/video_timing.h" /* struct video_timing */
#include "lib/mode_policy.h"  /* struct mode_decision, POLICY_REASON_*, POLICY_UNIT_* */

/*
 * dp_msa_check results: the first check a stream failed (DP_MSA_OK = every check passed)
 */
#define DP_MSA_OK   0u /* one consistent frame the link carries */
#define DP_MSA_ZERO 1u /* a total, an active size, a sync width, M or N is 0 */
#define DP_MSA_H    2u /* start + active width above the total, or the sync wider than the start */
#define DP_MSA_V    3u /* the same, vertical */
#define DP_MSA_FMT  4u /* colour depth or component format code is reserved */
#define DP_MSA_LINK 5u /* rate code not one of DisplayPort 1.2, lane count not 1, 2 or 4 */
#define DP_MSA_BW   6u /* the stream needs more bits than the link carries */
/*
 * not a result of dp_msa_check: dp_clk_plan makes no timing for the stream
 * (lib/dp_clk.h)
 */
#define DP_MSA_MADE 7u

/* the component format bits of MISC0, 0 = RGB, and the place of its depth code (bits 7:5) */
#define DP_MSA_MISC0_FMT_M       0x06u
#define DP_MSA_MISC0_FMT_SHIFT   1u
#define DP_MSA_MISC0_YCC422      0x02u
#define DP_MSA_MISC0_YCC444      0x04u
#define DP_MSA_MISC0_DEPTH_SHIFT 5u
/* its dynamic range bit: 1 = the CEA range (RGB 16-235 at 8 bits), 0 = the full range */
#define DP_MSA_MISC0_CEA_M 0x08u
/* the matrix of a YCbCr stream: BT.709, else BT.601 */
#define DP_MSA_MISC0_BT709_M 0x10u
/* MISC1: one component a pixel only */
#define DP_MSA_MISC1_Y_ONLY 0x80u
/* bit 6 of MISC1: the colour format is in the VSC packet, MISC0 does not count */
#define DP_MSA_MISC1_VSC 0x40u
/*
 * a reserved bit of MISC1, never the source's: the receiver (ip/dp_rx/dp_stream.c) sets it
 * for a YCbCr stream with the BT.2020 matrix, which MISC0 has no code for
 */
#define DP_MSA_MISC1_BT2020 0x08u

/*
 * dp_msa_comp results: how the pixels' components are sent (MISC0 bits 2:1, MISC1 bit
 * 7); the first three equal the MISC0 code
 */
#define DP_MSA_COMP_RGB      0u /* three components, RGB */
#define DP_MSA_COMP_YCC422   1u /* YCbCr 4:2:2 */
#define DP_MSA_COMP_YCC444   2u /* YCbCr 4:4:4 */
#define DP_MSA_COMP_Y_ONLY   3u /* one component only (MISC1 bit 7) */
#define DP_MSA_COMP_RESERVED 4u /* the reserved MISC0 code */

/**
 * struct dp_msa - the stream attributes as the source sent them
 * @h_total: pixels per line
 * @h_start: pixels from the leading edge of the line's sync to the first active pixel
 * @h_active: active pixels per line
 * @h_sync: sync pulse width in pixels, without the polarity bit
 * @v_total: lines per frame, of the even field
 * @v_total_odd: the total of the odd field; changing junk on a progressive stream
 *, so no check reads it
 * @v_start: lines from the leading edge of the frame's sync to the first active line
 * @v_active: active lines per frame
 * @v_sync: sync pulse width in lines, without the polarity bit
 * @mvid: stream clock ratio numerator (24 bits)
 * @nvid: stream clock ratio denominator (24 bits)
 * @polarity: VIDEO_HSYNC_POSITIVE | VIDEO_VSYNC_POSITIVE (lib/video_timing.h)
 * @misc0: MISC0 (colour depth bits 7:5, component format bits 2:1)
 * @misc1: MISC1 (bit 7: one component only)
 */
struct dp_msa {
	uint16_t h_total;
	uint16_t h_start;
	uint16_t h_active;
	uint16_t h_sync;
	uint16_t v_total;
	uint16_t v_total_odd;
	uint16_t v_start;
	uint16_t v_active;
	uint16_t v_sync;
	uint32_t mvid;
	uint32_t nvid;
	uint8_t polarity;
	uint8_t misc0;
	uint8_t misc1;
};

/**
 * dp_msa_pixel_khz() - the pixel clock that a link rate and M / N give
 * @link_bw: the DPCD 0x100 rate code of the trained link
 * @mvid: M
 * @nvid: N (not 0)
 *
 * The stream clock is M / N times the link symbol clock (rate code x 27 MHz), rounded to the
 * nearest kHz, exact for 24-bit M and N.
 *
 * Context: any (pure).
 *
 * Return: the pixel clock in kHz.
 */
uint32_t dp_msa_pixel_khz(uint8_t link_bw, uint32_t mvid, uint32_t nvid);

/**
 * dp_msa_bpp() - bits per pixel of the MISC bytes
 * @misc0: MISC0
 * @misc1: MISC1
 *
 * Context: any (pure).
 *
 * Return: bits per pixel (colour depth x components), 0 for a reserved depth or format code.
 */
uint8_t dp_msa_bpp(uint8_t misc0, uint8_t misc1);

/**
 * dp_msa_depth() - bits per component of MISC0
 * @misc0: MISC0
 *
 * Context: any (pure).
 *
 * Return: 6, 8, 10, 12 or 16; 0 for a reserved depth code.
 */
uint8_t dp_msa_depth(uint8_t misc0);

/**
 * dp_msa_comp() - the component format of the MISC bytes
 * @misc0: MISC0
 * @misc1: MISC1
 *
 * Context: any (pure).
 *
 * Return: DP_MSA_COMP_*.
 */
uint8_t dp_msa_comp(uint8_t misc0, uint8_t misc1);

/**
 * dp_msa_check() - check the attributes and fill the input's timing record
 * @m: the attributes as received
 * @link_bw: the DPCD 0x100 rate code of the trained link
 * @lanes: the trained lane count
 * @t: the timing record, filled when the result is DP_MSA_OK or DP_MSA_BW: a frame the link cannot
 *     carry is still described (its pixel clock 0 when M / N fits no link). The measure periods
 *     are 0: the attributes carry no measure count
 *
 * The absolute check of a received mode: every size is not 0, start + active fits in the total
 * and the sync in the start on both axes, the colour format is a defined one, and the stream's
 * bits per second fit in the link's (lanes x symbol clock x 8 bits).
 *
 * Context: any (pure).
 *
 * Return: DP_MSA_OK, or the first DP_MSA_* check that failed.
 */
uint8_t dp_msa_check(const struct dp_msa XDATA *m, uint8_t link_bw, uint8_t lanes,
		     struct video_timing XDATA *t) BANKED;

/**
 * dp_msa_refusal() - the refusal facts of attributes that dp_msa_check() refused
 * @why: the DP_MSA_* result of dp_msa_check() (not DP_MSA_OK), or DP_MSA_MADE
 * @m: the attributes as received
 * @link_bw: the DPCD 0x100 rate code of the trained link
 * @lanes: the trained lane count
 * @d: the decision; only @d->reason and the refusal facts (@d->unit, meas, lim_lo, lim_hi) are
 *     written, as mode_policy_decide() does on a refusal (design:refusal-facts)
 *
 * A stream that needs more than the link carries is POLICY_REASON_LINK_BW with its pixel clock
 * from M / N (POLICY_UNIT_KHZ) and the highest pixel clock the trained link carries at the
 * stream's bits per pixel as the upper limit (no lower limit): the clock is always above the
 * limit. When M / N gives no clock (beyond any link) the unit is none. A stream without a made
 * timing (DP_MSA_MADE) is POLICY_REASON_HT_COUNTER with its line in pixels, or
 * POLICY_REASON_NO_BLANK with the active size and the largest one its total has room for; a clock
 * outside the PLL's range is POLICY_REASON_STREAM. Every other refusal is
 * POLICY_REASON_STREAM without a value: the source's own description is inconsistent, no range
 * of the image applies.
 *
 * Context: any (pure).
 *
 * Return: E_POLICY, or E_ARG for DP_MSA_OK (nothing written).
 */
uint8_t dp_msa_refusal(uint8_t why, const struct dp_msa XDATA *m, uint8_t link_bw, uint8_t lanes,
		       struct mode_decision XDATA *d);

#endif /* SILMA_LIB_DP_MSA_H */
