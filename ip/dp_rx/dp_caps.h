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

#endif /* SILMA_IP_DP_CAPS_H */
