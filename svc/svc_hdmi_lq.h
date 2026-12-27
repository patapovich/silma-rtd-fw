/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Link-quality monitor of the HDMI input (design:link-watch, reference build link-quality steps;
 * beta-2): the receiver service starts it when the picture is shown, feeds it from its RXS_LOCKED
 * look and stops it on a loss. Windows are suspended simply by not being fed (RXS_GLITCH, re-syncs,
 * DS_HOLD); every start begins a new INIT span. Verbs of ip/hdmi_rx only, the class rules in
 * lib/link_quality.
 */
#ifndef SILMA_SVC_SVC_HDMI_LQ_H
#define SILMA_SVC_SVC_HDMI_LQ_H

#include "port/compiler.h"
#include "chip/chip.h"   /* CHIP_RX_LINK_QUALITY */
#include "lib/records.h" /* bool */
#include "lib/cdr_learn.h"
#include "lib/link_quality.h" /* LQ_ACT_* */

#if CHIP_RX_LINK_QUALITY
void svc_hdmi_lq_start(uint16_t rate_100khz, bool link_up);
void svc_hdmi_lq_stop(void);
uint8_t svc_hdmi_lq_feed(void);
void svc_hdmi_lq_level1(void);
void svc_hdmi_lq_level1_end(void);
void svc_hdmi_lq_hold(void);
uint8_t svc_hdmi_lq_first(void);
void svc_hdmi_lq_learn_poll(struct learn_window XDATA *w) BANKED;
void svc_hdmi_lq_learn_drop(void) BANKED;
void svc_hdmi_lq_learn_counts(struct learn_window XDATA *w) BANKED;
bool svc_hdmi_lq_retune(uint16_t XDATA *now_s) BANKED;
#else
/* a chip without the monitor: no counter is read, no window ends, so no re-set is ever asked for */
#define svc_hdmi_lq_start(rate_100khz, link_up) ((void)(rate_100khz), (void)(link_up))
#define svc_hdmi_lq_stop()                      ((void)0)
#define svc_hdmi_lq_feed()                      LQ_ACT_NONE
#define svc_hdmi_lq_level1()                    ((void)0)
#define svc_hdmi_lq_level1_end()                ((void)0)
#define svc_hdmi_lq_hold()                      ((void)0)
#endif

#endif /* SILMA_SVC_SVC_HDMI_LQ_H */
