/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Glitch class of the HDMI input (design:glitch-return, beta-2): the receiver service asks this
 * part for the vote of each on-line measure pop and for the read-only fault triggers in RXS_LOCKED,
 * and for the N_ok count in RXS_GLITCH. The state transitions (rx_go, re-measure, loss) stay in
 * svc/svc_hdmi.c; this part only votes, counts, posts the svc_disp events of the class and writes
 * the HR2 glitch fields. No PHY, HPD, DPLL, scaler or stream write.
 */
#ifndef SILMA_SVC_SVC_HDMI_GLITCH_H
#define SILMA_SVC_SVC_HDMI_GLITCH_H

#include "port/compiler.h"
#include "lib/colour_image.h" /* SILMA_HDR_IN */
#include "lib/records.h"      /* bool */
#include "lib/vary_image.h"
#include "lib/video_timing.h"

/* svc_hdmi_glitch_look: no new pop since the last look (the code after the POP_* votes)
 */
#define RX_LOOK_NONE (POP_CHANGE + 1u)

/* svc_hdmi_glitch_step results (software codes) */
#define GLITCH_WAIT 0u /* stay in RXS_GLITCH, look again */
#define GLITCH_RESUME \
	1u /* N_ok pops on the held timing: back to RXS_LOCKED (EV_IN_RESUME posted) */
#define GLITCH_ESCALATE 2u /* GLITCH_ESCALATE_MS without that return: measure the timing again */
#define GLITCH_REVERIFY 3u /* the same after a packet trigger (f): verify the format again */

uint8_t svc_hdmi_avi_fmt(const uint8_t XDATA *avi) BANKED;
void svc_hdmi_glitch_watch(uint8_t signal) BANKED;
void svc_hdmi_glitch_shown(bool shown) BANKED;
void svc_hdmi_glitch_unmute(void) BANKED;
#if SILMA_HDR_IN
void svc_hdmi_glitch_hdr(void) BANKED;
#else
#define svc_hdmi_glitch_hdr() ((void)0)
#endif
#if HDMIRX_VARY_IMAGE
uint8_t svc_hdmi_varies(void) BANKED;
#else
#define svc_hdmi_varies() 0u
#endif
bool svc_hdmi_glitch_is_shown(void) BANKED;
uint8_t svc_hdmi_glitch_look(struct video_timing XDATA *pop, const struct video_timing XDATA *ref,
			     uint16_t count) BANKED;
bool svc_hdmi_glitch_faults(void) BANKED;
bool svc_hdmi_glitch_packets(void) BANKED;
void svc_hdmi_glitch_enter(const struct video_timing XDATA *pop) BANKED;
uint8_t svc_hdmi_glitch_step(uint8_t vote, const struct video_timing XDATA *ref,
			     uint16_t since_ms) BANKED;

#endif /* SILMA_SVC_SVC_HDMI_GLITCH_H */
