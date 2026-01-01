// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The EDID of the USB-C input (DP build only): the DP receiver's AUX block serves DDC RAM 0 to the
 * source as the I2C device 0x50 (spec/seq/ddc_isp_edid.tsv). The bytes are
 * the HDMI input's, which boot has checked in DDC RAM 1, with the bytes of dp_diff changed: the
 * name of the input, and EDID 1.4 instead of 1.3, which has a field for the ten bits a component
 * the input takes (spec/edid_m0.md, "The copy of the USB-C input"). Code bank 7; with ip/ddc/ddc.c
 * the only writer of DDC RAM.
 */
#include "ip/ddc/ddc.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/k.h" /* st_set_error() */
#include "kernel/kshared.h"

#define DDC0_EDID_RAM (&REG8(DDC_RAM0_REG))
#define DDC1_EDID_RAM (&REG8(DDC_RAM1_REG))

#define EDID_BLOCK    0x80u /* bytes of a block, the last one its checksum */
#define EDID_BASE_SUM (EDID_BLOCK - 1u)

/* structure 1.4: places in the base block and the values there */
#define REVISION_AT   0x13u
#define REVISION_1_4  0x04u
#define INPUT_AT      0x14u
#define INPUT_DP_10   0xB5u /* digital, 10 bits a component, DisplayPort */
#define FEATURES_AT   0x18u
#define FEATURES_RGB  0x06u /* bits 4:3 = 0, RGB only: the 01 of 1.3 adds YCbCr 4:4:4 in 1.4 */
#define RANGE_KIND_AT 0x64u /* descriptor 3 of the board's EDID, its byte 10 */
#define RANGE_ONLY    0x01u /* limits only: 0 is the default GTF, which 1.4 ties to feature bit 0 */
#define NAME_AT       0x77u /* descriptor 4, the last word of the name "Silma HDMI" */

/* place and byte of each difference, in rising order */
static const uint8_t CODE dp_diff[] = {
	REVISION_AT,   REVISION_1_4, INPUT_AT,     INPUT_DP_10, FEATURES_AT,  FEATURES_RGB,
	RANGE_KIND_AT, RANGE_ONLY,   NAME_AT,      'D',         NAME_AT + 1u, 'P',
	NAME_AT + 2u,  '\n',         NAME_AT + 3u, ' ',         NAME_AT + 4u, ' ',
};

void ddc_dp_edid(void) BANKED
{
	uint8_t i = 0u;
	uint8_t sum = 0u;
	uint8_t n = 0u;
	uint8_t v;

	/* a boot copy that failed left the HDMI EDID not served (ip/ddc/ddc.c): none here either */
	if (reg_ftest(DDC_CH1_EDID_EN_DDC_EN) == 0u)
		return;
	do {
		v = DDC1_EDID_RAM[i];
		if (n < sizeof(dp_diff) && dp_diff[n] == i) {
			v = dp_diff[n + 1u];
			n += 2u;
		}
		if (i == EDID_BASE_SUM)
			v = (uint8_t)(0u - sum);
		sum += v;
		DDC0_EDID_RAM[i] = v;
		i++;
	} while (i != 0u);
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
