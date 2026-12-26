/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Deep colour path of the HDMI receiver (spec/seq/rx_deep.tsv, design:hdmi-deep): images with
 * HDMIRX_DEEP_IMAGE only. Main context.
 */
#ifndef SILMA_IP_HDMI_RX_MAC_DEEP_H
#define SILMA_IP_HDMI_RX_MAC_DEEP_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* hdmirx_deep_step (interface codes) */
#define HDMIRX_DEEP_BUSY 0u /* call again after HDMIRX_DEEP_STEP_MS or later */
#define HDMIRX_DEEP_OK   1u /* the pixel clock fits the stream: hdmirx_deep_on() */
#define HDMIRX_DEEP_FAIL 2u /* it did not in any of the tries */

/* least time between the steps in ms */
#define HDMIRX_DEEP_STEP_MS 2u

/**
 * hdmirx_deep_begin() - start the pixel clock of a deep colour source
 * @rate_100khz: its TMDS clock
 * @bpc: 10 or 12 bits per component
 *
 * Also the way to another depth or clock: the PLL starts anew. Context: main; BANKED.
 *
 * Return: false when the PLL cannot make the clock, nothing written.
 */
bool hdmirx_deep_begin(uint16_t rate_100khz, uint8_t bpc) BANKED;

/**
 * hdmirx_deep_step() - one step of the start, HDMIRX_DEEP_STEP_MS or more after the last one
 *
 * Context: main; BANKED. Return: HDMIRX_DEEP_*.
 */
uint8_t hdmirx_deep_step(void) BANKED;

/**
 * hdmirx_deep_on() - unpack the stream by the made clock
 *
 * After hdmirx_mac_video_out(true), which selects the 8-bit path. Context: main; BANKED.
 */
void hdmirx_deep_on(void) BANKED;

/**
 * hdmirx_deep_off() - the 8-bit path, the PLL down
 *
 * No register access when no start was made since the last call. Context: main; BANKED.
 */
void hdmirx_deep_off(void) BANKED;

#endif /* SILMA_IP_HDMI_RX_MAC_DEEP_H */
