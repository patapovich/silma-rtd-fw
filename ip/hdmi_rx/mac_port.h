/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The MAC port of the receiver (0x02C9 index, 0x02CA data) for the files of ip/hdmi_rx: one owner
 * of the index register, no other block includes this header (spec/audio/README.md S5). Main
 * context only, HICODE (the callers link there).
 */
#ifndef SILMA_IP_HDMI_RX_MAC_PORT_H
#define SILMA_IP_HDMI_RX_MAC_PORT_H

#include "chip_fields.h"
#include "hal/reg.h"

uint8_t hdmirx_port_rd(uint8_t index);
void hdmirx_port_wr(uint8_t index, uint8_t v);
void hdmirx_port_upd(uint8_t index, uint8_t keep, uint8_t v);

/*
 * MAC port access by register name: <R>_INDEX selects the register, the data byte keeps the
 * writable bits outside m (never a W1C flag read back as 1: <R>_NOKEEP_MASK) and gets v. A
 * register of another port or a value outside m does not compile (REG_CONST_CHECK).
 */
#define PORT_CHECK(R) REG_CONST_CHECK(R##_PORT_ADDR != HDMIRX_PORT_DATA_REG)
#define PORT_RD(R)    hdmirx_port_rd((uint8_t)(R##_INDEX + PORT_CHECK(R)))
#define PORT_WR(R, v)                                         \
	hdmirx_port_wr((uint8_t)(R##_INDEX + PORT_CHECK(R)),  \
		       (uint8_t)((uint8_t)((v) | R##_FIXED) + \
				 (uint8_t)REG_CONST_CHECK((v) & R##_NOWR_MASK)))
#define PORT_UPD(R, m, v)                                                        \
	hdmirx_port_upd((uint8_t)(R##_INDEX + PORT_CHECK(R)),                    \
			(uint8_t)(UINT8_MAX ^ (uint8_t)((m) | R##_NOKEEP_MASK)), \
			(uint8_t)((uint8_t)((v) | R##_FIXED) +                   \
				  (uint8_t)REG_CONST_CHECK((v) & (UINT8_MAX ^ (m)))))

#endif /* SILMA_IP_HDMI_RX_MAC_PORT_H */
