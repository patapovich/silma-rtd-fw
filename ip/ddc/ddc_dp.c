// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The EDID of the USB-C input (DP build only): the DP receiver's AUX block serves DDC RAM 0 to the
 * source as the I2C device 0x50 (seq/ddc_isp_edid.tsv). The bytes are
 * the HDMI input's, which boot has checked in DDC RAM 1, with three things changed: the name of the
 * input, EDID 1.4 instead of 1.3, which has a field for the ten bits a component the input takes,
 * and no HDMI block and no YCbCr in the CTA extension (spec/edid_m0.md, "The copy of the USB-C
 * input"). With the HDR blocks (setting HDR On, design:hdr) the capabilities of the receiver say
 * so too (dprx_caps_features()). Code bank 7; with ip/ddc/ddc.c the only writer
 * of DDC RAM.
 */
#include "ip/ddc/ddc.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/dp_rx/dp_caps.h" /* dprx_caps_features() */
#include "kernel/k.h"         /* st_set_error() */
#include "kernel/kshared.h"
#include "lib/edid_feat.h" /* places in the extension */

#define DDC0_EDID_RAM (&REG8(DDC_RAM0_REG))
#define DDC1_EDID_RAM (&REG8(DDC_RAM1_REG))

#define EDID_BLOCK    0x80u /* bytes of a block, the last one its checksum */
#define EDID_BASE_SUM (EDID_BLOCK - 1u)

/* the data blocks start here; the first byte of each has its tag and its length */
#define CTA_DATA_AT    0x84u
#define CTA_TAG_MASK   0xE0u
#define CTA_TAG_VENDOR 0x60u /* the first one is the HDMI block (lib/edid_gen.c) */
#define CTA_TAG_EXT    0xE0u /* the HDR blocks, right before it (build/board/<board>/edid_feat.c) */
#define CTA_EXT_COLOUR 0x05u /* the extended tag of the colorimetry block, in its second byte */
#define CTA_COLOUR_AT  2u    /* the place of its third byte */
#define CTA_COLOUR_RGB 0x80u /* BT2020RGB; the other bits are YCbCr */
#define CTA_LEN_MASK   0x1Fu
#define CTA_FLAGS_YCC  0x30u /* YCbCr 4:4:4, 4:2:2: set with the HDR blocks, not offered here */

/* structure 1.4: places in the base block and the values there */
#define REVISION_AT   0x13u
#define REVISION_1_4  0x04u
#define INPUT_AT      0x14u
#define INPUT_DP_10   0xB5u /* digital, 10 bits a component, DisplayPort */
#define FEATURES_AT   0x18u
#define FEATURES_RGB  0x06u /* bits 4:3 = 0, RGB only: the 01 of 1.3 adds YCbCr 4:4:4 in 1.4 */
#define RANGE_KIND_AT 0x64u /* descriptor 3 of the board's EDID, its byte 10 */
#define RANGE_ONLY    0x01u /* limits only: 0 is the default GTF, which 1.4 ties to feature bit 0 */

/*
 * The range of a source with variable refresh (design:vrr), in the same descriptor. The lowest: a
 * frame of any listed mode of 60 Hz keeps its blank under the panel's limit. The highest: a source
 * takes part only over a range of more than 10 Hz; a timing above the panel's rate is refused as
 * before
 */
#define RANGE_MIN_AT 0x5Fu /* descriptor 3 of the board's EDID, its byte 5 */
#define RANGE_MAX_AT 0x60u /* its byte 6 */
/* bit 0: any rate of the range is taken. A Linux source reads the range only with it */
#define FEATURES_RANGE 0x01u
#define VARY_HZ_MIN    57u
#define VARY_HZ_MAX    68u

/* what 1.4 changes, in rising order of the places */
static const struct {
	uint8_t at;
	uint8_t v;
} CODE edid_1_4[] = {
	{ REVISION_AT, REVISION_1_4 },
	{ INPUT_AT, INPUT_DP_10 },
	{ FEATURES_AT, FEATURES_RGB },
	{ RANGE_KIND_AT, RANGE_ONLY },
};

/* the last word of the monitor name "Silma HDMI" */
#define NAME_AT 0x77u /* its place in the board's EDID (spec/edid_m0.md, descriptor 4) */
static const uint8_t CODE name_dp[] = { 'D', 'P', '\n', ' ', ' ' };

void ddc_dp_edid(uint8_t vary) BANKED
{
	uint8_t i = 0u;
	uint8_t feat = 0u;          /* DPRX_CAPS_* */
	uint8_t from = CTA_DATA_AT; /* the place of byte i in DDC RAM 1 */
	uint8_t sum = 0u;
	uint8_t n = 0u;
	uint8_t len = 0u;    /* bytes of the HDMI block, 0 = there is none */
	uint8_t colour = 0u; /* the place of the colorimetry byte, 0 = none */
	uint8_t cut;         /* where the HDMI block starts */
	uint8_t v;

	/* a boot copy that failed left the HDMI EDID not served (ip/ddc/ddc.c): none here either */
	if (reg_ftest(DDC_CH1_EDID_EN_DDC_EN) == 0u)
		return;
	/*
	 * the audio blocks, when they are on, stand in front of them: their place moves. The lower
	 * limit ends the search in damaged bytes, where a place can pass 0xFF and start again at 0
	 */
	v = (uint8_t)(EDID_CTA_AT + DDC1_EDID_RAM[EDID_CTA_DTD_AT]);
	while (from < v && from >= CTA_DATA_AT) {
		sum = DDC1_EDID_RAM[from];
		n = (uint8_t)((sum & CTA_LEN_MASK) + 1u);
		sum &= CTA_TAG_MASK;
		if (sum == CTA_TAG_VENDOR) {
			len = n;
			break;
		}
		if (sum == CTA_TAG_EXT) {
			feat = DPRX_CAPS_HDR;
			if (DDC1_EDID_RAM[(uint8_t)(from + 1u)] == CTA_EXT_COLOUR)
				colour = from + CTA_COLOUR_AT;
		}
		from += n;
	}
	cut = from;
	from = 0u;
	sum = 0u;
	n = 0u;
	do {
		/* what follows the block moves down over it, zeros come in at the end */
		if (i == cut)
			from += len;
		v = 0u;
		if (from != EDID_CTA_SUM_AT)
			v = DDC1_EDID_RAM[from++];
		if (i == EDID_CTA_DTD_AT)
			v -= len;
		if (i == EDID_CTA_FLAGS_AT)
			v &= (uint8_t)~CTA_FLAGS_YCC;
		if (i == colour && colour != 0u)
			v &= CTA_COLOUR_RGB;
		if ((uint8_t)(i - NAME_AT) < sizeof(name_dp))
			v = name_dp[(uint8_t)(i - NAME_AT)];
		if (n < ARRAY_LEN(edid_1_4) && edid_1_4[n].at == i) {
			v = edid_1_4[n].v;
			n++;
		}
		if (vary != 0u) {
			if (i == FEATURES_AT)
				v |= FEATURES_RANGE;
			if (i == RANGE_MIN_AT)
				v = VARY_HZ_MIN;
			if (i == RANGE_MAX_AT)
				v = VARY_HZ_MAX;
		}
		if (i == EDID_BASE_SUM || i == EDID_CTA_SUM_AT)
			v = (uint8_t)(0u - sum);
		sum += v;
		DDC0_EDID_RAM[i] = v;
		i++;
	} while (i != 0u);
	if (vary != 0u)
		feat |= DPRX_CAPS_VARY;
	dprx_caps_features(feat);
	/* the read-back in a loop of its own (see ip/ddc/ddc_feat.c); both blocks sum to 0 */
	sum = 0u;
	do {
		sum += DDC0_EDID_RAM[i];
		i++;
		if ((i == EDID_BLOCK || i == 0u) && sum != 0u) {
			st_set_error(ERR_EDID);
			return;
		}
	} while (i != 0u);
	reg_wr_byte(DDC_CH0_EDID_EN, DDC_CH0_EDID_EN_DBN_EN_ON | DDC_CH0_EDID_EN_DDC_EN_SERVED);
	reg_wr_byte(DDC_CH0_EDID_IRQ, REG_FIELDS_OFF); /* release the NACK */
}

uint8_t ddc_dp_edid_seen(void) BANKED
{
	return reg_rd(DDC_CH0_EDID_IRQ_REG) & DDC_CH0_EDID_IRQ_RD_ST_MASK;
}

void ddc_dp_edid_forget(void) BANKED
{
	/* an EDID that failed its check keeps the NACK: the write below would end it */
	if (reg_ftest(DDC_CH0_EDID_IRQ_FORCE_NACK) != 0u)
		return;
	/* write 1 to clear; every other bit 0, as ddc_dp_edid() leaves them */
	reg_wr_byte(DDC_CH0_EDID_IRQ, DDC_CH0_EDID_IRQ_RD_ST_CLEAR);
}
