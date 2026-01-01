// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * LVDS output of the RL6492 (seq/lvds_tx.tsv, spec/lvds/README.md). The pads, the drivers and
 * the PLL are those of the eDP output (ip/edp/), so an image has one of the two. Compiled, tried
 * in an emulator, linked into no image: no board has an LVDS panel.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/lvds/lvds.h"

/* field value: phase interpolator 0, fastest edges, no pre-emphasis, no divider */
#define NONE     0u
#define PADS_PWR (EDPTX_PAD_PWR_PORTA_PWR_MASK | EDPTX_PAD_PWR_PORTB_PWR_MASK)
#define PLL_BITS \
	(EDPTX_PAD_PWR_LVDS_CK_MASK | EDPTX_PAD_PWR_CMU_PWR_MASK | EDPTX_PAD_PWR_LVDS_IDLE_MASK)

/**
 * lvds_pads_on() - supply of the pads on, every pad high-impedance with a weak pull-down
 * @two: two ports
 *
 * Context: main.
 */
void lvds_pads_on(bool two)
{
	reg_upd(EDPTX_PAD_PDA_REG, EDPTX_PAD_PDA_PD_WEAK_MASK | EDPTX_PAD_PDA_PD_STRONG_MASK,
		two ? EDPTX_PAD_PDA_PD_WEAK_MASK : REG_FIELDS_OFF);
	reg_fwr_name(EDPTX_PAD_PDB_PD, EDPTX_PAD_PDB_PD_WEAK);
	lvds_drivers(false);
	reg_upd(EDPTX_PAD_PWR_REG, PADS_PWR, REG_FIELDS_ON);
}

/**
 * lvds_pads_off() - supply of the pads off; the panel has no supply any more
 *
 * Context: main.
 */
void lvds_pads_off(void)
{
	reg_upd(EDPTX_PAD_PWR_REG, PADS_PWR, REG_FIELDS_OFF);
}

/* page of the bit tables: what goes out on which pair */
static void setup_bits(const struct lvds_cfg XDATA *cfg, const struct lvds_plan XDATA *p)
{
	uint8_t f = cfg->flags;
	uint8_t v;

	v = p->two ? LVDS_CONV_PORTS_TWO : LVDS_CONV_PORTS_ONE;
	v |= p->six ? LVDS_CONV_IN_BITS_B6 : LVDS_CONV_IN_BITS_B8;
	if (p->jeida)
		v |= LVDS_CONV_MAP_JEIDA;
	/* one part, four data pairs a port */
	reg_wr(LVDS_CONV_REG, v);
	reg_wr(LVDS_ROUTE_AB_REG,
	       reg_fval_rt(LVDS_ROUTE_AB_A, p->data_a) | reg_fval_rt(LVDS_ROUTE_AB_B, p->data_b));
	v = LVDS_ORDER_LSB_FIRST_MASK | reg_fval_rt(LVDS_ORDER_CLK_CH, p->clk_ch);
	if ((f & LVDS_F_PN) != 0u)
		v |= LVDS_ORDER_PN_SWAP_MASK;
	if ((f & LVDS_F_MIRROR) != 0u)
		v |= LVDS_ORDER_MIRROR_MASK;
	reg_wr(LVDS_ORDER_REG, v);
	v = LVDS_SYNC_PORCH_OWN;
	if ((f & LVDS_F_VS_INV) != 0u)
		v |= LVDS_SYNC_VS_INV_MASK;
	if ((f & LVDS_F_HS_INV) != 0u)
		v |= LVDS_SYNC_HS_INV_MASK;
	reg_wr(LVDS_SYNC_REG, v);
	/* black outside the picture */
	reg_wr(LVDS_PORCH_R_H_REG, REG_FIELDS_OFF);
	reg_wr(LVDS_PORCH_R_L_REG, REG_FIELDS_OFF);
	reg_wr(LVDS_PORCH_G_H_REG, REG_FIELDS_OFF);
	reg_wr(LVDS_PORCH_G_L_REG, REG_FIELDS_OFF);
	reg_wr(LVDS_PORCH_B_H_REG, REG_FIELDS_OFF);
	reg_wr(LVDS_PORCH_B_L_REG, REG_FIELDS_OFF);
	reg_wr(LVDS_BITS_A_REG,
	       LVDS_BITS_A_RSV_LOW | LVDS_BITS_A_DE_DE | LVDS_BITS_A_VS_VS | LVDS_BITS_A_HS_HS);
	reg_wr(LVDS_BITS_B_REG,
	       LVDS_BITS_B_RSV_LOW | LVDS_BITS_B_DE_DE | LVDS_BITS_B_VS_VS | LVDS_BITS_B_HS_HS);
}

