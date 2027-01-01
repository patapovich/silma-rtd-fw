/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Display plan at 1:1 (spec/video/disp_plan.tsv): display totals and clock from the measured input
 * timing, the DPLL divider and N.F code of a clock, the frame-sync check and the input-to-display
 * V sync delay. No register; one main-context scratch union; the chip limits are constants of
 * chip/chip.h (the chip-parameter interface; the DPLL N.F rule moves next to the DPLL block when a
 * second chip family needs another rule).
 */
#ifndef SILMA_LIB_DISP_PLAN_H
#define SILMA_LIB_DISP_PLAN_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */
#include "lib/scale.h"
#include "lib/video_timing.h"

/* (unit conversion: a unit, not a hardware value): hertz in one kilohertz */
#define HZ_PER_KHZ 1000UL

/**
 * struct disp_plan - how the display shows one input (1:1 or scaled)
 * @dh_total: display H total, pixels (chosen by the caller)
 * @dv_total: display V total in frame sync, lines (= input V total at 1:1, the policy DV scaled)
 * @fr_dv_setup: free-run DV total at set-up (@dv_total + CHIP_DISP_FR_DV_SETUP_LINES)
 * @wd_dv_total: display watchdog DV total (@fr_dv_setup + CHIP_DISP_WDOG_DV_MARGIN)
 * @fr_dv_active: free-run DV total from ACTIVE on (@wd_dv_total + CHIP_DISP_FR_DV_ACTIVE_LINES)
 * @dclk_hz: display clock that makes one display frame last one input frame
 * @width: captured width, input pixels (= panel width at 1:1)
 * @height: captured height, input lines (= panel height at 1:1)
 * @cap_h_start: capture H start, pixels from the input H sync (not the register value)
 * @cap_h_delay: H sync delay, pixels: @cap_h_start + @cap_h_delay = measured active start
 * @cap_v_start: capture V start, lines (measured active start, before the front-porch split)
 * @disp_h_start: picture window H start, pixels from the display H sync (panel start + window x)
 * @disp_v_start: picture window V start, lines from the display V sync (panel start + window y)
 * @win_w: picture window width on the panel, pixels (= @width at 1:1)
 * @win_h: picture window height on the panel, lines (= @height at 1:1)
 * @dt: frame-sync distance Dt, 1/CHIP_SYNC_DT_PER_LINE input lines (the line-buffer latency)
 * @dv_shift: display lines the whole display V layout (background and window) moves down, set by
 *            disp_sync_delay() (display V shift,
 *            seq/disp_sync_delay.tsv step 5; 0 at 1:1)
 * @dpll_p: DPLL post divider exponent (VCO = DCLK x 2^(p + 1))
 * @dpll_code: DPLL N.F register code (N.F - CHIP_DPLL_NF_BASE)
 */
struct disp_plan {
	uint16_t dh_total;
	uint16_t dv_total;
	uint16_t fr_dv_setup;
	uint16_t wd_dv_total;
	uint16_t fr_dv_active;
	uint32_t dclk_hz;
	uint16_t width;
	uint16_t height;
	uint16_t cap_h_start;
	uint16_t cap_h_delay;
	uint16_t cap_v_start;
	uint16_t disp_h_start;
	uint16_t disp_v_start;
	uint16_t win_w;
	uint16_t win_h;
	uint16_t dt;
	uint16_t dv_shift;
	uint8_t dpll_p;
	uint32_t dpll_code;
};

/**
 * struct disp_panel_geom - the panel facts a plan needs
 * @width: panel active width, pixels
 * @height: panel active height, lines
 * @h_start: display H active start, pixels from the display H sync
 * @v_start: display V active start, lines from the display V sync
 * @v_sync: display V sync width, lines (display V shift, seq/disp_sync_delay.tsv step
 * 5)
 */
struct disp_panel_geom {
	uint16_t width;
	uint16_t height;
	uint16_t h_start;
	uint16_t v_start;
	uint16_t v_sync;
};

