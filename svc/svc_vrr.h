/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Variable refresh over HDMI (design:vrr): the V totals of the held mode the display follows from
 * frame to frame. The receiver service asks here for each pop, the display service gives the
 * window of its plan and takes the watchdog and free-run totals from it. With the settings vrr
 * and freesync Off every call leaves its data as it is. Main context only. BANKED: the calls
 * from code banks (svc_disp, svc_hdmi_glitch).
 *
 * SILMA_VRR: the images that follow an HDMI source. The images with the DP receiver have no room
 * (docs/banking.md): there every V total change of the HDMI input is a timing change, as with both
 * settings Off, and the display follows a source of the DP input: that one names its V total once
 * and says that its blank may grow (struct dprx_mode), so there are no pops to judge.
 *
 * SVC_VRR_LOST_LINE: a chip whose measure misses the first line of a frame with another V total;
 * a host test sets it for itself.
 */
#ifndef SILMA_SVC_SVC_VRR_H
#define SILMA_SVC_SVC_VRR_H

#include "chip/chip.h"
#include "lib/vary_image.h"
#include "lib/video_timing.h"
#include "port/compiler.h"

#if defined(SILMA_DP) && SILMA_DP
#define SILMA_VRR 0
#else
#define SILMA_VRR 1
#endif
#ifndef SVC_VRR_LOST_LINE
#define SVC_VRR_LOST_LINE CHIP_RX_LOST_LINE
#endif

uint8_t svc_vrr_open(void) BANKED;
uint16_t svc_vrr_plan(uint16_t cap_h, uint16_t win_h) BANKED;
#if SILMA_VRR
#if SVC_VRR_LOST_LINE
/* 1: the measure of the coming timing gave a frame its first line back (svc/svc_hdmi.c) */
extern uint8_t XDATA svc_vrr_short;
#endif
uint8_t svc_vrr_on(void) BANKED;
void svc_vrr_publish(void) BANKED;
void svc_vrr_fold(struct video_timing XDATA *pop) BANKED;
uint8_t svc_vrr_storm(void) BANKED;
uint8_t svc_vrr_settled(uint16_t v) BANKED;
#if HDMIRX_VARY_IMAGE
uint8_t svc_vrr_moved(void) BANKED;
#endif

/**
 * struct svc_vrr_win - the V totals the display follows, and the count of those outside
 * @lo: the shortest one
 * @hi: the longest one, 0: no window
 * @u.t_out: shown input: tick of the first pop outside the window
 * @u.last: refused input: V total of its last pop
 * @out: pops outside since @u.t_out
 * @steady: pops in a row that agree
 *
 * In an image with the frame memory it lies below the linker's window (kernel/mem_state_abs.s), and
 * the first pass of the main loop clears @hi and @out (svc/svc_fields.c); the others are written
 * before they are read.
 */
struct svc_vrr_win {
	uint16_t lo;
	uint16_t hi;
	union {
		uint16_t t_out;
		uint16_t last;
	} u;
	uint8_t out;
	uint8_t steady;
};

#if defined(SILMA_FRAMEMEM) && SILMA_FRAMEMEM
extern struct svc_vrr_win XDATA svc_vrr_win;
#endif
#else
#define svc_vrr_on()      0u
#define svc_vrr_publish() ((void)0)
#define svc_vrr_fold(pop) ((void)(pop))
#endif

#endif /* SILMA_SVC_SVC_VRR_H */
