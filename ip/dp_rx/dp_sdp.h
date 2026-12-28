/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Secondary data packets of the DP receiver (seq/dprx_sdp.tsv, design:hdr): the InfoFrame with
 * the transfer function of an HDR picture, in one of the receiver's packet slots. DP images with
 * the setting HDR (lib/colour_image.h). Main context, code bank 7: plain calls inside the bank.
 */
#ifndef SILMA_IP_DP_RX_DP_SDP_H
#define SILMA_IP_DP_RX_DP_SDP_H

#include "port/compiler.h"

/* dprx_sdp_hdr results (interface codes, those of hdmirx_mac_hdr) */
#define DPRX_HDR_SDR       0u /* also every reserved transfer function */
#define DPRX_HDR_PQ        1u
#define DPRX_HDR_HLG       2u
#define DPRX_HDR_NO_PACKET 0xFFu /* no such InfoFrame came */

/**
 * dprx_sdp_hdr() - the transfer function of the DRM InfoFrame since the last call
 *
 * Packet slot 0 is asked to keep that InfoFrame when it does not yet (the first call, a reset of
 * the receiver); its packet comes later. The arrival flag is cleared before the read: a packet that
 * comes during it is seen by the next call too.
 *
 * Context: main.
 * Return: DPRX_HDR_*
 */
uint8_t dprx_sdp_hdr(void) BANKED;

/**
 * dprx_sdp_forget() - the packet slot takes nothing until the next dprx_sdp_hdr() sets it up
 *
 * That call clears the received flag too: a packet of the source before is not the next one's.
 * Context: main.
 */
void dprx_sdp_forget(void) BANKED;

#endif /* SILMA_IP_DP_RX_DP_SDP_H */
