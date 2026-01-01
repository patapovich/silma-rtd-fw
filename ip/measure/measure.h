/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Timing measure of the scaler input (seq/rx_measure.tsv): the off-line measure block
 * (H / V period, sync widths, polarities, digital-path totals and active size), the boundary
 * search of the auto function (active window) and the capture input front in front of them.
 * Writer of the MEAS_* and SCALER_CAP_* / SCALER_FMTCONV_* / SCALER_DBUF_* registers:
 * measure.c. The MAC sync inversion it needs (seq/rx_measure.tsv) is set by
 * hdmirx_mac_sync_invert(), which the service calls before every measure_start().
 */
#ifndef SILMA_IP_MEASURE_MEASURE_H
#define SILMA_IP_MEASURE_MEASURE_H

#include "port/compiler.h"
#include "chip_fields.h"       /* the receiver's input number of this chip */
#include "lib/policy_limits.h" /* POLICY_BOB */
#include "lib/records.h"       /* bool */
#include "lib/video_timing.h"

/*
 * measure_start() source byte: the input port in bits 3:0 (MEASURE_SRC_HDMI = the port of the HDMI
 * receiver, another number on each chip), MEASURE_SRC_FAST or'ed in when the TMDS rate is above
 * CHIP_MEAS_DIV2_100KHZ (seq/rx_measure.tsv). bits 3:0 are the off-line source field
 * (measure.c pins MEASURE_SRC_PORT to fields.h); bit 7 is a software flag, never written as such.
 */
#define MEASURE_SRC_HDMI MEAS_OFFLINE_SOURCE_SOURCE_HDMI_RX
#define MEASURE_SRC_HDMI2 \
	MEAS_OFFLINE_SOURCE_SOURCE_HDMI_D3 /* images with a second HDMI connector (HDMI2_IMAGE) */
#define MEASURE_SRC_VGA  MEAS_OFFLINE_SOURCE_SOURCE_VGA_ADC /* images with the analog input */
#define MEASURE_SRC_PORT 0x0Fu
#define MEASURE_SRC_FAST 0x80u

/*
 * measure reset time between measure_start() and the first measure_poll(), and after a bad pop of
 * measure_watch_poll (no failed measure at 24-50 Hz; the hardware minimum is
 * not measured)
 */
#define MEASURE_RESET_MS 2u

/*
 * each V sync wait takes at most two frame periods + 10 ms (service timeout;
 * enough at 24 Hz, 41.7 ms frames)
 */
#define MEASURE_VSYNC_SLACK_MS 10u

/*
 * the measure result is given up after about 106 ms (service timeout; enough
 * at 24 Hz)
 */
#define MEASURE_TIMEOUT_MS 106u

/*
 * (seq/rx_measure.tsv): two V sync waits + the result poll): the service's wait
 * for one result of measure_poll(); a V sync wait is at most two frame periods +
 * MEASURE_VSYNC_SLACK_MS, the frame period at most MEASURE_FRAME_MAX_MS (
 * 106 ms alone also had to cover both V syncs, at 30 Hz up to 67 ms + the poll period).
 */
#define MEASURE_FRAME_MAX_MS 50u /* slowest input frame: 20 Hz (below 24 Hz film) */
#define MEASURE_VSYNC_FRAMES 2u  /* frame periods per V sync wait */
#define MEASURE_VSYNC_COUNT  2u  /* V syncs per result */
#define MEASURE_WAIT_MS                                                                   \
	(MEASURE_VSYNC_COUNT *                                                            \
		 (MEASURE_VSYNC_FRAMES * MEASURE_FRAME_MAX_MS + MEASURE_VSYNC_SLACK_MS) + \
	 MEASURE_TIMEOUT_MS)

/* measure_poll results (interface codes) */
#define MEASURE_DONE  0u
#define MEASURE_BUSY  1u
#define MEASURE_ERROR 2u

