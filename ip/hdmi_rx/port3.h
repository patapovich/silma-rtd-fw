/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The receiver of the second HDMI connector (lib/hdmi2_image.h), port D3 of the RL6432. One port is
 * received at a time. The drivers mac.c, clkdet.c and phy_rl6432.c are compiled a second time with
 * the registers of that port (mac_port3.c, clkdet_port3.c, phy_port3.c), every address a constant
 * the never-write gate can read. A verb of the first copy hands over to the second one while
 * RX_PORT3 is set, so no caller knows of the ports; in images without that connector RX_PORT3 is a
 * constant 0 and nothing is left of it. Main context only.
 */
#ifndef SILMA_IP_HDMI_RX_PORT3_H
#define SILMA_IP_HDMI_RX_PORT3_H

#include "lib/hdmi2_image.h"
#include "lib/records.h" /* bool */
#include "port/compiler.h"

#ifdef HDMIRX_PORT3_COPY
#define RX_PORT3  0
#define RX_BANKED BANKED /* the copy is in a code bank, its callers in HICODE */
#else
#define RX_BANKED
#if HDMI2_IMAGE
extern __bit hdmirx_on_port3;
#define RX_PORT3 hdmirx_on_port3
#else
#define RX_PORT3 0
#endif
#endif

/**
 * hdmirx_port_select() - which connector the verbs of the receiver work on
 * @second: 0 = the first one (port D2), 1 = the second one (port D3)
 *
 * Writes no register: the caller stops the watch of the port it leaves and sets the other one up
 * from its power groups on (svc/svc_hdmi.c rx_port()). Images with a second connector only.
 * Context: main.
 */
void hdmirx_port_select(uint8_t second);

/* the step tables of the port (seq/tables_hdmi2.tsv), software codes */
#define RX3_SEQ_PHY_INIT  0u
#define RX3_SEQ_WAY_CMU   1u
#define RX3_SEQ_WAY_ANA   2u
#define RX3_SEQ_LOCK      3u
#define RX3_SEQ_OFSCAL    4u
#define RX3_SEQ_FLD       5u
#define RX3_SEQ_FLD_ANA   6u
#define RX3_SEQ_CMU_ON    7u
#define RX3_SEQ_EQ_ON     8u
#define RX3_SEQ_ADAPT     9u
#define RX3_SEQ_ANA_OPEN  10u
#define RX3_SEQ_ANA_SERVO 11u
#define RX3_SEQ_ANA_WIDE  12u
#define RX3_SEQ_ANA_CLOSE 13u
#define RX3_SEQ_ANA_LOOP  14u
#define RX3_SEQ_DATA_ON   15u
#define RX3_SEQ_HDMI14    16u
#define RX3_SEQ_IRQ_OFF   17u
#define RX3_SEQ_PORCH     18u

/**
 * hdmirx3_seq() - play a step table of port D3
 * @n: RX3_SEQ_*
 * @params: the slots of the table; not read by a table without slots
 *
 * The tables and lib/seq.c are in HICODE, which the copies cannot reach by a plain call
 * (docs/banking.md). None of the tables waits. Context: main. Return: that of seq_run().
 */
uint8_t hdmirx3_seq(uint8_t n, const uint8_t XDATA *params) BANKED;

/* the verbs of mac.c for port D3 (mac_port3.c; ip/hdmi_rx/mac.h describes them) */
/**
 * hdmirx3_mac_init() - hdmirx_mac_init() for port D3
 * @port: as there
 */
void hdmirx3_mac_init(uint8_t port) BANKED;
/**
 * hdmirx3_mac_input_restart() - hdmirx_mac_input_restart() for port D3
 */
void hdmirx3_mac_input_restart(void) BANKED;
/**
 * hdmirx3_mac_lane_count() - hdmirx_mac_lane_count() for port D3
 * @lane: as there
 * @rate_100khz: as there
 */
uint16_t hdmirx3_mac_lane_count(uint8_t lane, uint16_t rate_100khz) BANKED;
/**
 * hdmirx3_mac_detect_restart() - hdmirx_mac_detect_restart() for port D3
 */
