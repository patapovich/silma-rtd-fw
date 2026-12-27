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
 */
#ifndef SILMA_SVC_SVC_VRR_H
#define SILMA_SVC_SVC_VRR_H

#include "lib/video_timing.h"
#include "port/compiler.h"

#if defined(SILMA_DP) && SILMA_DP
#define SILMA_VRR 0
#else
#define SILMA_VRR 1
#endif

uint8_t svc_vrr_open(void) BANKED;
uint16_t svc_vrr_plan(uint16_t cap_h, uint16_t win_h) BANKED;
#if SILMA_VRR
uint8_t svc_vrr_on(void) BANKED;
void svc_vrr_publish(void) BANKED;
void svc_vrr_fold(struct video_timing XDATA *pop) BANKED;
uint8_t svc_vrr_storm(void) BANKED;
uint8_t svc_vrr_settled(uint16_t v) BANKED;
#else
#define svc_vrr_on()      0u
#define svc_vrr_publish() ((void)0)
#define svc_vrr_fold(pop) ((void)(pop))
#endif

#endif /* SILMA_SVC_SVC_VRR_H */
