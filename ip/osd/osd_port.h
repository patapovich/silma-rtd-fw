/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
#ifndef SILMA_IP_OSD_OSD_PORT_H
#define SILMA_IP_OSD_OSD_PORT_H

#include "hal/reg.h"
#include "chip_fields.h"

/*
 * OSD_PORT_AT() - data port at SRAM / window-control word @addr with the bytes of @wopt selected
 *
 * An address write restarts the byte walk, data writes fill the selected bytes in order 0, 1, 2,
 * then the word address steps [spec/osd/README.md "Ports"]. @wopt is
 * built from the named field values of OSD_PORT_WOPT (no reserved bits), so the whole byte is
 * written. A macro: ip/osd/osd.c (code bank 1) and ip/osd/osd_bar.c (code bank 5 / 6 / 7) both use
 * it.
 */
#define OSD_PORT_AT(wopt, addr)                                                     \
	do {                                                                        \
		reg_wr(OSD_PORT_WOPT_REG, (uint8_t)((wopt) | OSD_PORT_WOPT_FIXED)); \
		reg_fwr_rt(OSD_PORT_ADDR_HI_ADDR_HI, HI8(addr));                    \
		reg_fwr_rt(OSD_PORT_ADDR_LO_ADDR_LO, LO8(addr));                    \
	} while (0)

#endif /* SILMA_IP_OSD_OSD_PORT_H */
