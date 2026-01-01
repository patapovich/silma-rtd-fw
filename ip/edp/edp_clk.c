// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * eDP transmitter clocks and pins: safe-off, system / GDI clock select, ADC
 * bandgap, pin set-up, link clock (CMU).
 *
 * Register sequences: spec/seq/sysclk_txoff.tsv, spec/seq/display_power.tsv and
 * spec/seq/dptx_cmu.tsv.
 *
 * Values of the panel come from the panel profile; the board's lane wiring (P/N swap, no lane
 * swap) is a board fact of spec/edp/edp_phy.md. Shared run state: ip/edp/edp_int.h.
 */
#include "chip_fields.h"
#include "chip_seq.h"
#include "hal/reg.h"
#include "hal/delay.h"
#include "ip/edp/aux.h"
#include "ip/edp/edp.h"
#include "ip/edp/edp_int.h"
#include "kernel/k.h"
#include "panel/panel.h"

/*
 * panel/panel.h: the profile arrays hold their register bytes in address order (cmu: descending),
 * so the index of a byte is its register distance from the first one (profile-index)
 */
#define WR_DOWN(arr, first, r) reg_wr(r##_REG, panel.arr[(uint8_t)(first##_REG - r##_REG)])

/* run state of the step tables of the eDP transmitter (main context only; pure runs) */
struct seq_ctx XDATA edptx_seq_ctx;

/* ---- system clock, safe-off, pins */
/**
 * edptx_clk_on() - eDP clock gate on
 *
 * See spec/seq/sysclk_txoff.tsv step 4; also run before the panel power-on
 * (spec/seq/panel_on.tsv step 2a).
 *
 * The caller sets TX_UP.
 *
 * Context: main.
 */
void edptx_clk_on(void)
{
	reg_upd(CLK_DCLK_GATE2_REG, CLK_DCLK_GATE2_EDPCLK_MASK, CLK_DCLK_GATE2_EDPCLK_ON);
}

/**
 * edptx_send_idle() - send the idle pattern, changed at the next V sync
 *
 * Context: main.
 */
void edptx_send_idle(void)
{
	/* idle pattern, change at V sync */
	reg_upd(EDPTX_ML_PAT_REG, EDPTX_ML_PAT_PAT_MASK | EDPTX_ML_PAT_CHG_MASK,
		EDPTX_ML_PAT_PAT_IDLE | EDPTX_ML_PAT_CHG_VSYNC);
}

/**
 * edptx_safe_off() - idle, SSC, LDO, bias and CMU off, lanes off, PHY reset
 *
 * See spec/seq/sysclk_txoff.tsv steps 5-10.
 *
 * Context: main.
 */
void edptx_safe_off(void)
{
	edptx_send_idle(); /* idle pattern, change at V sync */
	/*
	 * SSC off, transmitter LDO off, bias generator and CMU off (pad power kept), lanes
	 * off, digital PHY reset
	 */
	(void)seq_play(seq_tx_safe_off, &edptx_seq_ctx);
}

/**
 * edp_sysclk_select() - internal clock = M2PLL / 13
 *
 * See spec/seq/sysclk_txoff.tsv steps 13-14.
 *
 * RUN clock only.
 *
 * Context: main.
 */
void edp_sysclk_select(void)
{
	/* divider 13 */
	reg_upd(CLK_SYS_SEL_REG, CLK_SYS_SEL_DIV_MASK, CLK_SYS_SEL_DIV_DIV_13);
	/* internal clock = M2PLL / 13 */
	reg_upd(CLK_SYS_SEL_REG, CLK_SYS_SEL_XTAL_MASK, CLK_SYS_SEL_XTAL_M2PLL);
}

#if !SILMA_DP
/**
 * edp_sysclk_xtal() - internal clock from the crystal, before the M2PLL stops
 *
 * See spec/seq/clock_save.tsv step 2; the panel must be off (rule M1A.SYSCLK).
 *
 * Context: main.
 */
void edp_sysclk_xtal(void)
{
	reg_upd(CLK_SYS_SEL_REG, CLK_SYS_SEL_XTAL_MASK, CLK_SYS_SEL_XTAL_XTAL);
}
#endif

/**
 * edp_gdiclk_select() - GDI clock (DP Tx AUX clock) = M2PLL / 13
 *
 * See spec/seq/sysclk_txoff.tsv step 14a (round 3, R3.GDICLK): bit 4 = 1 (M2PLL),
 * bits 3:0 = 1101 (/13), bits 7:5 kept; only after the RUN clock check (rule M1A.GDICLK: one of its
 * two writers).
 *
 * Context: main.
 */
void edp_gdiclk_select(void)
{
	reg_upd(CLK_GDI_REG, CLK_GDI_SEL_MASK | CLK_GDI_DIV_MASK,
		CLK_GDI_SEL_M2PLL | CLK_GDI_DIV_DIV_13);
}

/**
 * edp_gdiclk_xtal() - GDI clock back to the crystal before the M2PLL power-down
 *
 * See spec/seq/display_power.tsv steps 29-30 (R3.GDIWARM): read P80_06, then bit 4 = 0 (bits 7:5
 * and 3:0 kept), once per boot before M0 phase 08 powers the M2PLL down; a no-op unless a warm
 * restart kept bit 4 (rule M1A.GDICLK: its second writer). Also before each M2PLL stop of the power
 * saving (spec/seq/clock_save.tsv step 3).
 *
 * Return: the GDI clock byte as found before the write.
 * Context: main.
 */
