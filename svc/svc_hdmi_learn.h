/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * CDR / EQ learning of the receiver service (design:cdr-learning, design:readapt-timing): the grid
 * search under EV_IN_QUIET and the RAM cache of learned cells. Code bank 1 (cold code, all
 * variants); the entry points are BANKED; their kernel-doc is in svc/svc_hdmi_learn.c.
 */
#ifndef SILMA_SVC_HDMI_LEARN_H
#define SILMA_SVC_HDMI_LEARN_H
#include "port/compiler.h"
#include "chip/chip.h" /* CHIP_RX_LINK_QUALITY */
#include "lib/records.h"

#if CHIP_RX_LINK_QUALITY
void svc_hdmi_learn_init(void) BANKED;
bool svc_hdmi_learn_begin(uint16_t src, uint8_t row, bool search) BANKED;
uint8_t svc_hdmi_learn_step(void) BANKED;
uint8_t svc_hdmi_learn_lost(void) BANKED;
uint8_t svc_hdmi_learn_hr2(uint8_t off) BANKED;
#else
/* a chip without the search: every band has its one row, no cached cell, nothing to export */
#define svc_hdmi_learn_init()                  ((void)0)
#define svc_hdmi_learn_begin(src, row, search) ((void)(src), (void)(row), (void)(search), false)
#define svc_hdmi_learn_lost()                  0u
#define svc_hdmi_learn_hr2(off)                ((void)(off), 0u)
#endif

#endif /* SILMA_SVC_HDMI_LEARN_H */
