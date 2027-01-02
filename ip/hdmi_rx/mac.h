/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Receiver MAC of the HDMI input (seq/rx_mac_init.tsv,
 * seq/rx_mac_verify.tsv):
 * TMDS decoding, HDMI / DVI detection, packets, the lane clock counter and the video output
 * towards the scaler. Writer of the HDMIRX_* and HDCP_RX_* registers (spec/video/owners.tsv).
 * Main context only: the interrupt handler never touches the MAC ports (0x02C9/0x02CA,
 * 0x02CD/0x02CE), so the index writes need no interrupt masking.
 */
#ifndef SILMA_IP_HDMI_RX_MAC_H
#define SILMA_IP_HDMI_RX_MAC_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */

/* hdmirx_mac_lane_count lane codes */
#define HDMIRX_LANE_RED   0u
#define HDMIRX_LANE_BLUE  1u
#define HDMIRX_LANE_GREEN 2u
#define HDMIRX_LANE_CLOCK 3u

/* hdmirx_mac_signal (interface codes) */
#define HDMIRX_SIGNAL_NONE 0u /* no HDMI flag yet and not the final call: not known */
#define HDMIRX_SIGNAL_DVI  1u
#define HDMIRX_SIGNAL_HDMI 2u

/*
 * hdmirx_mac_sync_seen bits (seq/rx_mac_verify.tsv). the bit positions of the
 * receiver's seen flags, so the read needs no remap; mac.c pins each one to its fields.h mask
 * (REG_CONST_CHECK).
 */
#define HDMIRX_SEEN_BLUE  0x80u
#define HDMIRX_SEEN_GREEN 0x40u
#define HDMIRX_SEEN_RED   0x20u
#define HDMIRX_SEEN_HSYNC 0x10u
#define HDMIRX_SEEN_VSYNC 0x08u
#define HDMIRX_SEEN_DATA  (HDMIRX_SEEN_RED | HDMIRX_SEEN_GREEN | HDMIRX_SEEN_BLUE)
#define HDMIRX_SEEN_SYNCS (HDMIRX_SEEN_HSYNC | HDMIRX_SEEN_VSYNC)

/* hdmirx_mac_avi: data bytes 1-5 (the bytes alpha keeps; layout CTA-861) */
#define HDMIRX_AVI_BYTES 5u

/* (software code): hdmirx_mac_avi_repeat without an AVI; reserved codes in CTA-861 */
#define HDMIRX_AVI_NO_BYTE 0xFFu

/* hdmirx_mac_packet_watch() result bits (seq/rx_pkt_watch.tsv) */
#define HDMIRX_PKT_AVI    0x01u /* (software code): AVI InfoFrame seen in the window */
#define HDMIRX_PKT_GCP    0x02u /* (software code): general control packet seen */
#define HDMIRX_PKT_AVMUTE 0x04u /* (software code): AV mute set by the source */
#define HDMIRX_PKT_HDMI   0x08u /* (software code): HDMI flag set (clear = DVI) */

/* hdmirx_mac_hdr results (interface codes) */
#define HDMIRX_HDR_SDR       0u /* also every reserved transfer function */
#define HDMIRX_HDR_PQ        1u
#define HDMIRX_HDR_HLG       2u
#define HDMIRX_HDR_NO_PACKET 0xFFu /* no whole DRM InfoFrame came */

/*
 * hdmirx_mac_colour_depth(): bits per component (HDMI 1.4b general control packet colour depth;
 * reported in bits, 0 = unknown)
 */
#define HDMIRX_BPC_UNKNOWN 0u
#define HDMIRX_BPC_8       8u
#define HDMIRX_BPC_10      10u
#define HDMIRX_BPC_12      12u
#define HDMIRX_BPC_16      16u

/* hdmirx_mac_ced_flags bits (interface codes; seq/rx_mac_lq.tsv) */
#define HDMIRX_CED_FLAG_CH0 0x01u /* the link-quality proxy sample */
#define HDMIRX_CED_FLAG_CH1 0x02u
#define HDMIRX_CED_FLAG_CH2 0x04u

void hdmirx_mac_init(uint8_t port);
void hdmirx_mac_input_restart(void);
uint16_t hdmirx_mac_lane_count(uint8_t lane, uint16_t rate_100khz);
void hdmirx_mac_detect_restart(void);
void hdmirx_mac_irq_ack(void);
uint8_t hdmirx_mac_signal(bool final);
bool hdmirx_mac_hdmi_flag(void) BANKED;
uint8_t hdmirx_mac_sync_seen(void);
void hdmirx_mac_field_clear(void);
bool hdmirx_mac_field_toggled(void);
bool hdmirx_mac_avi(uint8_t XDATA *pb5) BANKED;
uint8_t hdmirx_mac_avi_repeat(void);
void hdmirx_mac_avi_none(uint8_t XDATA *pb5);
uint8_t hdmirx_mac_colour_depth(void);
void hdmirx_mac_video_out(bool on);
void hdmirx_mac_porch_ycc(void);
void hdmirx_mac_de_only(uint8_t on);
void hdmirx_mac_sync_invert(bool h, bool v);
uint8_t hdmirx_mac_sync_signs(void);
uint8_t hdmirx_mac_packet_watch(void) BANKED;
uint8_t hdmirx_mac_hdr(void) BANKED;
void hdmirx_mac_ced_start(uint16_t rate_mhz);
void hdmirx_mac_ced_rearm(void);
void hdmirx_mac_ced_stop(void);
uint8_t hdmirx_mac_ced_flags(void);
void hdmirx_mac_bed_start(void);
uint8_t hdmirx_mac_bed_errors(uint8_t XDATA *lines);
bool hdmirx_mac_clock_present(void);

#endif /* SILMA_IP_HDMI_RX_MAC_H */