void hdmirx3_mac_detect_restart(void) BANKED;
/**
 * hdmirx3_mac_irq_ack() - hdmirx_mac_irq_ack() for port D3
 */
void hdmirx3_mac_irq_ack(void) BANKED;
/**
 * hdmirx3_mac_signal() - hdmirx_mac_signal() for port D3
 * @final: as there
 */
uint8_t hdmirx3_mac_signal(bool final) BANKED;
/**
 * hdmirx3_mac_hdmi_flag() - hdmirx_mac_hdmi_flag() for port D3
 */
bool hdmirx3_mac_hdmi_flag(void) BANKED;
/**
 * hdmirx3_mac_sync_seen() - hdmirx_mac_sync_seen() for port D3
 */
uint8_t hdmirx3_mac_sync_seen(void) BANKED;
/**
 * hdmirx3_mac_field_clear() - hdmirx_mac_field_clear() for port D3
 */
void hdmirx3_mac_field_clear(void) BANKED;
/**
 * hdmirx3_mac_field_toggled() - hdmirx_mac_field_toggled() for port D3
 */
bool hdmirx3_mac_field_toggled(void) BANKED;
/**
 * hdmirx3_mac_avi() - hdmirx_mac_avi() for port D3
 * @pb5: as there
 */
bool hdmirx3_mac_avi(uint8_t XDATA *pb5) BANKED;
/**
 * hdmirx3_mac_avi_repeat() - hdmirx_mac_avi_repeat() for port D3
 */
uint8_t hdmirx3_mac_avi_repeat(void) BANKED;
/**
 * hdmirx3_mac_avi_none() - hdmirx_mac_avi_none() for port D3
 * @pb5: as there
 */
void hdmirx3_mac_avi_none(uint8_t XDATA *pb5) BANKED;
/**
 * hdmirx3_mac_colour_depth() - hdmirx_mac_colour_depth() for port D3
 */
uint8_t hdmirx3_mac_colour_depth(void) BANKED;
/**
 * hdmirx3_mac_video_out() - hdmirx_mac_video_out() for port D3
 * @on: as there
 */
void hdmirx3_mac_video_out(bool on) BANKED;
/**
 * hdmirx3_mac_porch_ycc() - hdmirx_mac_porch_ycc() for port D3
 */
void hdmirx3_mac_porch_ycc(void) BANKED;
/**
 * hdmirx3_mac_de_only() - hdmirx_mac_de_only() for port D3
 * @on: as there
 */
void hdmirx3_mac_de_only(uint8_t on) BANKED;
/**
 * hdmirx3_mac_sync_invert() - hdmirx_mac_sync_invert() for port D3
 * @h: as there
 * @v: as there
 */
void hdmirx3_mac_sync_invert(bool h, bool v) BANKED;
/**
 * hdmirx3_mac_sync_signs() - hdmirx_mac_sync_signs() for port D3
 */
uint8_t hdmirx3_mac_sync_signs(void) BANKED;
/**
 * hdmirx3_mac_packet_watch() - hdmirx_mac_packet_watch() for port D3
 */
uint8_t hdmirx3_mac_packet_watch(void) BANKED;
/**
 * hdmirx3_mac_hdr() - hdmirx_mac_hdr() for port D3
 */
uint8_t hdmirx3_mac_hdr(void) BANKED;
/**
 * hdmirx3_mac_ced_start() - hdmirx_mac_ced_start() for port D3
 * @rate_mhz: as there
 */
void hdmirx3_mac_ced_start(uint16_t rate_mhz) BANKED;
/**
 * hdmirx3_mac_ced_rearm() - hdmirx_mac_ced_rearm() for port D3
 */
void hdmirx3_mac_ced_rearm(void) BANKED;
/**
 * hdmirx3_mac_ced_stop() - hdmirx_mac_ced_stop() for port D3
 */
void hdmirx3_mac_ced_stop(void) BANKED;
/**
 * hdmirx3_mac_ced_flags() - hdmirx_mac_ced_flags() for port D3
 */
