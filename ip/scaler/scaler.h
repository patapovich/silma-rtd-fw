/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Scaler display path: display timing generator, background, display watchdog and picture CRC
 * (spec/edp/display_timing.md, seq/display_freerun.tsv, seq/link_monitor.tsv
 * steps 9-13). Owner:
 * svc_disp; the only writer of these registers. Display power group up (GA_UP). Main context only.
 * Beta-1 adds the capture, scaling, sync-delay, frame-sync and watchdog verbs (INTERFACES.md
 * section 5).
 */
#ifndef SILMA_IP_SCALER_H
#define SILMA_IP_SCALER_H

#include "port/compiler.h"
#include "kernel/k.h"         /* SILMA_BL_SYNC */
#include "lib/extras_image.h" /* SILMA_EXTRAS */
#include "lib/deep_image.h"   /* SVC_DEEP_IMAGE */
#include "lib/records.h"      /* bool */
#include "lib/scale.h"

/*
 * picture CRC points: display (after the D-dither), input (right after the capture
 * window), memory (frame memory side; at 1:1 equal to the input value)
 */
#define SCALER_CRC_DISPLAY 0u
#define SCALER_CRC_INPUT   1u
#define SCALER_CRC_MEMORY  2u

/**
 * struct scaler_capture - capture window of the scaler input (VGIP), from the measured timing
 * @h_start: capture H start, pixels from the input H sync (at least CHIP_CAP_H_START_MIN)
 * @h_delay: input H sync delay, pixels (@h_start + @h_delay = measured active start)
 * @width: captured width, pixels
 * @v_start: capture V start, lines from the input V sync
 * @v_delay: input V sync delay, lines
 * @height: captured height, lines
 * @h_total: input H total, clocks (the line length scaler_sync_delay() splits by)
 */
struct scaler_capture {
	uint16_t h_start;
	uint16_t h_delay;
	uint16_t width;
	uint16_t v_start;
	uint16_t v_delay;
	uint16_t height;
	uint16_t h_total;
};

/* scaler_faults bits (software flags, not register bits) */
#define SCALER_FAULT_NONE       0u
#define SCALER_FAULT_FIFO       (1u << 0)
#define SCALER_FAULT_INPUT_SYNC (1u << 1)
#define SCALER_FAULT_RANGE      (1u << 2)

/**
 * struct scaler_window - one display window, from the display syncs
 * @h_start: H start, pixels from the display H sync
 * @width: width, pixels
 * @v_start: V start, lines from the display V sync
 * @height: height, lines
 */
struct scaler_window {
	uint16_t h_start;
	uint16_t width;
	uint16_t v_start;
	uint16_t height;
};

/**
 * struct scaler_timing - display timing of one plan (lib/disp_plan)
 * @dh_total: display H total, pixels
 * @h_sync: display H sync end, pixels
 * @v_sync: display V sync end, lines
 * @bg: background window (the panel area)
 * @act: active window (the picture; = @bg at 1:1)
 * @wd_dv_total: display watchdog DV total, lines
 * @fr_dv_total: free-run DV total, lines
 */
struct scaler_timing {
	uint16_t dh_total;
	uint8_t h_sync;
	uint8_t v_sync;
	struct scaler_window bg;
	struct scaler_window act;
	uint16_t wd_dv_total;
	uint16_t fr_dv_total;
};

/**
 * scaler_display_init() - put the display timing generator into free run, background forced
 *
 * See seq/display_freerun.tsv steps 2-32: double buffer off, display dither off,
 * display format port (panel profile), DV total select, timing generator on.
 * Context: main context, display power group up.
 */
void scaler_display_init(void) BANKED;

/**
 * scaler_capture_window() - set the capture window of the digital input and start the capture
 * @c: window from the plan (lib/disp_plan)
 *
 * See seq/disp_capture.tsv steps 4-15: H start and width, V start and height, H / V
 * sync delays; the delay high bits (P00.1E) are written whole from the module shadow, never
 * read-modify-write; capture running last.
 * Context: main context, display power group up.
 */
void scaler_capture_window(const struct scaler_capture XDATA *c) BANKED;

