// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The HDR packet of a DisplayPort source (seq/dprx_sdp.tsv, design:hdr): the same DRM
 * InfoFrame as over HDMI, in a secondary data packet whose type byte is that of the InfoFrame. The
 * colour format that DP 1.4 sends in another packet is ip/dp_rx/dp_stream.c's. Entries BANKED,
 * called by svc/svc_dp_hdr.c. Main context.
 */
#include "ip/dp_rx/dp_sdp.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "lib/colour_image.h" /* SILMA_HDR_IN */

#if SILMA_HDR_IN
#define FIELD_ON 1u /* a 1-bit field on */

/* a byte of the packet memory */
static uint8_t sdp_byte(uint8_t at)
{
	reg_wr(DPRX_SDP_ADDR_REG, at);
	return reg_rd(DPRX_SDP_DATA_REG);
}

#define SDP_DRM(R) \
	sdp_byte((uint8_t)(R##_INDEX + REG_CONST_CHECK(R##_PORT_ADDR != DPRX_SDP_DATA_REG)))

uint8_t dprx_sdp_hdr(void) BANKED
{
	uint8_t eotf;

	if (reg_rd(DPRX_SDP_SLOT0_TYPE_REG) != DPRX_SDP_SLOT0_TYPE_PT0_DRM ||
	    reg_ftest(DPRX_SDP_STORE_SLOT0_EN) == 0u) {
		reg_wr_byte(DPRX_SDP_SLOT0_TYPE, DPRX_SDP_SLOT0_TYPE_PT0_DRM);
		reg_fwr(DPRX_SDP_STORE_SLOT0_EN, FIELD_ON);
		reg_wr_byte(DPRX_SDP_FLAGS, DPRX_SDP_FLAGS_RCV0_CLEAR);
		return DPRX_HDR_NO_PACKET;
	}
	if (reg_ftest(DPRX_SDP_FLAGS_RCV0) == 0u)
		return DPRX_HDR_NO_PACKET;
	reg_wr_byte(DPRX_SDP_FLAGS, DPRX_SDP_FLAGS_RCV0_CLEAR);
	if (SDP_DRM(DPRX_SDP_DRM_VERSION) != DPRX_SDP_DRM_VERSION_BYTE_V1 ||
	    SDP_DRM(DPRX_SDP_DRM_LENGTH) != DPRX_SDP_DRM_LENGTH_BYTE_BYTES)
		return DPRX_HDR_NO_PACKET;
	eotf = SDP_DRM(DPRX_SDP_DRM_EOTF) & DPRX_SDP_DRM_EOTF_EOTF_MASK;
	if (eotf == DPRX_SDP_DRM_EOTF_EOTF_PQ)
		return DPRX_HDR_PQ;
	return eotf == DPRX_SDP_DRM_EOTF_EOTF_HLG ? DPRX_HDR_HLG : DPRX_HDR_SDR;
}

void dprx_sdp_forget(void) BANKED
{
	reg_wr_byte(DPRX_SDP_SLOT0_TYPE, DPRX_SDP_SLOT0_TYPE_PT0_NONE);
}
#endif
