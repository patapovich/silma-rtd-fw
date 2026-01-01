/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * What an HDMI source says about its variable refresh (seq/rx_pkt_watch.tsv steps 20-24,
 * design:vrr "What the source says"): images with HDMIRX_VARY_IMAGE only. Main context.
 */
#ifndef SILMA_IP_HDMI_RX_MAC_VARY_H
#define SILMA_IP_HDMI_RX_MAC_VARY_H

#include "port/compiler.h"

/*
 * hdmirx_vary_look byte (interface codes): these fields for the AMD VRR packet, the same
 * HDMIRX_VARY_HALF bits higher for the HDMI 2.1 packet
 */
#define HDMIRX_VARY_SEEN 0x01u /* the packet comes */
#define HDMIRX_VARY_ON   0x02u /* it says that the refresh rate varies now */
#define HDMIRX_VARY_AGE \
	0x0Cu /* looks for it left before it is forgotten, 3 = it came at the last */
#define HDMIRX_VARY_HALF 4u

/**
 * hdmirx_vary_look() - look for the packet of one kind and ask for the other
 * @was: the byte of the last look, 0 at first
 *
 * Packet slot 2 holds one packet type at a time, so the AMD VRR form of the source product
 * InfoFrame and the HDMI 2.1 extended metadata packet are looked for in turn; the other kind keeps
 * its half of the byte. The caller clears the slot's arrival flag after the look
 * (hdmirx_mac_packet_watch() does).
 *
 * Context: main; BANKED. Return: the new byte.
 */
uint8_t hdmirx_vary_look(uint8_t was) BANKED;

#endif /* SILMA_IP_HDMI_RX_MAC_VARY_H */