/* the drivers: level, no termination in the chip, no pre-emphasis, every pair at phase 0 */
static void setup_drivers(const struct lvds_cfg XDATA *cfg, bool two)
{
	reg_wr(EDPTX_VCM_REG,
	       EDPTX_VCM_FB_A_MASK | EDPTX_VCM_FB_B_MASK | reg_fval_rt(EDPTX_VCM_VCM, cfg->vcm));
	reg_wr(EDPTX_DRIVE_REG, cfg->drive);
	reg_wr(LVDS_DRV_A_REG, REG_FIELDS_OFF);
	/* one clock pair feeds both halves of a two-port panel */
	reg_wr(LVDS_DRV_B_REG, two ? LVDS_DRV_B_X2_CK_MASK : REG_FIELDS_OFF);
	reg_upd(EDPTX_PAD_PDA_REG, EDPTX_PAD_PDA_TERM_MASK, REG_FIELDS_OFF);
	reg_fwr(EDPTX_PAD_PDB_TERM, NONE);
	reg_fwr(EDPTX_Z0_TOP_Z0, NONE);
	reg_wr(EDPTX_Z0A_REG, REG_FIELDS_OFF);
	reg_wr(EDPTX_Z0B_REG, REG_FIELDS_OFF);
	reg_fwr(LVDS_PRE_B_H_PRE, NONE);
	reg_wr(LVDS_PRE_B_L_REG, REG_FIELDS_OFF);
	reg_fwr(EDPTX_PRE_L2_PRE, NONE);
	reg_fwr(EDPTX_PRE_L3_PRE, NONE);
	reg_fwr(EDPTX_PRE_L0_PRE, NONE);
	reg_fwr(EDPTX_PRE_L1_PRE, NONE);
	reg_wr(LVDS_CK_A_REG, LVDS_CK_A_INV_MASK);
	reg_wr(LVDS_CK_B_REG, LVDS_CK_B_INV_MASK);
	reg_fwr(LVDS_SLEW_A_SLEW, NONE);
	reg_fwr(LVDS_SLEW_B_SLEW, NONE);
	reg_wr(LVDS_SHAPE_A_REG, LVDS_SHAPE_A_SHAPE_ALL);
	reg_wr(LVDS_SHAPE_B_REG, LVDS_SHAPE_B_SHAPE_ALL);
	reg_fwr(LVDS_PI0_H_PH, NONE);
	reg_wr(LVDS_PI0_L_REG, LVDS_PI0_L_PH_PH0);
	reg_fwr(LVDS_PHSEL_A_H_P0, NONE);
	reg_fwr(LVDS_PHSEL_A_H_P1, NONE);
	reg_wr(LVDS_PHSEL_A_L_REG, REG_FIELDS_OFF);
	reg_fwr(LVDS_PHSEL_B_H_P0, NONE);
	reg_fwr(LVDS_PHSEL_B_H_P1, NONE);
	reg_wr(LVDS_PHSEL_B_L_REG, REG_FIELDS_OFF);
}

/**
 * lvds_setup() - output type LVDS, bit tables, pairs, drivers; the clock pair stands still
 * @cfg: the description
 * @p: its numbers, lvds_plan() has said LVDS_OK
 *
 * Context: main.
 */
void lvds_setup(const struct lvds_cfg XDATA *cfg, const struct lvds_plan XDATA *p)
{
	reg_fwr_name(EDPTX_OUT_TYPE_TYPE, EDPTX_OUT_TYPE_TYPE_LVDS);
	reg_wr(LVDS_CLK_PAT_REG, LVDS_CLK_PAT_PAT_DC);
	setup_bits(cfg, p);
	setup_drivers(cfg, p->two);
}

/**
 * lvds_clock() - PLL and phase interpolators for a pixel clock, the PLL is off
 * @p: the numbers
 *
 * Seven bits in a pixel clock of the port; the reference is the display clock.
 * Context: main.
 */
