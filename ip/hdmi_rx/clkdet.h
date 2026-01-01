/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * TMDS clock frequency detector of the HDMI receiver (spec/seq/rx_clkdet.tsv): counts the
 * TMDS clock against the reference clock and raises one of two INT0-class interrupts, "count stable
 * inside the window" or "count left the window". Writer of the HDMIRX_DET_* registers: clkdet.c
 * (spec/video/owners.tsv); the INT0 handler only through the two interrupt-safe macros of
 * clkdet_irq.h (L9). This header names no register: services and the host build include it.
 * Main context writes of HDMIRX_DET_CTRL and HDMIRX_DET_STABLE_IRQ run with EX0 = 0.
 */
#ifndef SILMA_IP_HDMI_RX_CLKDET_H
#define SILMA_IP_HDMI_RX_CLKDET_H

#include "port/compiler.h"
#include "lib/records.h" /* bool, false */

/* hdmirx_clkdet_watch: which change raises the interrupt (interface codes) */
#define CLKDET_WATCH_NONE     0u
#define CLKDET_WATCH_STABLE   1u
#define CLKDET_WATCH_UNSTABLE 2u

/*
 * bits of hdmirx_clkdet_irq_pending (software flags built from the two detector
 * interrupt fields in clkdet_irq.h, not a register layout)
 */
#define CLKDET_IRQ_STABLE   0x01u
#define CLKDET_IRQ_UNSTABLE 0x02u

/* bits of hdmirx_clkdet_state (clkdet_irq.h): one per control bit (HR byte layout) */
#define CLKDET_ST_STABLE      0x01u /* stable flag */
#define CLKDET_ST_UNSTABLE    0x02u /* unstable flag */
#define CLKDET_ST_STABLE_EN   0x04u /* stable interrupt enable */
#define CLKDET_ST_UNSTABLE_EN 0x08u /* unstable interrupt enable */
#define CLKDET_ST_RUN         0x10u /* detector started */
#define CLKDET_ST_DONE        0x20u /* a count is ready */

/* source = TMDS clock, widest window, interrupts off (spec/seq/rx_clkdet.tsv) */
void hdmirx_clkdet_init(void) BANKED;
/* window bounds in detector counts (spec/seq/rx_clkdet.tsv) */
void hdmirx_clkdet_window(uint16_t lo, uint16_t hi) BANKED;
/* CLKDET_WATCH_*: which change raises the interrupt; masks the interrupt while it writes */
void hdmirx_clkdet_watch(uint8_t what) BANKED;
/* newest count, 0 = none ready */
uint16_t hdmirx_clkdet_count(void) BANKED;
/* VCO count of the analog-CDR band fine tune: begin, count, end, restore */
void hdmirx_clkdet_vco_begin(void) BANKED;
uint16_t hdmirx_clkdet_vco_count(void) BANKED;
void hdmirx_clkdet_vco_end(void) BANKED;
void hdmirx_clkdet_vco_restore(void) BANKED;

#endif /* SILMA_IP_HDMI_RX_CLKDET_H */
