/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * DEBUG: the log of the frame lock of the backlight PWM (svc/svc_bl_sync_dbg.c, spec/backlight.md
 * "Frame lock"). It lies in fixed XDATA (kernel/kshared.h X_BL_SYNC, defined in kernel/xram_abs.c),
 * outside the linker area. Nothing clears it at boot: the first C5 4D sets it up; a period left
 * there by chance only sets the free-running PWM once more.
 */
#ifndef SILMA_SVC_BL_SYNC_H
#define SILMA_SVC_BL_SYNC_H

#include "kernel/kshared.h"
#include "port/compiler.h"

#define BL_SYNC_LOG_SIZE 64u /* 64 samples, 6.4 s; a power of two */

/* the log for the bench (RAM peek): not static, so the link map has its address */
struct bl_sync_log {
	uint8_t mode;    /* DBG_BL_SYNC_* */
	uint8_t frames;  /* frames from one sample to the next */
	uint8_t per;     /* PWM periods in a frame while locked */
	uint8_t n;       /* samples taken, wraps: the next one goes to ph[n & 63] */
	uint8_t missed;  /* waits without an edge */
	uint8_t coarse;  /* edges known worse than GAP_MAX */
	uint8_t gap;     /* newest sample: the two polls around the edge, counts */
	uint16_t rate;   /* refresh rate of the input in 1/100 Hz, 0 = no picture */
	uint16_t fper;   /* display frame in 1/32 ms */
	uint16_t base;   /* whole counts of the locked period at the nominal rate */
	uint16_t period; /* counts of the period set, 0 = free-running */
	int16_t est;     /* the period that fits the frames, less base, 1/256 counts */
	uint16_t ms;     /* k_now16() at the end of the newest wait */
	uint16_t count;  /* periods of the PWM then: the mean frequency from two reads */
	uint16_t ph[BL_SYNC_LOG_SIZE]; /* phases: counts from the rising edge of the light to the
					* frame edge
					*/
};

#ifdef __SDCC
STATIC_ASSERT(sizeof(struct bl_sync_log) == BL_SYNC_LEN, "kernel/kshared.h keeps the room");
#endif

extern struct bl_sync_log XDATA __at(X_BL_SYNC) svc_bl_sync_log;

#endif /* SILMA_SVC_BL_SYNC_H */