/**
 * disp_dpll_nf() - DPLL post divider and N.F code of a display clock
 * @dclk_hz: display clock in Hz
 * @post: post divider exponent, the largest with VCO = DCLK x 2^(post + 1) <= CHIP_DPLL_VCO_MAX_HZ
 * @code: N.F register code = round(VCO x 2^CHIP_DPLL_FRAC_BITS / crystal) - CHIP_DPLL_NF_BASE
 *
 * seq/dpll_plan.tsv step 4; spec/video/disp_plan.tsv dpll_p, dpll_nf_code (reference plan
 * 102 341 007 Hz -> p 1, code 0x1A97431). Context: main only (file scratch union); BANKED: code
 * bank 1, called through the bank trampoline (docs/banking.md), never from an ISR.
 *
 * Return: E_OK; E_PLAN_DPLL when the clock is 0 or no post divider fits (@post and @code
 * unchanged).
 */
uint8_t disp_dpll_nf(uint32_t dclk_hz, uint8_t XDATA *post, uint32_t XDATA *code) BANKED;

/**
 * disp_plan_1to1() - plan of a 1:1 picture: totals, clock, capture start, DPLL code
 * @t: measured input timing (pixel_khz and h_total must be known)
 * @w: measured active window (h_start, v_start used)
 * @g: panel geometry; its active size must equal the input's
 * @dh_total: display H total chosen by the caller (spec/video/disp_plan.tsv dh), >= @g->width
 * @plan: the result
 *
 * DV total = input V total, DCLK = DH total x input pixel clock / input H total
 * (spec/video/disp_plan.tsv dv_total_fs, dclk_hz); capture H start and delay as in
 * seq/disp_capture.tsv step 3. Context: main only (file scratch union); BANKED: code
 * bank 1, called through the bank trampoline (docs/banking.md), never from an ISR.
 *
 * Return: E_OK; E_MEAS (pixel clock or H total not measured), E_PLAN_SIZE (input active size is
 * not the panel's), E_ARG (@dh_total below the panel width) or E_PLAN_DPLL (no DPLL code for the
 * clock). On an error @plan is partly written: do not use it.
 */
uint8_t disp_plan_1to1(const struct video_timing XDATA *t, const struct video_window XDATA *w,
		       const struct disp_panel_geom XDATA *g, uint16_t dh_total,
		       struct disp_plan XDATA *plan) BANKED;

struct mode_decision; /* lib/mode_policy.h */

/**
 * disp_plan_scaled() - the plan of a scaled policy decision
 * @t: measured input timing
 * @w: measured active window
 * @g: panel geometry
 * @dec: decision of mode_policy_decide() that returned E_OK (DH, DV, display clock, Dt, capture
 *       crop, window)
 * @plan: the plan (written only when every check passed, up to the DPLL fields)
 *
 * The capture is the decision's crop of the measured window, the display shows the window at its
 * place on the panel, and the frame-sync distance is the decision's Dt (the normal branch of
 * design:mode-policy; scale values as the reference's), with a height scale-up
 * the chip's own (CHIP_SYNC_DT_UP, chip_cfg.h). Context:
 * main only (file scratch union); BANKED: code bank 1, called through the bank trampoline
 * (docs/banking.md), never from an ISR.
 *
 * Return: E_OK; E_MEAS (pixel clock or H total not measured), E_ARG (crop outside the input,
 * window outside the panel, DH below the window width) or E_PLAN_DPLL (no DPLL code).
 */
uint8_t disp_plan_scaled(const struct video_timing XDATA *t, const struct video_window XDATA *w,
			 const struct disp_panel_geom XDATA *g,
			 const struct mode_decision XDATA *dec,
			 struct disp_plan XDATA *plan) BANKED;

/* the two sync delays of a bob field (design:interlace, seq/disp_sync_delay.tsv 19-21) */
#define SYNC_FIELD_1 0u /* the first field: the full delay */
#define SYNC_FIELD_2 1u /* the other field: half an input line earlier */
#define SYNC_FIELDS  2u
struct sync_bob {
	uint16_t lines;             /* whole input lines, common to both delays */
	uint16_t rest[SYNC_FIELDS]; /* input clocks after them, per field */
};

