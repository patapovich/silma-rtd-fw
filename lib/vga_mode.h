/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Which timing does an analog input send (spec/vga/README.md "Which mode is it"). The input has no
 * pixel clock and no packets: what can be measured is the line rate, the lines of a frame, the
 * polarity and the width of both syncs. The clocks of a line and the place of the picture come from
 * a table of known timings (spec/vga/modes.tsv, lib/vga_rows.h), or from the formulas CVT and GTF.
 * Pure; host test tests/host/test_vga_mode.c.
 */
#ifndef SILMA_LIB_VGA_MODE_H
#define SILMA_LIB_VGA_MODE_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* unit of an H sync width, one clock of 27 MHz (COUNT_KHZ of tools/gen_vga_modes.py) */
#define VGA_COUNT_KHZ 27000ul

/**
 * struct vga_meas - what the syncs of an analog input say
 * @hf: line rate in 100 Hz
 * @lines: lines per frame
 * @h_sync: H sync width in clocks of VGA_COUNT_KHZ
 * @v_sync: V sync width in lines
 * @polarity: VIDEO_HSYNC_POSITIVE | VIDEO_VSYNC_POSITIVE (lib/video_timing.h)
 */
struct vga_meas {
	uint16_t hf;
	uint16_t lines;
	uint16_t h_sync;
	uint8_t v_sync;
	uint8_t polarity;
};

/**
 * struct vga_mode - the timing found
 * @width: active pixels of a line
 * @height: active lines of a frame
 * @h_total: clocks of a line
 * @h_start: first active pixel behind the leading edge of H sync
 * @v_start: first active line behind the leading edge of V sync
 * @from: VGA_FROM_*
 */
struct vga_mode {
	uint16_t width;
	uint16_t height;
	uint16_t h_total;
	uint16_t h_start;
	uint16_t v_start;
	uint8_t from;
};

/* struct vga_mode.from, the result of vga_mode_find (software codes) */
#define VGA_FROM_NONE    0u /* no timing found */
#define VGA_FROM_TABLE   1u /* a row of the table */
#define VGA_FROM_FORMULA 2u /* CVT, CVT with reduced blanking or GTF */

uint8_t vga_mode_find(const struct vga_meas XDATA *m, struct vga_mode XDATA *out) BANKED;

#endif /* SILMA_LIB_VGA_MODE_H */
