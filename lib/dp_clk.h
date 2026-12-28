/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Numbers of the DP receiver's stream clock and of the timing it makes for the capture side: PLL
 * codes, tracking codes and the delay of the made V sync from the source's timing and the link
 * rate (seq/dprx_stream.tsv). Pure: the driver ip/dp_rx/dp_stream.c
 * writes them.
 */
#ifndef SILMA_LIB_DP_CLK_H
#define SILMA_LIB_DP_CLK_H

#include "port/compiler.h"
#include "lib/policy_limits.h" /* POLICY_BOB */
#include "lib/records.h"       /* bool */
#include "lib/video_timing.h"  /* struct video_timing */

/*
 * The made syncs: the receiver does not hand on the source's. Counted from
 * the made H sync the active line starts 8 pixels before the end of the horizontal blanking.
 * Counted from the made V sync, which is 3 lines wide, the active frame starts some lines before
 * the end of the vertical blanking: in other words the made V sync comes that many lines after the
 * source's blank began. Both syncs are positive.
 *
 * The lines, DP_CLK_V_LESS: the factory's 4, and 2 when the blanking is short: the
 * display needs the first captured line about 7 lines after the V sync (lib/disp_plan.h
 * disp_sync_delay()), and 2048x1536 at 30 Hz has 9 lines of blanking. The HDMI receiver's made
 * sync comes after 2 as well.
 *
 * The sync's width, DP_CLK_V_SYNC_LINES() of the made V start: the factory's 3 lines, and less with
 * 4 or 5 lines of blanking, so it ends before the active frame. Fewer than
 * DP_CLK_V_BLANK_MIN lines leave no room for a sync.
 */
#define DP_CLK_H_START_LESS  8u
#define DP_CLK_V_LESS_LONG   4u
#define DP_CLK_V_LESS_SHORT  2u
#define DP_CLK_V_BLANK_SHORT 12u /* 7 lines, the factory's 4 and one more */
#define DP_CLK_V_LESS(blank) \
	((blank) < DP_CLK_V_BLANK_SHORT ? DP_CLK_V_LESS_SHORT : DP_CLK_V_LESS_LONG)
#define DP_CLK_V_SYNC              3u
#define DP_CLK_V_BLANK_MIN         4u /* 2 lines, a sync of 1 and one more */
#define DP_CLK_V_SYNC_LINES(start) ((start) > DP_CLK_V_SYNC ? DP_CLK_V_SYNC : (start) - 1u)

/*
 * The longest line of the made timing: the factory makes no timing for a stream of 4096 pixels a
 * line or more, blanking included, and at 4400 and 5500 pixels the stream
 * clock does not lock
 */
#define DP_CLK_H_TOTAL_MAX 4095u
/*
 * The made timing of a source with variable refresh (design:vrr): the delay above would leave the
 * picture behind by as much as the blanking grew. Here the V sync comes right before the first
 * active line, whenever that line comes, and the H sync a delay after the source's line end; the
 * starts and widths are fixed numbers
 */
#define DP_CLK_VARY_H_START 18u
#define DP_CLK_VARY_H_SYNC  20u
#define DP_CLK_VARY_V_START 8u
#define DP_CLK_VARY_V_SYNC  2u
/* the made syncs need more blank pixels than these */
#define DP_CLK_H_BLANK_LESS (2u * DP_CLK_H_START_LESS)

/**
 * struct dp_clk - the numbers of one stream
 * @vs_delay: from the source's vertical blank mark to the made V sync, in half link clocks,
 *            bits 15:0
 * @vs_delay_hi: bits 23:16 of it: a slow line at HBR2 needs them
 * @vs_late: images with bob: @vs_delay of the field whose blank is a line longer (dp_clk_field())
 * @vs_late_hi: bits 23:16 of it
 * @half_line: half a line in 27 MHz clocks (12 bits)
 * @track_p: proportional code of the settled tracking
 * @offs_hi: fine offset of the clock, bits 18:16: clock x (1 + offset / 2^21)
 * @offs_mid: bits 15:8 of it
 * @offs_lo: bits 7:0 of it
 * @pll_m: the PLL's M code (M - 2)
 * @div_o: first divider, clock / 2^O
 * @div_s: second divider, clock / (2 x S), 0 = none
 * @every: the tracking looks at every (x + 1)th line
 * @slow: the pixel clock is below 50 MHz: the wide phase error limit
 */