/**
 * disp_sync_bob() - split the IVS-to-DVS delay of a bob field into its two field delays
 * @lines:    whole input lines of the delay (the progressive split)
 * @rest:     the clocks after them, < @ih_total
 * @ih_total: the input H total (clocks per line)
 * @b:        out: lines common to both delays, then the clocks after them per field
 *
 * seq/disp_sync_delay.tsv steps 19-21: the second delay is half an input line
 * shorter; the line count is the second delay's, so the first delay's remainder is up to 1.5
 * lines (the scaler splits each remainder into its steps and single clocks). 16-bit only (the
 * caller splits the 32-bit delay). Context: any (pure).
 *
 * Return: E_OK; E_ARG when the delay is below half a line (no second delay; @b not written).
 */
uint8_t disp_sync_bob(uint16_t lines, uint16_t rest, uint16_t ih_total,
		      struct sync_bob XDATA *b) BANKED;

/**
 * disp_scale_bob() - the scale-up of an interlaced field (bob, design:interlace)
 * @up: the scale-up pass of disp_scale_plan(); its V initial phase gets the field offset
 *
 * spec/video/interlace.md B2: with V scale-up the V initial phase byte gets
 * CHIP_SU_FIELD_PHASE, capped at UINT8_MAX; the caller then turns the video-mode
 * compensation on. Without V scale-up nothing changes (the policy refuses such a field plan).
 * Context: any (pure).
 *
 * Return: true when @up scales V up (bob possible), false when it does not.
 */
bool disp_scale_bob(struct scale_pass XDATA *up) BANKED;

/**
 * disp_scale_plan() - both passes of a scaled picture: line buffer, factors, initial phases
 * @sz: captured input size and panel window size per axis
 * @down: the scale-down pass (input -> line buffer)
 * @up: the scale-up pass (line buffer -> window); images with the frame memory: its size[SCALE_H]
 *      says before the call how many columns may lie between the passes, 0 = as many as there are
 *
 * Per axis the line buffer holds the smaller of input and window; the scale-down scales when the
 * input is larger, the scale-up when the window is larger, else the axis bypasses the pass
 * (seq/disp_scale.tsv; values as the reference's). Fewer columns than both: the
 * scale-down makes them and the scale-up takes them to the window.
 * Context: main only (file scratch union); BANKED: code bank 1, called through the bank trampoline
 * (docs/banking.md), never from an ISR.
 *
 * Return: E_OK; E_ARG when a size is 0 or above the 32-bit factor range (@down, @up unchanged).
 */
uint8_t disp_scale_plan(const struct scale_sizes XDATA *sz, struct scale_pass XDATA *down,
			struct scale_pass XDATA *up) BANKED;

/**
 * disp_fsync_ok() - frame-sync invariant of a plan (a predicate: bool, no error code)
 * @plan: a plan of disp_plan_1to1() that returned E_OK (dh_total, dv_total, dclk_hz)
 * @t: measured input timing
 *
 * One display frame, DH total x DV total display clocks, must last one input frame within one
 * input line: |DH x DV - IH x IV x DCLK / PCLK| <= IH x DCLK / PCLK. Context: main only (file
 * scratch union); BANKED: code bank 1, called through the bank trampoline (docs/banking.md), never
 * from an ISR.
 *
 * Return: true when the invariant holds; false otherwise and when the pixel clock is unknown.
 */
bool disp_fsync_ok(const struct disp_plan XDATA *plan, const struct video_timing XDATA *t) BANKED;