/**
 * scaler_scaling() - scale-down pass, scale-up pass and line buffer of one picture
 * @down: scale-down pass (input -> line buffer); its sizes are the line-buffer size
 * @up: scale-up pass (line buffer -> window)
 *
 * See seq/disp_scale.tsv, then the line-buffer part of seq/disp_bypass.tsv
 * (steps 30-52) at the line-buffer size. An axis that is not on bypasses its pass: both passes
 * off on every axis = the 1:1 picture (seq/disp_bypass.tsv steps 3-52, scale-up
 * all-ones factor, fixed coefficients). When the scale-up scales an axis, Silma's own coefficient
 * tables are loaded first (chip scaler_coef, about 256 port writes). Context: main only, at the
 * display set-up (picture black). The line buffer keeps 8 bits a component, ten with SCALER_DEEP.
 */
void scaler_scaling(const struct scale_pass XDATA *down, const struct scale_pass XDATA *up) BANKED;

#ifndef SILMA_FRAMEMEM
#define SILMA_FRAMEMEM 0
#endif
/*
 * display lines the picture stands lower with a frame rate of its own. The display side
 * fills its FIFO (13 lines of 640 pixels) right before the picture, and the write guard has to know
 * of the frame that begins before an input frame can start in between: longer
 * than the input takes for those lines
 */
#define SCALER_STORE_LATER 44u
/*
 * the same for a window lower than the panel, which may be read faster than the input
 * writes: the later it starts, the more of the frame is there. The blank of the panel's own rate
 * has 150 lines; 20 stay in front of the V sync. lib/mode_policy.c OWN_ROOM_LINES counts on it
 */
#define SCALER_STORE_LOWER 124u
#if SILMA_FRAMEMEM
/*
 * 1: pictures go through the frame memory. Only while the memory is proven: svc/svc_mem.c writes
 * it, svc/svc_disp.c takes it back to 0 for a picture that is not clean there. Main context
 */
extern uint8_t XDATA scaler_store;
/* lines the delay of the display has more there, or the path (STORE_*), 0: the line buffer */
extern uint8_t XDATA scaler_store_lead;
#define SCALER_STORE_TURN 2u /* scaler_store of a picture turned by 180 degrees */
/* scaler_store_in: the picture was in the memory before */
#define SCALER_STORE_THERE 2u
/* scaler_store_in: upright into the memory, whatever scaler_store asks for */
#define SCALER_STORE_MUST 2u
/* the same, and the sync delay is the one for the memory already: it stays as it is */
#define SCALER_STORE_PLACED 3u
/**
 * scaler_store_in() - from the line buffer into the frame memory, when scaler_store asks for it
 * @early: 1 = the display frame of a turned picture starts before the input's; SCALER_STORE_MUST,
 *         SCALER_STORE_PLACED
 *
 * The picture is set up through the line buffer, the display is in step with the input, and the
 * picture is not shown yet: a frame or two are wrong. The display frame starts later from now on.
 * Context: main; 2 ms.
 * Return: 1: it goes through the memory now, look for faults again; SCALER_STORE_THERE: it did
 * before; 0: it stays in the line buffer. Nothing was changed with the last two
 */
uint8_t scaler_store_in(uint8_t early) BANKED;
/*
 * An interlaced input in the memory (spec/board/rtd2556t_97.md "Two fields in the memory"): each
 * field has a block of its own, the display side reads one of them or both, line by line in turn
 */
#define SCALER_SHOW_FIELD 0u /* the field that comes in (bob), only after SHOW_LAST */
#define SCALER_SHOW_BOTH  1u /* the whole picture */
#define SCALER_SHOWS      2u /* the ways with a height of their own */
#define SCALER_SHOW_LAST  2u /* the field before (bob), the first step out of SHOW_BOTH */
/**
 * struct scaler_fields - what the display side of the memory needs of both ways to show fields
 * @on: 1: an interlaced picture goes through the memory
 * @ready: 1: @up is of this picture, both ways fit the memory; 0: it stays in the line buffer
 * @su_ctrl: scale-up control of the field that comes in, as scaler_field() set it
 * @up: factor (high to low) and first phase of the height, each way
 */
struct scaler_fields {
	uint8_t on;
	uint8_t ready;
	uint8_t su_ctrl;
	uint8_t up[SCALER_SHOWS][4];
};

extern struct scaler_fields XDATA scaler_fields;
/**
 * struct scaler_pic - the picture between the two scalers, as the frame memory takes it
 * @w: pixels of a line
 * @h: lines, of one field with an interlaced input
 * @words: of the memory, of the whole picture or of one line of a field
 */
struct scaler_pic {
	uint16_t w;
	uint16_t h;
	uint32_t words;
};

