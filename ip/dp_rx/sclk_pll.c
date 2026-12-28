// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The PLL of the stream clock generator, the steps its two users have in common
 * (ip/dp_rx/sclk_pll.h): the load of the PLL's numbers and the end of its calibration, as in
 * seq/dprx_stream.tsv and seq/rx_deep.tsv.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/dp_rx/sclk_pll.h"

#define FIELD_ON 1u

/* loop filter codes; the charge pump code comes from the calibration */
#define LOOP_RS 3u
#define LOOP_CS 3u

void sclk_pll_load(const struct sclk_pll XDATA *c, uint8_t n, uint8_t ctrl)
{
	reg_wr(DPRX_SCLK_PLL_DIVS_REG, c->div_s);
	reg_wr(DPRX_SCLK_OFFS_LO_REG, c->offs_lo);
	reg_wr(DPRX_SCLK_OFFS_MID_REG, c->offs_mid);
	reg_wr(DPRX_SCLK_OFFS_HI_REG, c->offs_hi);
	reg_wr_byte(DPRX_SCLK_SDM, reg_fval(DPRX_SCLK_SDM_SDM_EN, FIELD_ON));
	reg_wr(DPRX_SCLK_CTRL_REG, ctrl);
	reg_wr(DPRX_SCLK_PLL_M_REG, c->m);
	reg_wr(DPRX_SCLK_PLL_N_REG, n);
	reg_wr(DPRX_SCLK_OFFS_HI_REG,
	       (uint8_t)(DPRX_SCLK_OFFS_HI_SCLKG_LD_D_CODE_MASK | c->offs_hi));
	reg_wr(DPRX_SCLK_CTRL_REG, (uint8_t)(DPRX_SCLK_CTRL_SCLKG_DBUF_MASK | ctrl));
}

void sclk_pll_filter(uint8_t pump)
{
	reg_wr(DPRX_SCLK_PLL_LOOP_REG,
	       (uint8_t)(reg_fval(DPRX_SCLK_PLL_LOOP_REG_DPLL_RS, LOOP_RS) |
			 reg_fval(DPRX_SCLK_PLL_LOOP_REG_DPLL_CS, LOOP_CS) | pump));
}

void sclk_pll_cal(uint8_t m, uint8_t user)
{
	reg_fwr(DPRX_SCLK_PLL_PWR_REG_DPLL_CALSW, FIELD_ON);
	sclk_pll_filter(sclk_pump(m, (uint8_t)(user + reg_frd(DPRX_SCLK_PLL_CAL_REG_DPLL_CAL))));
}