void lvds_clock(const struct lvds_plan XDATA *p)
{
	uint8_t band = p->pi_band;

	reg_wr(EDPTX_CMU_VCO_REG, reg_fval_rt(EDPTX_CMU_VCO_PI_BAND, band) |
					  EDPTX_CMU_VCO_KVCO_LARGE_CCO | EDPTX_CMU_VCO_PI_ON_MASK);
	reg_fwr_rt(LVDS_PI0_H_BAND, band);
	reg_fwr_rt(LVDS_PI1_H_BAND, band);
	reg_fwr_rt(LVDS_PI2_H_BAND, band);
	reg_fwr_rt(LVDS_PI3_H_BAND, band);
	reg_upd(EDPTX_CMU_MODE_REG, EDPTX_CMU_MODE_REF_SEL_MASK | EDPTX_CMU_MODE_DP_MODE_MASK,
		EDPTX_CMU_MODE_REF_SEL_DCLK);
	reg_upd(EDPTX_CMU_MAN_REG, EDPTX_CMU_MAN_MAN_MASK | EDPTX_CMU_MAN_N_MASK,
		EDPTX_CMU_MAN_MAN_MASK | EDPTX_CMU_MAN_N_DIV7);
	reg_wr(EDPTX_CMU_MAN_LO_REG, EDPTX_CMU_MAN_LO_N_DIV7);
	reg_fwr(EDPTX_CMU_DIV_DIV, NONE);
	reg_upd(EDPTX_CMU_LDO_REG, EDPTX_CMU_LDO_LDO_VCO_MASK | EDPTX_CMU_LDO_LDO_PFD_MASK,
		REG_FIELDS_ON);
	reg_upd(EDPTX_CMU_DUTY_REG, EDPTX_CMU_DUTY_DUTY_MASK, REG_FIELDS_ON);
	reg_wr(EDPTX_CMU_LPF_REG,
	       EDPTX_CMU_LPF_LPF_R_MASK | EDPTX_CMU_LPF_LPF_C_MASK | EDPTX_CMU_LPF_CP_UA19);
	reg_fwr_name(EDPTX_CMU_PI_PI, EDPTX_CMU_PI_PI_UA12);
	reg_wr(EDPTX_CMU_BAND_REG,
	       reg_fval_rt(EDPTX_CMU_BAND_BAND, p->div) | EDPTX_CMU_BAND_R2_MASK);
}

/* the function of pins 58 to 67, port A; port B's pads have no such register */
static void pins_a(uint8_t fn)
{
	reg_wr(SYS_PIN58_FN_REG, fn);
	reg_wr(SYS_PIN59_FN_REG, fn);
	reg_wr(SYS_PIN60_FN_REG, fn);
	reg_wr(SYS_PIN61_FN_REG, fn);
	reg_wr(SYS_PIN62_FN_REG, fn);
	reg_wr(SYS_PIN63_FN_REG, fn);
	reg_wr(SYS_PIN64_FN_REG, fn);
	reg_wr(SYS_PIN65_FN_REG, fn);
	reg_wr(SYS_PIN66_FN_REG, fn);
	reg_wr(SYS_PIN67_FN_REG, fn);
}

/**
 * lvds_drivers() - bias of the drivers and the pads of port A
 * @on: true = the pairs drive; false = high-impedance
 *
 * Context: main.
 */
void lvds_drivers(bool on)
{
	reg_upd(EDPTX_PAD_PWR_REG, EDPTX_PAD_PWR_BIAS_EN_MASK,
		on ? EDPTX_PAD_PWR_BIAS_EN_ON : EDPTX_PAD_PWR_BIAS_EN_OFF);
	/* one value for both outputs: P39.00 says which of them drives the pins */
	pins_a(on ? SYS_PIN58_FN_FN_EDP_LANE : SYS_PIN58_FN_FN_HIZ);
}

/**
 * lvds_pll_on() - the PLL runs and the data pairs send; lvds_clk_on() follows LVDS_PLL_MS later
 *
 * Context: main.
 */
void lvds_pll_on(void)
{
	reg_upd(EDPTX_PAD_PWR_REG, PLL_BITS, EDPTX_PAD_PWR_LVDS_CK_MASK | EDPTX_PAD_PWR_CMU_PWR_ON);
}

/**
 * lvds_clk_on() - the clock pair sends its clock
 *
 * Context: main.
 */
void lvds_clk_on(void)
{
	reg_wr(LVDS_CLK_PAT_REG, LVDS_CLK_PAT_PAT_SEVEN);
}

/**
 * lvds_stop() - PLL off, the clock pair stands still
 *
 * Before the display clock changes and before the panel's supply goes off.
 * Context: main.
 */
void lvds_stop(void)
{
	reg_upd(EDPTX_PAD_PWR_REG, PLL_BITS, EDPTX_PAD_PWR_LVDS_IDLE_MASK);
	reg_wr(LVDS_CLK_PAT_REG, LVDS_CLK_PAT_PAT_DC);
}
