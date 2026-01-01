/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * TMDS CRC-48 of the receiver MAC (LAB builds only; spec/seq/rx_tmds_crc.tsv): start, done flag,
 * result read and stop. ip/hdmi_rx/tmds_crc_lab.c is linked in LAB images only; its one user is the
 * LAB command C5 3D of the receiver service (svc/svc_hdmi_tcrc_lab.c).
 */
#ifndef SILMA_IP_HDMI_RX_TMDS_CRC_H
#define SILMA_IP_HDMI_RX_TMDS_CRC_H

#include "port/compiler.h"

/* (spec/seq/rx_tmds_crc.tsv: six reads of the output port, MSB first): result bytes */
#define HDMIRX_TCRC_LEN 6u

void hdmirx_tcrc_start(uint8_t crcts) BANKED;
uint8_t hdmirx_tcrc_done(void) BANKED;
uint8_t hdmirx_tcrc_read(volatile uint8_t XDATA *out) BANKED;
uint8_t hdmirx_tcrc_stop(uint8_t crcts) BANKED;

#endif /* SILMA_IP_HDMI_RX_TMDS_CRC_H */
