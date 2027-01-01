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

/*
 * OSD_PORT_HOLD() - wait after a byte of a map cell on a built page: @rounds of 3 cycles and 2 more
 *
 * From byte to byte at least 135 display clocks, as the factory firmware keeps them: 39 cycles at
 * the slowest display clock a plan can have (spec/osd/README.md "Lost writes"). @h: a local
 * uint8_t.
 */
#define OSD_PORT_HOLD(h, rounds) \
	do {                     \
		(h) = (rounds);  \
		do {             \
		} while (--(h)); \
	} while (0)

/* osd_rd.shut: no window record is written / they are written, but off (osd_page_ready) */
#define OSD_SHUT_ALL   1u
#define OSD_SHUT_READY 2u

/*
 * OSD_PORT_GATE() - @wopt, or after osd_page_shut() the window-control target with no byte
 * selected: the window records that follow go nowhere. A rounded corner byte (byte 0) passes: a
 * window that is off has no corners, and the card on the screen has those of the next page
 */
#define OSD_PORT_GATE(wopt)                                                                      \
	(osd_rd.shut == OSD_SHUT_ALL &&                                                          \
			 ((wopt) & OSD_PORT_WOPT_TARGET_MASK) == OSD_PORT_WOPT_TARGET_WINCTRL && \
			 (wopt) != (OSD_PORT_WOPT_BYTESEL_B0 | OSD_PORT_WOPT_TARGET_WINCTRL) ?   \
		 OSD_PORT_WOPT_TARGET_WINCTRL :                                                  \
		 (wopt))

#endif /* SILMA_IP_OSD_OSD_PORT_H */
