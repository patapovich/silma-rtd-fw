// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The EDID of the analog input (images with that input only, spec/vga/README.md "DDC and EDID"):
 * the board's table (vga_edid.h, made by tools/gen_vga_edid.py) into the DDC RAM of the VGA
 * channel, 128 bytes, then the channel serves it to the source at 0x50 by itself, also in power
 * saving. Boot has set the channel up and holds a NACK there (seq/ddc_isp_edid.tsv steps 6, 10
 * and 14). The only writer of that DDC RAM.
 */
#include "ip/ddc/ddc.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/k.h" /* st_set_error() */
#include "kernel/kshared.h"
#include "vga_edid.h"

#define VGA_EDID_RAM(i) REG8(DDC_RAM_VGA_REG + (i))

/* a copy that does not read back is made once more, as the HDMI input's */
#define COPIES 2u

void ddc_vga_edid(void) BANKED
{
	uint8_t i;
	uint8_t bad = 1u;
	uint8_t n;

	for (n = 0u; n < COPIES && bad != 0u; n++) {
		for (i = 0u; i < VGA_EDID_SIZE; i++)
			VGA_EDID_RAM(i) = vga_edid[i];
		bad = 0u;
		for (i = 0u; i < VGA_EDID_SIZE; i++)
			if (VGA_EDID_RAM(i) != vga_edid[i])
				bad = 1u;
	}
	if (bad != 0u) {
		st_set_error(ERR_EDID); /* the NACK stays */
		return;
	}
	reg_wr_byte(DDC_VGA_EDID_EN, DDC_VGA_EDID_EN_DBN_EN_ON | DDC_VGA_EDID_EN_DDC_EN_SERVED);
	reg_wr_byte(DDC_VGA_EDID_IRQ, REG_FIELDS_OFF); /* release the NACK */
}
