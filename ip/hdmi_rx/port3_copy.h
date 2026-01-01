/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * First include of the files that compile a driver of the receiver a second time, for port D3
 * (ip/hdmi_rx/port3.h). Page 72 has the registers of page 71 one by one (spec/chip/rl6432/regs.tsv,
 * P72.*), so an address of the MAC and of the clock detector is moved by the distance of the two
 * pages; one of another page does not compile. The PHY has another layout and takes other names
 * (phy_port3.c). Kept out of every other file: it changes REG8() of hal/reg.h.
 */
#ifndef SILMA_IP_HDMI_RX_PORT3_COPY_H
#define SILMA_IP_HDMI_RX_PORT3_COPY_H

#define HDMIRX_PORT3_COPY

#include "chip_fields.h"
#include "port/compiler.h"

#define PORT3_MOVE (HDMIRX_PORT3_INPUT_CTRL_REG - HDMIRX_INPUT_CTRL_REG)
/* nonzero: not on the page of the receiver of port D2 */
#define PORT3_OTHER(a) (HI8(a) != HI8(HDMIRX_INPUT_CTRL_REG))
#ifndef PORT3_CELL /* a host test has its own */
#define PORT3_CELL(a) (*(volatile uint8_t XDATA *)(uint16_t)(a))
#endif

#endif /* SILMA_IP_HDMI_RX_PORT3_COPY_H */
