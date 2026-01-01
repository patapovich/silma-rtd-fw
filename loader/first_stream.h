/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The video stream of the first images on a trained link of 2.7 Gb/s and four lanes: used by the
 * colour look (loader/first_colour.c) and by the show look (loader/first_show.c)
 */
#ifndef SILMA_FIRST_STREAM_H
#define SILMA_FIRST_STREAM_H

#include <stdint.h>

#include "port/compiler.h"

/* the panel, as far as the stream needs it (hw/panels/097l1jy12a.conf) */
#define STREAM_H_ACTIVE 2048u
#define STREAM_H_SYNC   4u
#define STREAM_H_START  48u
#define STREAM_V_ACTIVE 1536u
#define STREAM_V_SYNC   2u

/**
 * struct first_stream - what depends on the display clock and timing
 * @h_total: display clocks of a line
 * @v_total: lines of a frame
 * @v_start: lines from the V sync to the first active one
 * @mvid: display clock / link symbol clock, in 1 / 32768
 * @tu: symbols of a transfer unit that carry data, in 1 / 8
 */
struct first_stream {
	uint16_t h_total;
	uint16_t v_total;
	uint16_t v_start;
	uint16_t mvid;
	uint16_t tu;
};

/* the caller fills it in before first_stream_set() */
extern struct first_stream XDATA first_stream;

/* the framing register of the main link as found, and Mvid as the transmitter counted it: 3 bytes
 */
extern uint8_t XDATA first_stream_seen[4];

/**
 * first_dstream_make() - first_stream for the display side as first_dplan has it
 *
 * Context: main context, the show look only (loader/first_dstream.c).
 */
void first_dstream_make(void);

/**
 * first_stream_set() - framing, M / N, MSA and transfer unit of first_stream; the link stays on the
 * idle pattern
 *
 * Context: main context, the link trained and the display timing running. Some 50 ms.
 */
void first_stream_set(void);

/**
 * first_stream_video() - the picture instead of the idle pattern, at the next display V sync
 *
 * Context: main context, after first_stream_set().
 */
void first_stream_video(void);

/**
 * first_stream_idle() - the idle pattern again, and the time the panel wants with it before the
 * display clock or its supply goes
 *
 * Context: main context, the display timing still running. Some 45 ms.
 */
void first_stream_idle(void);

#endif /* SILMA_FIRST_STREAM_H */