struct dp_clk {
	uint16_t vs_delay;
	uint16_t half_line;
	uint16_t track_p;
	uint8_t offs_hi;
	uint8_t offs_mid;
	uint8_t offs_lo;
	uint8_t pll_m;
	uint8_t div_o;
	uint8_t div_s;
	uint8_t every;
	uint8_t slow;
	uint8_t vs_delay_hi;
#if POLICY_BOB
	uint8_t vs_late_hi;
	uint16_t vs_late;
#endif
};

/* a 4:2:2 stream in dp_clk_plan's depth code, the first number above the codes */
#define DP_CLK_HALF 5u

/**
 * dp_clk_plan() - the numbers of a stream
 * @t: the stream's timing: totals, active sizes, pixel clock
 * @link_bw: the DPCD 0x100 rate code of the trained link
 * @depth: the colour depth code of the attributes, MISC0 bits 7:5 (0-4 = 6, 8, 10, 12, 16 bits per
 *         component; no other code), plus DP_CLK_HALF for YCbCr 4:2:2: only the V sync's delay
 *         depends on it
 * @c: the result, filled only when the stream can be made
 *
 * Uses the shared division operands (lib/long_div.h).
 *
 * Context: main.
 *
 * Return: true, or false for a line above DP_CLK_H_TOTAL_MAX, a blanking too short for the made
 * syncs or a pixel clock outside the PLL's range (8.5 to 600 MHz).
 */
bool dp_clk_plan(const struct video_timing XDATA *t, uint8_t link_bw, uint8_t depth,
		 struct dp_clk XDATA *c);

#if POLICY_BOB
/*
 * An interlaced stream (spec/dp/README.md "Interlaced streams").
 * DP_CLK_FIELD_LESS(): the lines from the source's blank to the made V sync, which stands at the
 * end of the source's own V sync. The factory takes that place only when the source's V start is
 * more than DP_CLK_FIELD_ROOM lines past its V sync, and DP_CLK_V_LESS() with a shorter one.
 */
#define DP_CLK_FIELD_ROOM                             5u
#define DP_CLK_FIELD_LESS(total, active, start, sync) ((total) - (active) - (start) + (sync))

/**
 * dp_clk_field() - the V sync delays of an interlaced stream's two fields
 * @t: the stream's timing, one that dp_clk_plan() took: one field, the shorter one
 * @link_bw: the rate code, as for dp_clk_plan()
 * @depth: the depth code, as for dp_clk_plan()
 * @less: the lines from the source's blank to the made V sync
 * @c: dp_clk_plan()'s result; the V sync delays of it are written: @vs_late a line after @vs_delay
 *
 * The blanks of the two fields differ by a line: with the later V sync before the field behind the
 * longer one both start at the same line of the made timing. Uses the shared division operands
 * (lib/long_div.h).
 *
 * Context: main.
 */
void dp_clk_field(const struct video_timing XDATA *t, uint8_t link_bw, uint8_t depth, uint8_t less,
		  struct dp_clk XDATA *c);
#endif

/**
 * dp_clk_vary() - the H sync delay of a stream with variable refresh
 * @t: the stream's timing, one that dp_clk_plan() took
 * @depth: the depth code as for dp_clk_plan()
 *
 * From the end of the source's active line to the made H sync: the blanking and half the video
 * FIFO, at most half a line, less the made H start.
 *
 * Context: any (pure).
 *
 * Return: the delay in steps of two pixels.
 */
uint16_t dp_clk_vary(const struct video_timing XDATA *t, uint8_t depth);

/**
 * dp_clk_pump() - the PLL's charge pump code
 * @pll_m: the M code of dp_clk_plan()
 * @cal: the VCO code the PLL's calibration found (0-3)
 *
 * Context: any (pure).
 *
 * Return: the code (0-7).
 */
uint8_t dp_clk_pump(uint8_t pll_m, uint8_t cal);

#endif /* SILMA_LIB_DP_CLK_H */
