// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * LAB register pokes (spec/edp/lab.md, rules M1A.LABOPT and M1A.LAB). LAB builds only: the release
 * build does not link this file. The addresses of lab_hw_poke() come from the generated LAB write
 * table (debug_lab_write_allow.tsv) through svc/svc_lab.c, never from a command argument.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/lab/lab_hw.h"
#include "ip/measure/measure.h"

uint8_t XDATA lab_hw_arm_off;
uint8_t XDATA lab_hw_fault_off;
uint8_t XDATA lab_hw_range_drop;

/**
 * lab_hw_ride_through() - LAB option of test L15 (C5 3A): a VS over-range rides through
 * @on: true = the arm value without the VS over-range watchdog enable (0x05) and
 *      the VS over-range flag neither a scaler fault nor a glitch trigger (d); false = default
 *
 * Every later arm block (scaler_watchdog_arm()) uses the option, so the arm blocks no longer undo
 * it (tests_m1b L15: the round-3 write row was undone by every arm block); an armed watch (the
 * register not 0: the disarm writes 0) loses or gets the enable at once.
 * Context: main context, LAB builds.
 */
void lab_hw_ride_through(bool on) BANKED
{
	lab_hw_arm_off = 0u;
	lab_hw_fault_off = 0u;
	lab_hw_range_drop = 0u;
	if (on) {
		lab_hw_arm_off = MEAS_ONLINE_WDOG_RANGE_VS_RANGE_MASK;
		lab_hw_fault_off = MEAS_ONLINE_IRQ_RANGE_VS_OVER_RANGE_MASK;
		lab_hw_range_drop = MEASURE_RANGE_V;
	}
	if (reg_rd(MEAS_ONLINE_WDOG_RANGE_REG) != REG_FIELDS_OFF)
		reg_upd(MEAS_ONLINE_WDOG_RANGE_REG, MEAS_ONLINE_WDOG_RANGE_VS_RANGE_MASK,
			on ? MEAS_ONLINE_WDOG_RANGE_VS_RANGE_OFF :
			     MEAS_ONLINE_WDOG_RANGE_VS_RANGE_ON);
}

/**
 * lab_hw_clk_restore() - option ADD_CLKREST: sync processor clock M2PLL / 13, measure clock / 4
 *
 * Context: main context, LAB builds, RUN clock.
 */
void lab_hw_clk_restore(void) BANKED
{
	/*
	 * read-modify-write on purpose: the never-write gate follows only reg_upd() here (rule
	 * M1A.LABOPT, spec/edp/lab.md); both fields start at bit 0, so the named values need no
	 * shift
	 */
	reg_upd(CLK_SYNCPROC_DIV_REG, CLK_SYNCPROC_DIV_DIV_MASK, CLK_SYNCPROC_DIV_DIV_M2PLL_DIV13);
	reg_upd(CLK_MEAS_DIV_REG, CLK_MEAS_DIV_DIV_MASK, CLK_MEAS_DIV_DIV_M2PLL_DIV4);
}

/**
 * lab_hw_auxps_iosc() - option ADD_AUXPSCLK: DP-Rx AUX power-saving clock from the oscillator
 *
 * Context: main context, LAB builds.
 */
void lab_hw_auxps_iosc(void) BANKED
{
	reg_upd(CLK_AUX_SCDC_SEL_REG, CLK_AUX_SCDC_SEL_AUXPS_MASK, CLK_AUX_SCDC_SEL_AUXPS_IOSC);
}

/**
 * lab_hw_sbu_input() - option ADD_SBUIN: pins 7/8 (Type-C SBU) as inputs
 *
 * Context: main context, LAB builds.
 */
void lab_hw_sbu_input(void) BANKED
{
	reg_wr(SYS_PINFN_DP_AUX_P_REG, SYS_PINFN_DP_AUX_P_FN_INPUT);
	reg_wr(SYS_PINFN_DP_AUX_N_REG, SYS_PINFN_DP_AUX_N_FN_INPUT);
}

/**
 * lab_hw_peek() - read one register of the LAB write table
 * @addr: XDATA address of a table row
 *
 * Context: main context, LAB builds.
 * Return: the register byte.
 */
uint8_t lab_hw_peek(uint16_t addr) BANKED
{
	return XBYTE(addr);
}

/**
 * lab_hw_poke() - write the masked bits of one register of the LAB write table
 * @addr: XDATA address of a table row
 * @mask: the bits the row lets the write change
 * @w1c: true: write-1-to-clear register, the value is written as it is (bits outside the mask 0)
 * @v: the value, no bit outside @mask (the caller checked)
 *
 * Context: main context, LAB builds.
 * Return: the register byte before the write.
 */
uint8_t lab_hw_poke(uint16_t addr, uint8_t mask, bool w1c, uint8_t v) BANKED
{
	uint8_t b = XBYTE(addr);

	if (w1c)
		XBYTE(addr) = v;
	else
		XBYTE(addr) = (uint8_t)((uint8_t)(b & (uint8_t)(U8_MAX ^ mask)) | v);
	return b;
}
