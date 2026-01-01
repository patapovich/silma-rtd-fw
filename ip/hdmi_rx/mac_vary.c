// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * What an HDMI source says about its variable refresh (seq/rx_pkt_watch.tsv steps 20-24).
 * AMD VRR: the source product InfoFrame with AMD's OUI in place of the vendor's name. HDMI
 * 2.1: an extended metadata packet with the data set of the video timing. Code bank 7, with the
 * port functions of the audio side (ip/hdmi_rx/mac_audio_port.h).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/mac_audio_port.h"
#include "ip/hdmi_rx/mac_vary.h"

/* packet memory: header byte 1 of the slot, header byte 2, then the packet bytes PB0 .. PB27 */
#define AT_HB1    ((uint8_t)(HDMIRX_SLOT2_HB1_INDEX + PKT_CHECK(HDMIRX_SLOT2_HB1)))
#define AT_STATUS ((uint8_t)(HDMIRX_SLOT2_STATUS_INDEX + PKT_CHECK(HDMIRX_SLOT2_STATUS)))
#define AT_PB(n)  ((uint8_t)(AT_HB1 + 2u + (n))) /* PB0 is two behind header byte 1 */

#define PKT_CHECK(R) REG_CONST_CHECK(R##_PORT_ADDR != HDMIRX_PKT_DATA_REG)

/* the error flag every extended metadata packet has: it carries no checksum */
#define ERR_CHECKSUM 0x20u

/* the OUI 00-00-1A in PB1.. PB3, low byte first; the state in PB6 */
#define AMD_OUI_PB    1u
#define AMD_OUI_HI_PB 3u
#define AMD_OUI_LO    0x1Au
#define AMD_STATE_PB  6u
#define AMD_STATE_ACT 0x04u

/*
 * header byte 1 bit 7 = the first packet of its data set; PB2 the organisation, PB3
 * and PB4 the data set, high byte first; PB7 the first byte of the set
 */
#define EMP_HB1_FIRST 0x80u
#define EMP_ORG_PB    2u
#define EMP_ORG_HDMI  1u
#define EMP_SET_PB    3u
#define EMP_SET_VTEM  1u
#define EMP_DATA_PB   7u
#define EMP_VRR_EN    0x01u

static uint8_t pkt_rd(uint8_t at)
{
	reg_wr(HDMIRX_PKT_ADDR_REG, at);
	return reg_rd(HDMIRX_PKT_DATA_REG);
}

/* 0 = no AMD VRR packet in the slot, else HDMIRX_VARY_SEEN with or without _ON */
static uint8_t look_amd(void)
{
	if ((pkt_rd(AT_STATUS) & HDMIRX_SLOT2_STATUS_ERRORS_MASK) != 0u ||
	    pkt_rd(AT_PB(AMD_OUI_PB)) != AMD_OUI_LO || pkt_rd(AT_PB(AMD_OUI_PB + 1u)) != 0u ||
	    pkt_rd(AT_PB(AMD_OUI_HI_PB)) != 0u)
		return 0u;
	if ((pkt_rd(AT_PB(AMD_STATE_PB)) & AMD_STATE_ACT) != 0u)
		return HDMIRX_VARY_SEEN | HDMIRX_VARY_ON;
	return HDMIRX_VARY_SEEN;
}

/* the same for the HDMI 2.1 packet */
static uint8_t look_emp(void)
{
	if ((pkt_rd(AT_STATUS) & HDMIRX_SLOT2_STATUS_ERRORS_MASK & (uint8_t)~ERR_CHECKSUM) != 0u ||
	    (pkt_rd(AT_HB1) & EMP_HB1_FIRST) == 0u || pkt_rd(AT_PB(EMP_ORG_PB)) != EMP_ORG_HDMI ||
	    pkt_rd(AT_PB(EMP_SET_PB)) != 0u || pkt_rd(AT_PB(EMP_SET_PB + 1u)) != EMP_SET_VTEM)
		return 0u;
	if ((pkt_rd(AT_PB(EMP_DATA_PB)) & EMP_VRR_EN) != 0u)
		return HDMIRX_VARY_SEEN | HDMIRX_VARY_ON;
	return HDMIRX_VARY_SEEN;
}

#define LOW_HALF   0x0Fu                 /* the kind looked for */
#define AGE_ONE    (HDMIRX_VARY_ON << 1) /* the lowest bit of HDMIRX_VARY_AGE */
#define TURN(byte) ((uint8_t)((uint8_t)((byte) << HDMIRX_VARY_HALF) | ((byte) >> HDMIRX_VARY_HALF)))

/* the kind in the low half of @was after a look that found @bits */
static uint8_t vary_age(uint8_t was, uint8_t bits)
{
	uint8_t other = was & (uint8_t)~LOW_HALF;

	if (bits != 0u)
		return other | bits | HDMIRX_VARY_AGE;
	if ((was & HDMIRX_VARY_AGE) > AGE_ONE)
		return was - AGE_ONE;
	return other;
}

/*
 * The other type is asked for after the read: the packet in the slot stays until one of that type
 * comes. A slot with neither type (the first look, a MAC reset) finds nothing.
 */
uint8_t hdmirx_vary_look(uint8_t was) BANKED
{
	uint8_t type = PORT_RD(HDMIRX_P_SLOT2_TYPE);
	uint8_t arrived = PORT_RD(HDMIRX_P_DETECT) & HDMIRX_P_DETECT_PIS2_MASK;
	uint8_t bits = 0u;

	if (type == HDMIRX_P_SLOT2_TYPE_PT2_SPD) {
		if (arrived != 0u)
			bits = look_amd();
		PORT_WR(HDMIRX_P_SLOT2_TYPE, HDMIRX_P_SLOT2_TYPE_PT2_EMP);
		return vary_age(was, bits);
	}
	if (type == HDMIRX_P_SLOT2_TYPE_PT2_EMP) {
		if (arrived != 0u)
			bits = look_emp();
		was = TURN(was);
		was = vary_age(was, bits);
		was = TURN(was);
	}
	PORT_WR(HDMIRX_P_SLOT2_TYPE, HDMIRX_P_SLOT2_TYPE_PT2_SPD);
	return was;
}
