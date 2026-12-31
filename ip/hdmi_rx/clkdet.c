// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * TMDS clock frequency detector of the HDMI receiver (seq/rx_clkdet.tsv). It counts
 * the TMDS clock against the 26.984 MHz reference (lib/tmds_rate converts the count) and raises
 * INT0 when the count becomes stable inside its window or leaves it. Only writer of the
 * HDMIRX_DET_* registers. HDMIRX_DET_CTRL and HDMIRX_DET_STABLE_IRQ are shared with the INT0
 * handler (kernel/isr_exint0.c, macros of clkdet.h): every main-context write of them runs with
 * EX0 = 0 and restores EX0 afterwards (design:rx-rules storm guard; they are never sequence-table
 * rows). No module state: the registers hold it.
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "chip_sfr.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/clkdet_irq.h"
#include "ip/hdmi_rx/port3.h" /* RX_PORT3: this file is also compiled for port D3 */

/*
 * widest window of the detector, in counts: about 24 to 353 MHz, the port limits -/+ 4 % (
 *)
 */
#define CLKDET_WINDOW_WIDEST_LO 888u
#define CLKDET_WINDOW_WIDEST_HI 13096u

#define CLKDET_OFF 0u
#define CLKDET_ON  1u

/**
 * hdmirx_clkdet_window() - set the window the count must stay inside to be stable
 * @lo: lower bound in detector counts (15 bits)
 * @hi: upper bound in detector counts (15 bits)
 *
 * Used for the widest window and for the tracking window around a measured count
 * (lib/tmds_window_lo/_hi), see seq/rx_clkdet.tsv.
 * Context: main.
 */
void hdmirx_clkdet_window(uint16_t lo, uint16_t hi) BANKED
{
	/* bounds are 15 bits like the count: bit 15 of a bound is written 0 */
	uint8_t hi_m = (uint8_t)(hi >> 8) & HDMIRX_DET_COUNT_M_COUNT_MASK;
	uint8_t lo_m = (uint8_t)(lo >> 8) & HDMIRX_DET_COUNT_M_COUNT_MASK;

	if (RX_PORT3) {
		hdmirx3_clkdet_window(lo, hi);
		return;
	}
	reg_fwr_rt(HDMIRX_DET_WINDOW_HI_M_HI, hi_m);
	reg_fwr_rt(HDMIRX_DET_WINDOW_HI_L_HI, (uint8_t)hi);
	reg_fwr_rt(HDMIRX_DET_WINDOW_LO_M_LO, lo_m);
	reg_fwr_rt(HDMIRX_DET_WINDOW_LO_L_LO, (uint8_t)lo);
}

/**
 * hdmirx_clkdet_init() - start the detector on the TMDS clock with the widest window
 *
 * See seq/rx_clkdet.tsv. Also the restart after a loss of the input. Leaves both
 * detector interrupts as they were; the caller arms one with hdmirx_clkdet_watch(). Context: main.
 */
void hdmirx_clkdet_init(void) BANKED
{
	bool ex0 = EX0;

	if (RX_PORT3) {
		hdmirx3_clkdet_init();
		return;
	}
	reg_fwr(HDMIRX_DET_CLK_CTRL_CLK_EN, CLKDET_ON);  /* detector clock on */
	reg_fwr(HDMIRX_DET_CLK_CTRL_REF_SEL, CLKDET_ON); /* reference = 26.984 MHz */
	EX0 = 0;
	reg_fwr(HDMIRX_DET_CTRL_UNSTABLE_WDG_EN, CLKDET_OFF); /* no watchdog action */
	reg_fwr(HDMIRX_DET_CTRL_START, CLKDET_OFF);           /* stop before the set-up */
	/* count the TMDS clock */
	reg_fwr_name(HDMIRX_DET_CTRL_SOURCE, HDMIRX_DET_CTRL_SOURCE_TMDS_CLK);
	EX0 = ex0;
#if CHIP_TMDS_DET_RANGE
	/* counting window and divider that together give the unit CHIP_TMDS_COUNT_HZ */
	reg_wr_byte(HDMIRX_DET_RANGE, HDMIRX_DET_RANGE_REF_COUNT_RX_DEFAULT);
	reg_fwr(HDMIRX_DET_TOLERANCE_CLK_DIV, CLKDET_ON);
#endif
	reg_fwr(HDMIRX_DET_TOLERANCE_TOLERANCE, HDMIRX_DET_TOLERANCE_TOLERANCE_RX_DEFAULT);
	hdmirx_clkdet_window(CLKDET_WINDOW_WIDEST_LO, CLKDET_WINDOW_WIDEST_HI);
	reg_wr_byte(HDMIRX_DET_STABLE, HDMIRX_DET_STABLE_TIME_RX_4MS7); /* 4.7 ms to stable */
	EX0 = 0;
	reg_fwr(HDMIRX_DET_CTRL_START, CLKDET_ON); /* detector runs */
	EX0 = ex0;
}

/**
 * hdmirx_clkdet_watch() - choose which change of the count raises the interrupt
 * @what: CLKDET_WATCH_STABLE, CLKDET_WATCH_UNSTABLE or CLKDET_WATCH_NONE
 *
 * The flag of the chosen interrupt is cleared before its enable is set, the other enable
 * is written 0. The STABLE watch clears the unstable flag as well. EX0 is 0
 * while it writes and restored afterwards; the caller sets EX0 = 1 when it re-arms. Context: main.
 */