uint8_t hdmirx3_mac_ced_flags(void) BANKED;
/**
 * hdmirx3_mac_bed_start() - hdmirx_mac_bed_start() for port D3
 */
void hdmirx3_mac_bed_start(void) BANKED;
/**
 * hdmirx3_mac_bed_errors() - hdmirx_mac_bed_errors() for port D3
 * @lines: as there
 */
uint8_t hdmirx3_mac_bed_errors(uint8_t XDATA *lines) BANKED;
/**
 * hdmirx3_mac_clock_present() - hdmirx_mac_clock_present() for port D3
 */
bool hdmirx3_mac_clock_present(void) BANKED;

/*
 * the same for the verbs of mac.c that are BANKED themselves: a BANKED function cannot end with a
 * BANKED call (docs/banking.md), so they go through these plain ones (port3.c, HICODE)
 */
/**
 * hdmirx3_mac_hdmi_flag_hi() - hdmirx3_mac_hdmi_flag() from BANKED code
 */
bool hdmirx3_mac_hdmi_flag_hi(void);
/**
 * hdmirx3_mac_avi_hi() - hdmirx3_mac_avi() from BANKED code
 * @pb5: as there
 */
bool hdmirx3_mac_avi_hi(uint8_t XDATA *pb5);
/**
 * hdmirx3_mac_packet_watch_hi() - hdmirx3_mac_packet_watch() from BANKED code
 */
uint8_t hdmirx3_mac_packet_watch_hi(void);
/**
 * hdmirx3_mac_hdr_hi() - hdmirx3_mac_hdr() from BANKED code
 */
uint8_t hdmirx3_mac_hdr_hi(void);

/* the verbs of phy_rl6432.c for port D3 (phy_port3.c; ip/hdmi_rx/phy.h describes them) */
/**
 * hdmirx3_phy_init() - hdmirx_phy_init() for port D3
 */
void hdmirx3_phy_init(void) BANKED;
/**
 * hdmirx3_phy_term() - hdmirx_phy_term() for port D3
 * @on: as there
 */
void hdmirx3_phy_term(bool on) BANKED;
/**
 * hdmirx3_phy_lock_begin() - hdmirx_phy_lock_begin() for port D3
 * @band: as there
 * @tmds_count: as there
 */
void hdmirx3_phy_lock_begin(uint8_t band, uint16_t tmds_count) BANKED;
/**
 * hdmirx3_phy_lock_step() - hdmirx_phy_lock_step() for port D3
 */
uint8_t hdmirx3_phy_lock_step(void) BANKED;
/**
 * hdmirx3_phy_on_analog() - hdmirx_phy_on_analog() for port D3
 */
bool hdmirx3_phy_on_analog(void) BANKED;
/**
 * hdmirx3_phy_cdr_path() - hdmirx_phy_cdr_path() for port D3
 */
uint8_t hdmirx3_phy_cdr_path(void) BANKED;

/*
 * the verbs of clkdet.c for port D3 (clkdet_port3.c; ip/hdmi_rx/clkdet.h describes them): plain
 * calls, both files are in one code bank
 */
/**
 * hdmirx3_clkdet_init() - hdmirx_clkdet_init() for port D3
 */
void hdmirx3_clkdet_init(void);
/**
 * hdmirx3_clkdet_window() - hdmirx_clkdet_window() for port D3
 * @lo: as there
 * @hi: as there
 */
void hdmirx3_clkdet_window(uint16_t lo, uint16_t hi);
/**
 * hdmirx3_clkdet_watch() - hdmirx_clkdet_watch() for port D3
 * @what: as there
 */
void hdmirx3_clkdet_watch(uint8_t what);
/**
 * hdmirx3_clkdet_count() - hdmirx_clkdet_count() for port D3
 */
uint16_t hdmirx3_clkdet_count(void);

/**
 * hdmirx3_clkdet_flags() - the flags and enables of the detector of port D3
 *
 * Context: main; for the DEBUG record.
 * Return: CLKDET_ST_* bits, as hdmirx_clkdet_state().
 */
uint8_t hdmirx3_clkdet_flags(void) BANKED;

#endif /* SILMA_IP_HDMI_RX_PORT3_H */