uint8_t edp_gdiclk_xtal(void)
{
	uint8_t v = reg_rd(CLK_GDI_REG); /* read the GDI clock select as the restart left it */

	/* GDI clock from the crystal */
	reg_upd(CLK_GDI_REG, CLK_GDI_SEL_MASK, CLK_GDI_SEL_XTAL);
	return v;
}

/**
 * edp_adc_bandgap() - ADC bandgap / MBIAS on, SOG bias from the ADC
 *
 * See spec/seq/sysclk_txoff.tsv steps 20a-20b (R3.ADCBG): only these bits (rule M1A.ADCBG).
 *
 * Context: main.
 */
void edp_adc_bandgap(void)
{
	/* bandgap/MBIAS on (bit 3), LDO pull-low off (bit 4) */
	reg_upd(VGA_ADC_POWER_REG, VGA_ADC_POWER_BG_MASK | VGA_ADC_POWER_LDO_PULL_MASK,
		VGA_ADC_POWER_BG_ON | VGA_ADC_POWER_LDO_PULL_OFF);
	/* SOG bias from the ADC (bit 3), normal bias (bit 1 = 0) */
	reg_upd(VGA_SOG_CTRL_REG, VGA_SOG_CTRL_SOG_MASK | VGA_SOG_CTRL_SOG_LOW_MASK,
		VGA_SOG_CTRL_SOG_ADC | VGA_SOG_CTRL_SOG_LOW_NORMAL);
}

/**
 * edptx_pins_init() - the eDP pin functions and drive
 *
 * See spec/seq/sysclk_txoff.tsv steps 17-20.
 *
 * Context: main.
 */
void edptx_pins_init(void)
{
	/* pins 58-67, main-link lanes, in address order */
	reg_wr(SYS_PIN58_FN_REG, SYS_PIN58_FN_FN_EDP_LANE);
	reg_wr(SYS_PIN59_FN_REG, SYS_PIN59_FN_FN_EDP_LANE);
	reg_wr(SYS_PIN60_FN_REG, SYS_PIN60_FN_FN_EDP_LANE);
	reg_wr(SYS_PIN61_FN_REG, SYS_PIN61_FN_FN_EDP_LANE);
	reg_wr(SYS_PIN62_FN_REG, SYS_PIN62_FN_FN_EDP_LANE);
	reg_wr(SYS_PIN63_FN_REG, SYS_PIN63_FN_FN_EDP_LANE);
	reg_wr(SYS_PIN64_FN_REG, SYS_PIN64_FN_FN_EDP_LANE);
	reg_wr(SYS_PIN65_FN_REG, SYS_PIN65_FN_FN_EDP_LANE);
	reg_wr(SYS_PIN66_FN_REG, SYS_PIN66_FN_FN_EDP_LANE);
	reg_wr(SYS_PIN67_FN_REG, SYS_PIN67_FN_FN_EDP_LANE);
	reg_wr(SYS_PIN83_FN_REG, SYS_PIN83_FN_FN_EDP_AUX_P); /* pin 83 AUX P */
	reg_wr(SYS_PIN84_FN_REG, SYS_PIN84_FN_FN_EDP_AUX_N); /* pin 84 AUX N */
	reg_wr(SYS_PIN85_FN_REG, SYS_PIN85_FN_FN_EDP_HPD);   /* pin 85 HPD */
}

/* ---- link clock (CMU) */
/**
 * edptx_cmu_off() - link clock (CMU) power off
 *
 * Context: main.
 */
void edptx_cmu_off(void)
{
	reg_upd(EDPTX_PAD_PWR_REG, EDPTX_PAD_PWR_CMU_PWR_MASK, EDPTX_PAD_PWR_CMU_PWR_OFF);
}

/**
 * edptx_cmu_start() - CMU off if on, settings, N.F, CMU power on
 *
 * See spec/seq/dptx_cmu.tsv steps 1-17.
 *
 * Context: main.
 */
void edptx_cmu_start(void)
{
	/* never reuse a running CMU: off first */
	if ((reg_rd(EDPTX_PAD_PWR_REG) & EDPTX_PAD_PWR_CMU_PWR_MASK) != 0u)
		edptx_cmu_off();
	/*
	 * DP mode with crystal reference, N.F from the hardware path, down-spread mode and
	 * SSC off, dividers /1, LDOs 2.0 V, clock duty, large Kvco, loop filter, PI current 3,
	 * output range 1.5-3 GHz, 17 kOhm and charge pump
	 */
	(void)seq_play(seq_tx_cmu_cfg, &edptx_seq_ctx);
	WR_DOWN(cmu, EDPTX_CMU_F, EDPTX_CMU_F);  /* F[7:0] */
	WR_DOWN(cmu, EDPTX_CMU_F, EDPTX_CMU_NF); /* N[3:0] << 4 | F[11:8] */
	WR_DOWN(cmu, EDPTX_CMU_F, EDPTX_CMU_N);  /* 0x80 | N[8:4] */
	/* CMU power on */
	reg_upd(EDPTX_PAD_PWR_REG, EDPTX_PAD_PWR_CMU_PWR_MASK, EDPTX_PAD_PWR_CMU_PWR_ON);
}

/**
 * edp_cmu_wdt() - CMU watchdog
 *
 * See spec/seq/dptx_cmu.tsv steps 19 and 21.
 * @on: 1 enables the watchdog, 0 disables it
 *
 * Context: main.
 */
void edp_cmu_wdt(uint8_t on)
{
	reg_upd(EDPTX_CMU_CTRL_REG, EDPTX_CMU_CTRL_WDOG_MASK,
		on ? EDPTX_CMU_CTRL_WDOG_ON : EDPTX_CMU_CTRL_WDOG_OFF);
}
