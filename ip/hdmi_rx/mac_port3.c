// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The receiver MAC of the second HDMI connector: ip/hdmi_rx/mac.c with the registers of port D3
 * (ip/hdmi_rx/port3.h), every verb BANKED. Only writer of the HDMIRX_PORT3_* and HDCP_PORT3_RX_*
 * registers but for the detector's.
 */
#include "ip/hdmi_rx/port3_copy.h"

#define REG8(a) PORT3_CELL((a) + PORT3_MOVE + REG_CONST_CHECK(PORT3_OTHER(a)))

#include "board.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/mac.h"
#include "ip/hdmi_rx/port3.h"
#include "lib/seq.h"

/* how the second connector is wired */
#undef BOARD_HDMI_SWAP_BR
#undef BOARD_HDMI_SWAP_PN
#define BOARD_HDMI_SWAP_BR BOARD_HDMI2_SWAP_BR
#define BOARD_HDMI_SWAP_PN BOARD_HDMI2_SWAP_PN

/* the step tables: played in HICODE */
#undef seq_play
#define seq_play(table, ...) hdmirx3_seq(RX3_##table, (const uint8_t XDATA *)0)
#define RX3_seq_rx_hdmi14    RX3_SEQ_HDMI14
#define RX3_seq_rx_irq_off   RX3_SEQ_IRQ_OFF
#define RX3_seq_rx_porch     RX3_SEQ_PORCH

/* a BANKED verb cannot end with a call of another one (docs/banking.md) */
#define MAC_IRQ_ACK() \
	PORT_UPD(HDMIRX_P_IRQ_CTRL, HDMIRX_P_IRQ_CTRL_PENDING_MASK, HDMIRX_P_IRQ_CTRL_PENDING_CLEAR)

#define hdmirx_port_rd  hdmirx3_port_rd
#define hdmirx_port_wr  hdmirx3_port_wr
#define hdmirx_port_upd hdmirx3_port_upd

#define hdmirx_mac_init           hdmirx3_mac_init
#define hdmirx_mac_input_restart  hdmirx3_mac_input_restart
#define hdmirx_mac_lane_count     hdmirx3_mac_lane_count
#define hdmirx_mac_detect_restart hdmirx3_mac_detect_restart
#define hdmirx_mac_irq_ack        hdmirx3_mac_irq_ack
#define hdmirx_mac_signal         hdmirx3_mac_signal
#define hdmirx_mac_hdmi_flag      hdmirx3_mac_hdmi_flag
#define hdmirx_mac_sync_seen      hdmirx3_mac_sync_seen
#define hdmirx_mac_field_clear    hdmirx3_mac_field_clear
#define hdmirx_mac_field_toggled  hdmirx3_mac_field_toggled
#define hdmirx_mac_avi            hdmirx3_mac_avi
#define hdmirx_mac_avi_repeat     hdmirx3_mac_avi_repeat
#define hdmirx_mac_avi_none       hdmirx3_mac_avi_none
#define hdmirx_mac_colour_depth   hdmirx3_mac_colour_depth
#define hdmirx_mac_video_out      hdmirx3_mac_video_out
#define hdmirx_mac_porch_ycc      hdmirx3_mac_porch_ycc
#define hdmirx_mac_de_only        hdmirx3_mac_de_only
#define hdmirx_mac_sync_invert    hdmirx3_mac_sync_invert
#define hdmirx_mac_sync_signs     hdmirx3_mac_sync_signs
#define hdmirx_mac_packet_watch   hdmirx3_mac_packet_watch
#define hdmirx_mac_hdr            hdmirx3_mac_hdr
#define hdmirx_mac_ced_start      hdmirx3_mac_ced_start
#define hdmirx_mac_ced_rearm      hdmirx3_mac_ced_rearm
#define hdmirx_mac_ced_stop       hdmirx3_mac_ced_stop
#define hdmirx_mac_ced_flags      hdmirx3_mac_ced_flags
#define hdmirx_mac_bed_start      hdmirx3_mac_bed_start
#define hdmirx_mac_bed_errors     hdmirx3_mac_bed_errors
#define hdmirx_mac_clock_present  hdmirx3_mac_clock_present

/* one name for one function in the link map and in the gates */
#define mac_init_packets mac3_init_packets
#define mac_init_irq_off mac3_init_irq_off
#define mac_pkt          mac3_pkt
#define ced_on           ced3_on

#include "ip/hdmi_rx/mac.c"