extern struct scaler_pic XDATA store_pic;
/**
 * scaler_fields_plan() - the scale-up of an interlaced picture, before scaler_store_in()
 * @show: SCALER_SHOW_FIELD first, then SCALER_SHOW_BOTH
 * @up: its pass; with a height that does not scale up the picture keeps the line buffer
 *
 * Context: main.
 */
void scaler_fields_plan(uint8_t show, const struct scale_pass XDATA *up) BANKED;
/**
 * scaler_fields_show() - the other way to show the fields, from the next display frame on
 * @show: SCALER_SHOW_*
 *
 * Context: main, scaler_fields.on.
 */
void scaler_fields_show(uint8_t show) BANKED;
/**
 * scaler_fields_shown() - has the display taken what scaler_fields_show() asked for?
 *
 * Context: main.
 * Return: 0: not yet
 */
uint8_t scaler_fields_shown(void) BANKED;
/**
 * scaler_fields_capture() - let the fields into the memory, or keep what it holds
 * @on: 0: nothing is written any more; the display goes on with the last two fields
 *
 * The CRC of the input runs on. Context: main, scaler_fields.on.
 */
void scaler_fields_capture(uint8_t on) BANKED;
/**
 * scaler_fields_block() - which block of the memory is being written
 *
 * Another one with every field, whatever the picture is; it stands while the capture is off.
 * Context: main, scaler_fields.on.
 * Return: 0 to 3
 */
uint8_t scaler_fields_block(void) BANKED;
/**
 * scaler_input_same() - does the CRC of the input still read as this?
 * @six: the six bytes of scaler_crc_read()
 *
 * Context: main.
 * Return: 1: all six
 */
uint8_t scaler_input_same(const uint8_t XDATA *six) BANKED;
/* display lines before the picture's first one the reading starts at */
#define SCALER_STORE_BEFORE 4u
/**
 * scaler_store_read_from() - where the display side starts to read ahead
 * @top: the picture's first line, display lines from the V sync
 *
 * Right before scaler_store_in() of a turned picture with bars: without it the reading begins at
 * the V sync itself. scaler_store_out takes it back. Context: main.
 */
void scaler_store_read_from(uint16_t top) BANKED;
/**
 * scaler_store_own() - into the frame memory with a display that does not follow the input
 * @len: lines of the stored picture x lines of it the display reads in a millisecond
 * @rate: lines the input writes in a millisecond, rounded up
 * @top: the picture's first line, display lines from the V sync
 *
 * The display runs free, black. One frame is kept; the chip leaves out an input frame whose writing
 * would cross the reading (the write guard, from @len and @rate), so the picture never tears.
 * Context: main; 2 ms.
 */
void scaler_store_own(uint32_t len, uint8_t rate, uint16_t top) BANKED;
/**
 * scaler_store_out() - back to the line buffer, with its delay
 *
 * Context: main; 1 ms.
 * Return: 1: it went through the memory before; SCALER_STORE_TURN: turned, the delay is still to be
 * set again (scaler_sync_delay()); 0: nothing was changed
 */
uint8_t scaler_store_out(void) BANKED;
/**
 * scaler_turn_stop() - a turned picture is black from now on: its lines pass as they are
 *
 * The block that turns a line waits for the pixels of the old picture's line: behind it an input
 * with shorter lines has no V sync, and no measure of it ever ends.
 * scaler_store_out() does the rest. Nothing is written for a picture that is not turned.
 * Context: main.
 */
void scaler_turn_stop(void) BANKED;
/**
 * scaler_store_flags_clear() - forget the FIFO faults of the frame memory
 *
 * Context: main.
 */
void scaler_store_flags_clear(void) BANKED;
#else
#define scaler_store_out() 0u
#define scaler_turn_stop() ((void)0)
#endif

/*
 * Images with SVC_DEEP_IMAGE: written by svc_disp before scaler_scaling(), true = the line buffer
 * keeps ten bits a component. It then holds a fifth fewer pixels; the delay of a height scale-up
 * has room for that (CHIP_SYNC_DT_UP, chip_cfg.h). Main context only.
 */
#if SVC_DEEP_IMAGE
extern bool XDATA scaler_deep;
#define SCALER_DEEP         scaler_deep
#define SCALER_DEEP_SET(on) (scaler_deep = (on))
#else
#define SCALER_DEEP         false
#define SCALER_DEEP_SET(on) ((void)(on))
#endif