/**
 * disp_sync_delay() - input V sync to display V sync delay, in input clocks
 * @plan: a plan of disp_plan_1to1() / disp_plan_scaled() that returned E_OK (so dh_total > 0);
 *        @plan->cap_v_start, the line before the picture's first, moves down when the display
 *        start would come less than CHIP_SYNC_MIN_LINES input lines before the input start (the
 *        capture V start part of the delay adjustments): by one line, by more only while there
 *        is no lead without it; a second call needs the plan's own start again.
 *        @plan->dv_shift takes the display V shift (the shift part)
 * @t: measured input timing (h_total)
 * @g: panel geometry (display H / V active start, V sync width)
 *
 * See seq/disp_sync_delay.tsv steps 4-5: IVst = IHtot x capture V start + capture H
 * start + IHtot x Dt / 1000 (Dt in 1/1000 line, the plan's); DVst = ((DHtot x display V start +
 * display H start) x IVh / DVh) x IHtot / DHtot, IVh / DVh = captured / window height (one display
 * line lasts IVh / DVh input lines in frame sync); delay = IVst - DVst. At 1:1 DVst = display V
 * start x IHtot
 * + display H start x IHtot / DH total. N30 at DH 2208: 5249 clocks (2 lines, 62 x 16, 1) = the
 * reference steady state moved by its 2 capture lines; at DH 2348: 5252.
 * The shift part: when the display V sync would end at or after the capture start (n = (delay +
 * V sync x IHtot x IVh / DVh) / IHtot + 1 >= capture V start), the display layout moves down m = (n
 * - capture V start + 1) x DVh / IVh + 1 lines and the delay shrinks by m x IHtot x IVh / DVh; it
 * never fires at 1:1. When the delay holds fewer than m lines (a low picture behind a V blank of 3
 * to 5 lines, a long panel V sync), the layout moves down only as many as it holds.
 * Context: main only (file scratch union); BANKED: code bank 1, called through the bank trampoline
 * (docs/banking.md), never from an ISR.
 *
 * Return: the delay in input clocks.
 */
uint32_t disp_sync_delay(struct disp_plan XDATA *plan, const struct video_timing XDATA *t,
			 const struct disp_panel_geom XDATA *g) BANKED;

/**
 * struct dp_link - the panel link facts a stream needs
 * @link_rate: DPCD 0x100 link rate code
 * @lanes: lane count
 * @bpc: bits per colour component
 * @tu_size_symbols: transfer unit size, symbols
 */
struct dp_link {
	uint8_t link_rate;
	uint8_t lanes;
	uint8_t bpc;
	uint8_t tu_size_symbols;
};

/**
 * struct dp_stream - eDP stream values of a plan (MSA totals, Mvid, transfer unit)
 * @h_total: MSA H total = display H total, pixels
 * @v_total: MSA V total = display V total, lines
 * @mvid: Mvid of the display clock (Nvid = DP_NVID), 24 bits
 * @tu_int: valid symbols per transfer unit, whole part
 * @tu_frac: valid symbols per transfer unit, eighths
 */
struct dp_stream {
	uint16_t h_total;
	uint16_t v_total;
	uint32_t mvid;
	uint8_t tu_int;
	uint8_t tu_frac;
};

/**
 * disp_stream() - eDP stream values that carry a plan's display timing and clock
 * @plan: the plan (dh_total, dv_total, dclk_hz)
 * @link: the trained panel link
 * @s: result
 *
 * spec/video/disp_plan.tsv mvid / tu_eighths: Mvid = round(DCLK x Nvid / link symbol clock);
 * valid symbols per TU in eighths = round(TU size x 3 x bpc x DCLK / (lanes x link symbol clock))
 * (= 8 x 32 x 3 x DCLK / (4 x 270 MHz) on this panel). DCLK in kHz (the plan rounds to kHz for
 * the DPLL too). N30: policy plan 0x3398 / 77 (9 + 5/8), reference plan 0x3084 / 73. Context: main
 * only (file scratch union); BANKED: code bank 1, called through the bank trampoline
 * (docs/banking.md), never from an ISR.
 */
void disp_stream(const struct disp_plan XDATA *plan, const struct dp_link XDATA *link,
		 struct dp_stream XDATA *s) BANKED;

#endif /* SILMA_LIB_DISP_PLAN_H */
