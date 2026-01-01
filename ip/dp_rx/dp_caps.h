/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The board's DPCD capability table into the DP receiver's DPCD memory (DP build only,
 * spec/dp/README.md "DPCD capabilities"). Context: main.
 */
#ifndef SILMA_IP_DP_CAPS_H
#define SILMA_IP_DP_CAPS_H

#include "port/compiler.h"

/**
 * dprx_caps_load() - write the board's capability stream into the DPCD memory
 *
 * The access port must count up by itself (dprx_aux_init()). DEBUG builds first keep what the two
 * HDCP cells held before the load (dp_hdcp).
 */
void dprx_caps_load(void) BANKED;

/**
 * dprx_lanes_offer() - the lane count of the capabilities by the lanes the port has connected
 *
 * Two with USB-C pin assignment D (two DP lanes terminated, chip_dp_lanes()), else the four of the
 * board. For every DP Configure, and after a load of the capabilities. The training answer goes
 * on taking four lanes: the source fails on the two that are not there and goes down.
 */
void dprx_lanes_offer(void) BANKED;

#define DPRX_CAPS_HDR  0x01u /* the served EDID has the HDR blocks */
#define DPRX_CAPS_VARY 0x02u /* the V blank may change (DPCD 0x007 bit 6, design:vrr) */

/**
 * dprx_caps_features() - what the capabilities say about HDR and variable refresh
 * @feat: DPRX_CAPS_* bits, the features that are on
 *
 * For ip/ddc/ddc_dp.c, plain call: same code bank. Before the load of the capabilities nothing is
 * written: the EDID copy that follows the load calls again.
 */
void dprx_caps_features(uint8_t feat);

/**
 * dprx_caps_varies() - whether the V blank of the source's stream may change
 *
 * The source says so with its link training (DPCD 0x107 bit 7); it counts only while the
 * capabilities offer it. Plain call: same code bank.
 *
 * Return: not 0 = yes.
 */
uint8_t dprx_caps_varies(void);

/**
 * dprx_caps_vsc() - whether the capabilities offer the colour format in the VSC packet
 *
 * DPCD 0x2210 bit 3 (DPRX_CAPS_HDR). Plain call: same code bank.
 *
 * Return: not 0 = yes.
 */
uint8_t dprx_caps_vsc(void);

#endif /* SILMA_IP_DP_CAPS_H */