#if CHIP_REGS_ANY_STATE
/**
 * scaler_stages_off() - every colour stage of the display side off
 *
 * On a chip whose stages come up in any state (CHIP_REGS_ANY_STATE). Context: main context, with
 * the first display clock of a boot, before a picture setting is written.
 */
void scaler_stages_off(void) BANKED;
#else
#define scaler_stages_off() ((void)0)
#endif

/**
 * scaler_background_colour() - set the background colour
 * @r: red, the upper 8 of 10 bits (low bits 0)
 * @g: green, the upper 8 of 10 bits
 * @b: blue, the upper 8 of 10 bits
 *
 * See seq/display_freerun.tsv steps 48-54.
 * Context: main context.
 */
void scaler_background_colour(uint8_t r, uint8_t g, uint8_t b) BANKED;

/**
 * scaler_crc_start() - stop a picture CRC and start it again (display: see
 * seq/display_freerun.tsv steps 55-56)
 * @which: SCALER_CRC_DISPLAY, SCALER_CRC_INPUT or SCALER_CRC_MEMORY
 *
 * The input and memory CRC registers (P36.00-06, P36.40-46) are same name and address
 * (spec/chip/rl6492/regs.tsv); the bench I == M read at 1:1 checks them on this chip (DEBUG
 * builds use them).
 *
 * Context: main context.
 * Return: E_OK, or E_ARG for another @which (nothing written).
 */
uint8_t scaler_crc_start(uint8_t which) BANKED;

/**
 * scaler_crc_read() - read the six bytes of a picture CRC, high byte first
 * @which: SCALER_CRC_DISPLAY, SCALER_CRC_INPUT or SCALER_CRC_MEMORY
 * @out6: six bytes of XDATA for the result
 *
 * Context: main context.
 * Return: E_OK, or E_ARG for another @which (@out6 unchanged: do not use it).
 */
uint8_t scaler_crc_read(uint8_t which, uint8_t XDATA *out6) BANKED;

/**
 * scaler_running() - tell whether the display timing generator runs
 *
 * The backlight-on check (seq/backlight_on.tsv step 2) also needs the DPLL powered:
 * svc_disp_running() adds dpll_is_on(). Context: main context.
 * Return: true when the timing generator runs.
 */
bool scaler_running(void) BANKED;

/**
 * scaler_dvs_clear() - clear the display V sync start event
 *
 * Context: main context.
 */
void scaler_dvs_clear(void) BANKED;

/**
 * scaler_dvs_seen() - tell whether a display V sync started since scaler_dvs_clear()
 *
 * Context: main context; scaler_dvs_clear() first.
 * Return: true when the event is set.
 */
bool scaler_dvs_seen(void) BANKED;

/**
 * scaler_frame_seen() - tell whether a display V sync came since the last call, and clear it
 *
 * Its own flag (seq/disp_fsync.tsv, verb scaler_frame_seen): the event of scaler_dvs_clear()
 * belongs to the panel's checks too. A flag that stays 1 after its clear does not count. Call it
 * at least once a frame to count frames; the first call only clears what came before.
 * Context: main context.
 * Return: true when a display frame began.
 */
bool scaler_frame_seen(void) BANKED;

/**
 * scaler_den_stop_wait() - busy-wait for the next end of the display active region
 * @ms: the wait ends at the latest @ms kernel ticks after the start of the main-loop pass
 *      (k_pass_tick; between @ms - 1 and @ms real ms). Called later than that, it looks once
 *
 * Clears the display enable stop event (its own flag: the display V sync event of
 * scaler_dvs_clear() stays as it is), then polls it. A true return comes within one poll of
 * the event, at the start of the vertical blank: writes made right after it reach the display
 * before its next active line (spec/osd/README.md "Fade timing"). Context: main context; the
 * caller keeps @ms inside its handler time limit (docs/design_notes.md).
 * Return: true when a new display enable stop came, false when none came in that time.
 */
bool scaler_den_stop_wait(uint8_t ms) BANKED;

/**
 * scaler_blank_enter() - the end of the input picture, for a change in the vertical blank
 * @ms: as scaler_den_stop_wait()
 *
 * The capture side runs a few lines before the display side (the line buffer), so its blank opens
 * and ends that much earlier. A stage of the capture side is written straight after this, the
 * stages of the display side after scaler_blank_show() (design:colour "Frame-synced writes").
 *
 * An interrupt that runs over the stop shows it late: the debug slave's handler can take longer
 * than the whole blank. So only a stop known to be at most 26 us old counts; a later one ends the
 * wait like no stop at all. A true return comes with INT1 (the debug slave) and the edges of the
 * backlight PWM masked: the caller writes at once, then calls scaler_blank_leave().
 * Context: main context.
 * Return: true in the blank of the input, false when no fresh stop came in that time (nothing
 * masked).
 */
