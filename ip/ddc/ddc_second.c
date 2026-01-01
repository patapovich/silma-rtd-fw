// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The EDID of the second HDMI connector, on DDC3 (lib/hdmi2_image.h): what the first connector
 * serves, with a serial number of its own, so that a computer on both connectors finds two
 * displays, and with the physical address of the second input. The only writer of DDC RAM 3 in
 * these images.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/ddc/ddc.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/edid_feat.h"

#define FIRST_EDID(i)  REG8(DDC_RAM1_REG + (i))
#define SECOND_EDID(i) REG8(DDC_RAM3_REG + (i))

/* the lowest byte of the serial number in the base block */
#define EDID_SERIAL_AT 0x0Cu

/*
 * 8.7.3: every input with an EDID of its own names its own address: 1.0.0.0, 2.0.0.0.
 * The first digit is in the high half of the byte behind the id of the HDMI block
 */
#define HDMI_PORT_STEP 0x10u
/* 8.3.2: the three bytes of the id, and how far before the address each one is */
#define HDMI_ID_0    0x03u
#define HDMI_ID_1    0x0Cu
#define HDMI_ID_2    0x00u
#define HDMI_ID_0_AT 3u
#define HDMI_ID_1_AT 2u

/**
 * ddc_second_edid() - serve the EDID of the first HDMI connector on the second one too
 *
 * EDID reads are answered with a NACK while the bytes change. The NACK stays on when the first
 * connector serves nothing, or when a block read back does not sum to 0, with the EDID error bit
 * set. The programming slave of the channel is on from the reset; the debug slave stays on the
 * first connector, DDC/CI answers on both (ip/dbgslave/dbgslave_ci.c).
 *
 * Context: main, with the hot-plug lines low.
 */
void ddc_second_edid(void) BANKED
{
	uint8_t i = 0u;
	uint8_t step = 0u; /* what the address went up by, once it was met */
	uint8_t v;

	reg_wr_byte(DDC_CH3_EDID_IRQ, DDC_CH3_EDID_IRQ_FORCE_NACK_ON);
	/* debounce clock crystal / 2, 3 stop stages, DDC2 mode, as DDC1 (ip/ddc/ddc.c) */
	reg_wr_byte(DDC_CH3_BUS_CFG, DDC_CH3_BUS_CFG_DBN_CLK_SEL_XTAL_DIV2 |
					     DDC_CH3_BUS_CFG_STOP_DBN_SEL_STAGES_3 |
					     DDC_CH3_BUS_CFG_DDC2_ON);
	if ((reg_rd(DDC_CH1_EDID_EN_REG) & DDC_CH1_EDID_EN_DDC_EN_MASK) == 0u)
		return;
	do {
		v = FIRST_EDID(i);
		if (i == EDID_SERIAL_AT) {
			v++;
		} else if (i == EDID_BASE_SUM_AT) {
			v--;
		} else if (i == EDID_CTA_SUM_AT) {
			v -= step;
		} else if (i > EDID_CTA_DTD_AT && step == 0u &&
			   FIRST_EDID(i - HDMI_ID_0_AT) == HDMI_ID_0 &&
			   FIRST_EDID(i - HDMI_ID_1_AT) == HDMI_ID_1 &&
			   FIRST_EDID(i - 1u) == HDMI_ID_2) {
			step = HDMI_PORT_STEP;
			v += step;
		}
		SECOND_EDID(i) = v;
		i++;
	} while (i != 0u);
	/* the read-back in a loop of its own (ip/ddc/ddc_feat.c) */
	v = 0u;
	do {
		v += SECOND_EDID(i);
		i++;
		if ((i == EDID_CTA_AT || i == 0u) && v != 0u) {
			st_set_error(ERR_EDID);
			return;
		}
	} while (i != 0u);
	reg_wr_byte(DDC_CH3_EDID_EN, DDC_CH3_EDID_EN_DBN_EN_ON | DDC_CH3_EDID_EN_DDC_EN_SERVED);
	reg_wr_byte(DDC_CH3_EDID_IRQ, REG_FIELDS_OFF);
}
