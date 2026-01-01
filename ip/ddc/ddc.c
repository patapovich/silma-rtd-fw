// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DDC and ISP set-up and the EDID load (spec/seq/ddc_isp_edid.tsv). The values written to the
 * DDC control-2 registers and the ISP address are the only ones spec/never_write.tsv allows
 * (recovery rule R1). This file is the only writer of DDC RAM (XDATA E000-E7FF); in M0 it writes
 * E180-E27F only.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/ddc/ddc.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "board.h"

/* DDC RAM 1: the 256-byte EDID the hardware serves at 0x50 on DDC1 */
#define DDC1_EDID_RAM ((volatile uint8_t XDATA *)DDC_RAM1_REG)

static uint8_t edid_copy_and_check(void)
{
	uint8_t i;
	uint8_t bad = 0u;

	i = 0u;
	do {
		DDC1_EDID_RAM[i] = board_edid[i];
		i++;
	} while (i != 0u);
	i = 0u;
	do {
		if (DDC1_EDID_RAM[i] != board_edid[i])
			bad = 1u;
		i++;
	} while (i != 0u);
	return bad;
}

void ddc_isp_edid_init(void)
{
	reg_wr(MCU_FFEC_REG, MCU_FFEC_ISP_ADDR_ISP); /* ISP slave at 0x4A (reset value) */
	/* ISP + DDC/CI path on every channel, no SCL hold */
	reg_wr(DDC_VGA_CTRL2_REG, DDC_VGA_CTRL2_ISP_EN_ON | DDC_VGA_CTRL2_DDCCI_EN_ON);
	reg_wr(DDC_CH0_CTRL2_REG, DDC_CH0_CTRL2_ISP_EN_ON | DDC_CH0_CTRL2_DDCCI_EN_ON);
	reg_wr(DDC_CH1_CTRL2_REG, DDC_CH1_CTRL2_ISP_EN_ON | DDC_CH1_CTRL2_DDCCI_EN_ON);
	reg_wr(DDC_CH2_CTRL2_REG, DDC_CH2_CTRL2_ISP_EN_ON | DDC_CH2_CTRL2_DDCCI_EN_ON);
	/* EDID slaves at 0x50 (address field 0), debounce on, not served */
	reg_wr_byte(DDC_VGA_EDID_EN, DDC_VGA_EDID_EN_DBN_EN_ON);
	reg_wr_byte(DDC_CH0_EDID_EN, DDC_CH0_EDID_EN_DBN_EN_ON);
	reg_wr_byte(DDC_CH1_EDID_EN, DDC_CH1_EDID_EN_DBN_EN_ON);
	reg_wr_byte(DDC_CH2_EDID_EN, DDC_CH2_EDID_EN_DBN_EN_ON);
	/* debounce clock crystal / 2, 3 stop stages, DDC2 mode */
	reg_wr_byte(DDC_VGA_BUS_CFG, DDC_VGA_BUS_CFG_DBN_CLK_SEL_XTAL_DIV2 |
					     DDC_VGA_BUS_CFG_STOP_DBN_SEL_STAGES_3 |
					     DDC_VGA_BUS_CFG_DDC2_ON);
	/* crystal / 1, 1 stop stage */
	reg_wr_byte(DDC_CH0_BUS_CFG, DDC_CH0_BUS_CFG_DBN_CLK_SEL_XTAL_DIV1 |
					     DDC_CH0_BUS_CFG_STOP_DBN_SEL_STAGES_1 |
					     DDC_CH0_BUS_CFG_DDC2_ON);
	/* DDC1: as the VGA DDC (debounce crystal / 2, 3 stages) */
	reg_wr_byte(DDC_CH1_BUS_CFG, DDC_CH1_BUS_CFG_DBN_CLK_SEL_XTAL_DIV2 |
					     DDC_CH1_BUS_CFG_STOP_DBN_SEL_STAGES_3 |
					     DDC_CH1_BUS_CFG_DDC2_ON);
	/* crystal / 1, 3 stop stages */
	reg_wr_byte(DDC_CH2_BUS_CFG, DDC_CH2_BUS_CFG_DBN_CLK_SEL_XTAL_DIV1 |
					     DDC_CH2_BUS_CFG_STOP_DBN_SEL_STAGES_3 |
					     DDC_CH2_BUS_CFG_DDC2_ON);
	/* EDID NACK */
	reg_wr_byte(DDC_VGA_EDID_IRQ, DDC_VGA_EDID_IRQ_FORCE_NACK_ON);
	reg_wr_byte(DDC_CH0_EDID_IRQ, DDC_CH0_EDID_IRQ_FORCE_NACK_ON);
	reg_wr_byte(DDC_CH1_EDID_IRQ, DDC_CH1_EDID_IRQ_FORCE_NACK_ON);
	reg_wr_byte(DDC_CH2_EDID_IRQ, DDC_CH2_EDID_IRQ_FORCE_NACK_ON);

	/*
	 * copy the board's EDID table (generated from spec/edid_m0.hex at build time;
	 * lib/edid_gen.c makes the same bytes on the host), read back; one retry, then the error
	 * bit and the NACK stays on
	 */
	if (edid_copy_and_check() != 0u) {
		if (edid_copy_and_check() != 0u) {
			st_set_error(ERR_EDID);
			return;
		}
	}
	/* served on the HDMI DDC */
	reg_wr_byte(DDC_CH1_EDID_EN, DDC_CH1_EDID_EN_DBN_EN_ON | DDC_CH1_EDID_EN_DDC_EN_SERVED);
	reg_wr_byte(DDC_CH1_EDID_IRQ, REG_FIELDS_OFF); /* release the NACK */
}