bool scaler_blank_enter(uint8_t ms) BANKED;

/**
 * scaler_blank_show() - after scaler_blank_enter(): wait until the display shows the last line
 *
 * Returns 0.26 ms after the input stop at the latest. Only the few writes of the blank go between
 * this and scaler_blank_leave(). Context: main context.
 */
void scaler_blank_show(void) BANKED;

/**
 * scaler_blank_leave() - the writes after scaler_blank_enter() are done: the interrupts on again
 *
 * Also right after a search that found no stop. Context: main context.
 */
void scaler_blank_leave(void) BANKED;

#if SILMA_EXTRAS
/*
 * debug: what the searches since the boot met, read over the debug slave. Times in steps of 32
 * Timer2 counts (4.4 us), counted from before the last look that saw no stop: upper bounds
 */
struct scaler_blank_seen {
	uint8_t late;    /* stops found too late, stays at 255 */
	uint8_t taken;   /* stops taken, wraps */
	uint8_t age_max; /* the oldest stop taken */
	uint8_t end_max; /* the longest time from a stop to scaler_blank_leave() */
};
#endif

#if SILMA_BL_SYNC
#define SCALER_EDGE_NONE 0xFFFFu      /* no edge; a gap between two polls is never as long */
extern uint16_t XDATA scaler_edge_at; /* bl_pwm_now() at the edge, the middle of its gap */
/**
 * scaler_den_stop_time() - debug: scaler_den_stop_wait() with the time of the edge
 * @ms: longest wait in milliseconds, from the call
 *
 * The time goes to scaler_edge_at. Context: main context, with the backlight PWM running.
 * Return: counts between the two polls around the edge (the time is known to half of it),
 * SCALER_EDGE_NONE when no edge came in @ms.
 */
uint16_t scaler_den_stop_time(uint8_t ms) BANKED;
#endif

/**
 * scaler_sync_delay() - set the input V sync to display V sync delay
 * @input_clocks: delay in input clocks (lib/disp_plan disp_sync_delay())
 *
 * See seq/disp_sync_delay.tsv steps 3, 13-21: line skip on; the delay split into lines,
 * 16-clock steps and single clocks by the input H total of the last scaler_capture_window();
 * after scaler_field() with a bob mode the second field's delay is half an input line shorter.
 * Context: main context.
 *
 * Return: E_OK; E_ORDER before the first scaler_capture_window() (nothing written).
 */
uint8_t scaler_sync_delay(uint32_t input_clocks) BANKED;

/* scaler_field modes (interface codes) */
#define SCALER_FIELD_OFF     0u /* progressive: no compensation, one delay */
#define SCALER_FIELD_MAC     1u /* bob, field from the MAC's even / odd signal */
#define SCALER_FIELD_CAPTURE 2u /* bob, field from the capture's internal detection */
#define SCALER_FIELD_FLIP    4u /* or'ed in: the other sense (spec/video/interlace.md D5) */

/**
 * scaler_field() - bob of an interlaced field (design:interlace)
 * @field: SCALER_FIELD_*
 *
 * See seq/disp_scale.tsv steps 33-38: video-mode compensation and its sense, the field
 * signal source, the interlaced frame-sync fine tune; SCALER_FIELD_OFF clears them all and the
 * second field delay's high bits and single clocks. The
 * next scaler_sync_delay() then writes the second field's delay half an input line earlier
 * (seq/disp_sync_delay.tsv steps 19-21). Constraint: the scale-up of the plan scales V
 * (disp_scale_bob() true) for any mode but SCALER_FIELD_OFF. Context: main context, after
 * scaler_scaling().
 */
void scaler_field(uint8_t field) BANKED;

/**
 * scaler_display_timing() - write the display timing of a plan
 * @t: timing from the plan
 *
 * See seq/disp_timing.tsv steps 3-28: H / V sync, background and active windows, DH
 * total and fixed last line (both DH total - CHIP_DTG_DH_TOTAL_REG_OFS), watchdog DV total,
 * free-run DV total. Constraint: @t->dh_total comes from a disp_plan_1to1() E_OK plan (>= the panel
 * width, far above CHIP_DTG_DH_TOTAL_REG_OFS); the verb does not check it.
 * Context: main context, display power group up.
 */
