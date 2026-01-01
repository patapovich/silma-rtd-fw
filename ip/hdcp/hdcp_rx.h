/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * HDCP 1.4 receiver (spec/hdcp/README.md, design:hdcp): loads the board's key block from flash into
 * the receiver's key memory and arms the block; the hardware runs the protocol. Only writer of the
 * download port P02.C1, the HDCP port P02.C3 / P02.C4, P02.AE and the flash read port FF78-FF7C.
 * The INT0 handler acknowledges the Aksv interrupt only through the macros of hdcp_irq.h (L9).
 * No key byte, KSV, An, Aksv or Ri ever leaves the registers: the status export hdcp_st holds
 * states and counts only (spec/hdcp/README.md S3, S4). This header names no register.
 */
#ifndef SILMA_IP_HDCP_HDCP_RX_H
#define SILMA_IP_HDCP_HDCP_RX_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* hdcp_st.state (export codes) */
#define HDCP_ST_OFF   0u /* not loaded yet (before the first receiver init) */
#define HDCP_ST_NOKEY 1u /* the board's KSV failed the 20-ones check: HDCP not available */
#define HDCP_ST_ARMED 2u /* keys loaded, Bcaps written, Aksv interrupt on: HDCP available */

/* hdcp_st.auth bits: the receiver's authentication status (spec/hdcp/README.md H4) */
#define HDCP_AUTH_STARTED 0x80u /* = status bit 7, the source took the Bksv */
#define HDCP_AUTH_KM      0x40u /* = status bit 6, Km and R0 computed */
#define HDCP_AUTH_DONE    0x20u /* = status bit 5, the source admitted Ri */
#define HDCP_AUTH_ENC     0x01u /* software bit, the frame counter moves (encryption) */

/*
 * The status export (all builds; DEBUG hosts read it over the debug slave by its map address).
 * Written in main only; nothing in it is derived from a key byte except the yes / no of state.
 */
struct hdcp_status {
	uint8_t state; /* HDCP_ST_* */
	uint8_t loads; /* key loads since boot (saturating) */
	uint8_t auth;  /* HDCP_AUTH_* of the last hdcp_rx_poll() */
	uint8_t fc;    /* frame counter of the last hdcp_rx_poll() (a count, no key material) */
	uint8_t late;  /* Aksv answered in main, not by the INT0 handler (saturating) */
	uint8_t quiet; /* polls since the frame counter last moved (saturating) */
};

extern struct hdcp_status XDATA hdcp_st;

/*
 * after every receiver init (it writes the HDCP enables 0): check the board's KSV, load the key
 * block, write Bcaps, enable the Aksv interrupt. True = HDCP available. Context: main, EX0 = 0
 * or the receiver's INT0 sources off.
 */
bool hdcp_rx_load(void) BANKED;
/* input lost: key ready off, so the next Aksv starts a fresh computation (spec/hdcp/README.md H9)
 */
void hdcp_rx_lost(void) BANKED;
/*
 * refresh hdcp_st.auth / fc from the status and frame counter ports; answers an Aksv the INT0
 * handler did not see (EX0 off in the storm guard). Context: main
 */
void hdcp_rx_poll(void) BANKED;
/*
 * an Aksv that came while INT0 was off (PHY lock, storm guard): answered, counted in
 * hdcp_st.late. Context: main, at every receiver event
 */
void hdcp_rx_aksv(void) BANKED;

#endif /* SILMA_IP_HDCP_HDCP_RX_H */
