/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * LAB build only (design:lab-sweep, design:cdr-learning): the receiver-service side of the CDR / EQ
 * sweep commands C5 30 / 33 / 34 / 35 / 38 / 39 / 3A / 3C and the TMDS CRC-48 command C5 3D that
 * the INT1 handler checked and posted (EV_LAB, k_lab_req). LAB builds link svc/svc_hdmi_lab.c (code
 * bank 1) and svc/svc_hdmi_tcrc_lab.c (HICODE), and the receiver event ring of
 * svc/svc_hdmi_ring_lab.c (bank 5, spec/video/lab_ring.tsv); the other builds get the
 * constant stubs below, so the receiver service has no #if in its function bodies.
 */
#ifndef SILMA_SVC_SVC_HDMI_LAB_H
#define SILMA_SVC_SVC_HDMI_LAB_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */
#include "lib/video_timing.h"
#include "svc/lab_ring.h" /* LAB_RING_EV_* kinds, also named in the builds with the stubs */

#ifndef SILMA_LAB
#define SILMA_LAB 0
#endif

/* (design:lab-sweep): what the receiver service does after a LAB sweep step */
#define RX_LAB_NONE     0u /* nothing more */
#define RX_LAB_PARK     1u /* newly armed: park the picture black, pause the looks */
#define RX_LAB_RESEARCH 2u /* disarmed and restored: a whole re-search (the loss path) */

#if SILMA_LAB
uint8_t svc_hdmi_lab_cmd(bool locked) BANKED;
uint8_t svc_hdmi_lab_tick(void) BANKED;
void svc_hdmi_lab_drop(void) BANKED;
void svc_hdmi_lab_settled(void) BANKED;
bool svc_hdmi_lab_armed(void) BANKED;
bool svc_hdmi_lab_l1_due(void) BANKED;
#include "ip/lab/lab_hw.h"
/* C5 3C LQ-host on (svc/svc_hdmi_lab.c): an XDATA read, no bank call in the look */
extern uint8_t XDATA rx_lab_lq_host;
#define SVC_HDMI_LAB_LQ_HOST    (rx_lab_lq_host != 0u)
#define SVC_HDMI_LAB_RANGE_DROP lab_hw_range_drop
/* C5 3D, the TMDS CRC-48 (svc/svc_hdmi_tcrc_lab.c, HICODE: no bank call, no bank caller) */
void svc_hdmi_tcrc_init(void);
void svc_hdmi_tcrc_cmd(bool locked);
void svc_hdmi_tcrc_tick(void);
void svc_hdmi_tcrc_drop(void);
/*
 * the receiver event ring DE00-DEFF (svc/svc_hdmi_ring_lab.c, bank 5): an observer only; svc_disp
 * reports its display states there too
 */
void svc_hdmi_ring_init(void) BANKED;
void svc_hdmi_ring_ev(uint8_t kind, uint8_t arg, const struct video_timing XDATA *t) BANKED;
#else
#define svc_hdmi_lab_cmd(locked)  ((void)(locked), RX_LAB_NONE)
#define svc_hdmi_lab_tick()       RX_LAB_NONE
#define svc_hdmi_lab_drop()       ((void)0)
#define svc_hdmi_lab_settled()    ((void)0)
#define svc_hdmi_lab_armed()      false
#define svc_hdmi_lab_l1_due()     false
#define SVC_HDMI_LAB_LQ_HOST      false
#define SVC_HDMI_LAB_RANGE_DROP   0u /* no LAB, every range flag counts */
#define svc_hdmi_tcrc_cmd(locked) ((void)(locked))
#define svc_hdmi_tcrc_tick()      ((void)0)
#define svc_hdmi_tcrc_drop()      ((void)0)
#define svc_hdmi_ring_ev(k, a, t) ((void)(k), (void)(a), (void)(t))
#endif

#endif /* SILMA_SVC_SVC_HDMI_LAB_H */