/* measure_watch_poll results (interface codes) */
#define MEASURE_WATCH_NONE  0u /* no new result since the last look */
#define MEASURE_WATCH_POP   1u /* a new result, read into the caller's timing */
#define MEASURE_WATCH_ERROR 2u /* a result with an error flag set (a bad pop) */
#define MEASURE_WATCH_IDLE  3u /* no off-line measure running (measure_start() missing) */

/*
 * measure_range_flags bits (the layout of HR2 10, last over-range flags): the on-line
 * measure saw the H period, the V period or the H sync pulse leave its tolerance, or a period
 * overflowed its counter.
 */
#define MEASURE_RANGE_H        0x01u
#define MEASURE_RANGE_V        0x02u
#define MEASURE_RANGE_H_PULSE  0x04u
#define MEASURE_RANGE_OVERFLOW 0x08u

/**
 * measure_input_dp() - the capture front for the pixels of the DP receiver (DP builds)
 *
 * Both receivers reach the scaler at one input: which of them feeds it is the
 * receive path's select (ip/dp_rx/dp_rx.c). A running capture stops. Going back to HDMI needs no
 * call: measure_start() sets the front up for it. Context: main.
 */
void measure_input_dp(void) BANKED;
/**
 * measure_input_vga() - the measure and the scaler's input from the capture stage of the analog
 * input (images with it, seq/vga_cap.tsv)
 *
 * measure_start() for that source. The results come from measure_watch_poll(), MEASURE_RESET_MS
 * later. Going back to HDMI needs no call, as above. Context: main.
 */
void measure_input_vga(void) BANKED;
/**
 * measure_watch_dp() - stop the on-line measure and set it for a stream of the DP receiver, or for
 * the analog input
 * @t: its timing, h_period and v_period in the measure's units
 * @vary: not 0 = its V total may change (measure_watch_follow())
 *
 * The display watchdog, once armed, takes a V sync timeout of this measure for a lost input: a
 * shown input must have it running (measure_watch_start() for HDMI). Context: main.
 */
void measure_watch_dp(const struct video_timing XDATA *t, uint8_t vary) BANKED;
/**
 * measure_watch_dp_go() - start the on-line measure set by measure_watch_dp()
 *
 * MEASURE_RESET_MS or more after it, with the stream's syncs at the capture. Context: main.
 */
void measure_watch_dp_go(void) BANKED;
#if SILMA_DEBUG
/**
 * measure_window_dbg() - the search of the active area once, for the debug slave to read
 *
 * As measure_active_start(); the results stay in the registers. Context: main.
 */
void measure_window_dbg(void) BANKED;
#endif

void measure_start(uint8_t source);
uint8_t measure_poll(void);
void measure_read(struct video_timing XDATA *t);
void measure_active_start(void);
bool measure_active_read(struct video_window XDATA *w);
void measure_watch_start(const struct video_timing XDATA *t);
void measure_watch_follow(void);
uint8_t measure_watch_poll(struct video_timing XDATA *t) BANKED;
uint8_t measure_range_flags(void) BANKED;
void measure_field_clear(void);
/* measure_field_delay codes (interface codes, in the order the service tries them) */
#define MEASURE_LATE_OFF    0u /* both fields' V syncs as they come */
#define MEASURE_LATE_FIELD  1u /* one field's V sync comes a line later */
#define MEASURE_LATE_OTHER  2u /* the other field's */
#define MEASURE_LATE_INSIDE 4u /* or'ed in: the field signal is the capture's own detection */
#if POLICY_BOB
void measure_active_again(void) BANKED;
void measure_field_delay(uint8_t late) BANKED;
#endif
bool measure_field_toggled(void);
/* active-region counts of the display clock fine tune (seq/meas_region.tsv) */
void measure_region_start(void) BANKED;
uint8_t measure_region_read(uint32_t XDATA *count_in, uint32_t XDATA *count_disp) BANKED;

#endif /* SILMA_IP_MEASURE_MEASURE_H */