void scaler_display_timing(const struct scaler_timing XDATA *t) BANKED;

/**
 * scaler_free_run_total() - set the DV total of the free-running display
 * @dv_total: lines
 *
 * See seq/disp_timing.tsv steps 27-28 and 30-31.
 * Context: main context.
 */
void scaler_free_run_total(uint16_t dv_total) BANKED;

/**
 * scaler_frame_sync() - follow the input frame or free run
 * @on: true = frame sync (background kept); false = free run at the present clock and the
 *      background forced, one write
 *
 * See seq/disp_fsync.tsv steps 21-22.
 * Context: main context.
 */
void scaler_frame_sync(bool on) BANKED;

/**
 * scaler_background() - show the background colour instead of the picture
 * @forced: true = background shown
 *
 * See seq/disp_fsync.tsv step 36 (off); on is the input-event write of svc_disp.
 * Context: main context.
 */
void scaler_background(bool forced) BANKED;

/**
 * scaler_double_buffer() - let register changes apply at the frame edge
 * @on: true = immediate double buffer on; false = both double-buffer bytes off
 *
 * On, a write of a double-buffered enable waits for the ready bit, which nothing writes in a
 * shown picture (OF-RANGE-DBUF): switch it off around such a write.
 * See seq/disp_fsync.tsv steps 8-10.
 * Context: main context.
 */
void scaler_double_buffer(bool on) BANKED;

/**
 * scaler_double_buffer_ready() - the apply request of the double buffer, which stays on
 * @ready: false before a group of double-buffered writes: they wait; true after them: the chip
 *         takes all of them between two frames, the capture side and the display side together
 * (OF-RANGE-DBUF)
 *
 * Context: main context, a shown picture (scaler_double_buffer(true) was the last call).
 */
void scaler_double_buffer_ready(bool ready) BANKED;

/**
 * scaler_watchdog_arm() - clear every latched fault, then arm the display watchdog
 *
 * See seq/disp_fsync.tsv steps 24-34: a fault then forces free run + background in
 * hardware; the on-line measure range, overflow and V sync timeout watch on. With scaler_loose
 * it only clears: the watchdog stays off.
 * Context: main context, picture shown.
 */
void scaler_watchdog_arm(void) BANKED;

/*
 * CHIP_RX_LOST_LINE chips only. 1: the shown source varies its frame rate and its frames lack their
 * first line now and then (svc/svc_vrr.c). The flags of the input syncs and of the line buffer then
 * come up at such a frame while the rest of the picture is right, so they must
 * not take it away. The loss of the clock and the off-line measure still end the picture. Main
 * context
 */
extern uint8_t XDATA scaler_loose;

/**
 * scaler_watchdog_loosen() - set scaler_loose and take an armed watchdog off at once
 *
 * A trip of just before is not lost: scaler_watchdog_tripped() still tells it by the frame sync
 * that the chip took off. CHIP_RX_LOST_LINE chips only. Context: main context.
 */
void scaler_watchdog_loosen(void) BANKED;

/**
 * scaler_watchdog_disarm() - display watchdog and input watch off
 *
 * See seq/disp_fsync.tsv steps 5, 25-27; the watchdog byte goes first, before the
 * background is forced. Context: main context.
 */
void scaler_watchdog_disarm(void) BANKED;

/**
 * scaler_faults() - latched scaler faults since the last clear
 *
 * See seq/disp_fsync.tsv step 19.
 * Return: SCALER_FAULT_NONE or SCALER_FAULT_FIFO / _INPUT_SYNC / _RANGE or-ed.
 * Context: main context.
 */
uint8_t scaler_faults(void) BANKED;

/**
 * scaler_faults_clear() - clear every latched scaler fault
 *
 * See seq/disp_fsync.tsv steps 17-18 and 29 (the on-line range flags, key P16.16);
 * leaves the watchdog disarmed.
 * Context: main context.
 */
void scaler_faults_clear(void) BANKED;

/**
 * scaler_watchdog_tripped() - the hardware forced the background
 *
 * Asks the frame sync bit that the chip takes off at a trip, not the fault flags.
 * Images with the frame memory show some pictures in a free run of their own; there a latched
 * fault counts too.
 * Return: true when the watchdog is armed and took the picture away.
 * Context: main context.
 */
bool scaler_watchdog_tripped(void) BANKED;

#endif /* SILMA_IP_SCALER_H */
