// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The EDID of the USB-C input (DP build only): the DP receiver's AUX block serves DDC RAM 0 to the
 * source as the I2C device 0x50 (spec/seq/ddc_isp_edid.tsv). The bytes are
 * the HDMI input's, which boot has checked in DDC RAM 1, with the name of the input changed. Code
 * bank 7; with ip/ddc/ddc.c the only writer of DDC RAM.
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
/* the last word of the monitor name "Silma HDMI" */
#define NAME_AT 0x77u /* its place in the board's EDID (spec/edid_m0.md, descriptor 4) */
static const uint8_t CODE name_dp[] = { 'D', 'P', '\n', ' ', ' ' };

void ddc_dp_edid(void) BANKED
{
	uint8_t i = 0u;
	uint8_t sum = 0u;
	uint8_t v;

	/* a boot copy that failed left the HDMI EDID not served (ip/ddc/ddc.c): none here either */
	if (reg_ftest(DDC_CH1_EDID_EN_DDC_EN) == 0u)
		return;
	do {
		v = DDC1_EDID_RAM[i];
		if ((uint8_t)(i - NAME_AT) < sizeof(name_dp))
			v = name_dp[(uint8_t)(i - NAME_AT)];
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
