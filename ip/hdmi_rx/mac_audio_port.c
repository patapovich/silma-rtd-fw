// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The MAC port for the audio verbs and the deep colour path (ip/hdmi_rx/mac_audio_port.h). A file
 * of its own: code bank 7 with its callers, or the common area in the images whose callers are in
 * two banks (spec/build/modules.tsv).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/mac_audio_port.h"

uint8_t rxaud_port_rd(uint8_t index)
{
	reg_wr(HDMIRX_PORT_ADDR_REG, index);
	return reg_rd(HDMIRX_PORT_DATA_REG);
}

void rxaud_port_wr(uint8_t index, uint8_t v)
{
	reg_wr(HDMIRX_PORT_ADDR_REG, index);
	reg_wr(HDMIRX_PORT_DATA_REG, v);
}

void rxaud_port_upd(uint8_t index, uint8_t keep, uint8_t v)
{
	rxaud_port_wr(index, (uint8_t)(rxaud_port_rd(index) & keep) | v);
}