void hdmirx_clkdet_watch(uint8_t what) BANKED
{
	bool ex0 = EX0;

	if (RX_PORT3) {
		hdmirx3_clkdet_watch(what);
		return;
	}
	EX0 = 0;
	reg_fwr(HDMIRX_DET_CTRL_UNSTABLE_IRQ_EN, CLKDET_OFF);
	reg_fwr(HDMIRX_DET_STABLE_IRQ_STABLE_IRQ_EN, CLKDET_OFF);
	if (what == CLKDET_WATCH_STABLE) {
		/*
		 * a latched unstable flag goes too (belief: after an
		 * unstable interrupt no stable one came in 60 s with the count back at 3654)
		 */
		reg_clear(HDMIRX_DET_CTRL_UNSTABLE_FLAG);
		reg_clear(HDMIRX_DET_STABLE_IRQ_STABLE_FLAG);
		reg_fwr(HDMIRX_DET_STABLE_IRQ_STABLE_IRQ_EN, CLKDET_ON);
	} else if (what == CLKDET_WATCH_UNSTABLE) {
		reg_clear(HDMIRX_DET_CTRL_UNSTABLE_FLAG);
		reg_fwr(HDMIRX_DET_CTRL_UNSTABLE_IRQ_EN, CLKDET_ON);
	}
	EX0 = ex0;
}

/**
 * hdmirx_clkdet_count() - the newest count of the detector
 *
 * Latches the count, then reads its 15 bits, high byte first.
 * Context: main.
 * Return: the count (TMDS clock / 26 984 Hz - 1, lib/tmds_rate; 3654 at 98.63 MHz), 0 = none.
 */
uint16_t hdmirx_clkdet_count(void) BANKED
{
	uint8_t hi;

	if (RX_PORT3)
		return hdmirx3_clkdet_count();
	reg_fwr(HDMIRX_DET_STABLE_LATCH, CLKDET_ON);
	hi = reg_frd(HDMIRX_DET_COUNT_M_COUNT);
	return (uint16_t)((uint16_t)hi << 8) | reg_rd(HDMIRX_DET_COUNT_L_REG);
}

#ifndef HDMIRX_PORT3_COPY /* no lock on the chip with port D3 counts the VCO of the CDR */
/**
 * hdmirx_clkdet_vco_begin() - count the CDR VCO instead of the TMDS clock
 *
 * See seq/rx_clkdet.tsv: three windows per count, stop, source CDR VCO, start. For the VCO
 * band fine tune of the analog-CDR path only (ip/hdmi_rx/phy_rl6492.c), inside the PHY lock while
 * no detector interrupt is armed. hdmirx_clkdet_vco_end() and hdmirx_clkdet_vco_restore() undo
 * it. Context: main.
 */
void hdmirx_clkdet_vco_begin(void) BANKED
{
	bool ex0 = EX0;

	reg_wr_byte(HDMIRX_DET_STABLE, HDMIRX_DET_STABLE_TIME_VCO_3);
	EX0 = 0;
	reg_fwr(HDMIRX_DET_CTRL_START, CLKDET_OFF);
	reg_fwr_name(HDMIRX_DET_CTRL_SOURCE, HDMIRX_DET_CTRL_SOURCE_CDR_VCO);
	reg_fwr(HDMIRX_DET_CTRL_START, CLKDET_ON);
	EX0 = ex0;
}

/**
 * hdmirx_clkdet_vco_count() - the count of the CDR VCO begun by hdmirx_clkdet_vco_begin()
 *
 * See seq/rx_clkdet.tsv: the done bit, then the latched count (same reference and units as
 * hdmirx_clkdet_count()). Context: main.
 * Return: the count, 0 when none is ready.
 */
uint16_t hdmirx_clkdet_vco_count(void) BANKED
{
	if (!reg_frd(HDMIRX_DET_CTRL_DONE))
		return 0u;
	return hdmirx_clkdet_count();
}

/**
 * hdmirx_clkdet_vco_end() - count the TMDS clock again after hdmirx_clkdet_vco_begin()
 *
 * See seq/rx_clkdet.tsv: stop, source TMDS clock, start. Call hdmirx_clkdet_vco_restore()
 * after one TMDS count (at least 300 us). Context: main.
 */
void hdmirx_clkdet_vco_end(void) BANKED
{
	bool ex0 = EX0;

	EX0 = 0;
	reg_fwr(HDMIRX_DET_CTRL_START, CLKDET_OFF);
	reg_fwr_name(HDMIRX_DET_CTRL_SOURCE, HDMIRX_DET_CTRL_SOURCE_TMDS_CLK);
	reg_fwr(HDMIRX_DET_CTRL_START, CLKDET_ON);
	EX0 = ex0;
}

/**
 * hdmirx_clkdet_vco_restore() - detector settings of hdmirx_clkdet_init() again
 *
 * See seq/rx_clkdet.tsv: drops the latched VCO count, stable time of the init, unstable flag
 * cleared (the VCO count may have left the window). The service arms its watch after the lock.
 * Context: main.
 */
void hdmirx_clkdet_vco_restore(void) BANKED
{
	bool ex0 = EX0;

	reg_fwr(HDMIRX_DET_STABLE_LATCH, CLKDET_ON);
	reg_wr_byte(HDMIRX_DET_STABLE, HDMIRX_DET_STABLE_TIME_RX_4MS7);
	EX0 = 0;
	reg_clear(HDMIRX_DET_CTRL_UNSTABLE_FLAG);
	EX0 = ex0;
}
#endif
