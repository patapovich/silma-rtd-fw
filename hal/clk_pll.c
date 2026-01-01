// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * M2PLL start for the RUN clock profile (spec/seq/clock_run.tsv steps 2-13). Linked only when
 * SILMA_CLK_RUN=1; the crystal-only build gets the no-op hooks of hal/clk.h.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/clk.h"
#include "hal/delay.h"

/* watchdog set pulse >= 5 us (spec/seq/clock_run.tsv step 10) */
#define WDSET_PULSE_US 10u

/**
 * clk_pll_on() - program the M2PLL for the RUN profile and power it on
 * (spec/seq/clock_run.tsv steps 2-7)
 *
 * Context: phase 08, main context; the caller waits >= 150 us (PLL power-up), then
 * clk_pll_wd_pulse().
 */
void clk_pll_on(void)
{
	reg_upd(P01_E5_REG, P01_E5_PWDN_MASK, P01_E5_PWDN_DOWN); /* power down */
	reg_wr(P01_E0_REG, P01_E0_M_M49);                        /* M = 49 */
	/* N = 2, output divider 1; applies M and N */
	reg_wr(P01_E1_REG, P01_E1_O_DIV1 | P01_E1_N_N2);
	/* loop filter R and C, charge pump current */
	reg_wr(P01_E4_REG, P01_E4_LPF_R_RUN | P01_E4_LPF_C_RUN | P01_E4_CP_I_RUN);
	reg_upd(P01_E5_REG, P01_E5_VCORSTB_MASK, P01_E5_VCORSTB_RUN); /* VCO reset off */
	reg_upd(P01_E5_REG, P01_E5_PWDN_MASK, P01_E5_PWDN_UP);        /* power on */
}

/**
 * clk_pll_wd_pulse() - pulse the M2PLL watchdog set bit (spec/seq/clock_run.tsv steps 9-11)
 *
 * Context: main context, busy-waits WDSET_PULSE_US; the caller then waits >= 1 ms (PLL settle).
 */
void clk_pll_wd_pulse(void)
{
	reg_upd(P01_E5_REG, P01_E5_WDSET_MASK, P01_E5_WDSET_SET); /* watchdog set pulse */
	hal_delay_us(WDSET_PULSE_US);                             /* >= 5 us */
	reg_upd(P01_E5_REG, P01_E5_WDSET_MASK, P01_E5_WDSET_IDLE);
}

/**
 * clk_pll_run() - check the M2PLL, switch the MCU clock to it (spec/seq/clock_run.tsv steps
 * 13-22)
 *
 * Check: an abnormal PLL is powered down again, so the MCU stays on the crystal. Switch:
 * MCU clock from the M2PLL, Timer2 reload for RUN (interrupts off for a few microseconds).
 *
 * Context: main context, >= 1 ms after clk_pll_wd_pulse().
 * Return: true when the MCU runs on the PLL, false when it stays on the crystal.
 */
bool clk_pll_run(void)
{
	if (reg_ftest(P01_E5_WDO) != 0u) {
		reg_upd(P01_E5_REG, P01_E5_PWDN_MASK, P01_E5_PWDN_DOWN);
		return false;
	}
	EA = 0;                                              /* a few microseconds */
	reg_wr_byte(MCU_CACHE_EN, MCU_CACHE_EN_CACHE_EN_ON); /* cache stays on */
	/* first divider 4, still crystal */
	reg_wr_byte(CLK_MCU_SRC, CLK_MCU_SRC_PORT_PIN_REG_ON | CLK_MCU_SRC_FLASH_CLK_DIV_BY4 |
					 CLK_MCU_SRC_MCU_CLK_SEL_XTAL);
	/* flash divider 2 = 2 */
	reg_wr_byte(CLK_FLASH_CFG, CLK_FLASH_CFG_WDT_EN_3_ON | CLK_FLASH_CFG_FLASH_CLK_DIV2_BY2);
	/* MCU divider 1 */
	reg_wr(MCU_CLK_CTRL_REG, MCU_CLK_CTRL_PERI_NON_STOP_ON | MCU_CLK_CTRL_MCU_CLK_DIV_DIV1);
	/* MCU clock from the M2PLL */
	reg_wr_byte(CLK_MCU_SRC, CLK_MCU_SRC_PORT_PIN_REG_ON | CLK_MCU_SRC_FLASH_CLK_DIV_BY4 |
					 CLK_MCU_SRC_MCU_CLK_SEL_M2PLL);
	RCAP2L = LO8(T2_RELOAD_RUN); /* the tick at the new clock */
	RCAP2H = HI8(T2_RELOAD_RUN);
	EA = 1;
	return true;
}
