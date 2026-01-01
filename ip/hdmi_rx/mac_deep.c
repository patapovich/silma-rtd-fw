// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Deep colour path of the HDMI receiver (seq/rx_deep.tsv, design:hdmi-deep). The MAC unpacks
 * 10 or 12 bits per component on a path of its own, which needs the pixel clock: the PLL of the
 * stream clock generator makes it from the TMDS clock (lib/deep_clk.h). A DP stream uses the same
 * generator (ip/dp_rx/dp_stream.c): the one that has the shared receive path owns it, so the caller
 * starts it only on a path of the HDMI input's. Code bank 7, with the port functions
 * of the audio side (ip/hdmi_rx/mac_audio_port.h).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/dp_rx/sclk_pll.h"
#include "ip/hdmi_rx/mac_audio_port.h"
#include "ip/hdmi_rx/mac_deep.h"
#include "lib/deep_clk.h"

#define DEEP_OFF 0u
#define DEEP_ON  1u

/* default VCO level; phase swallow and frequency tuning are on with it */
#define VCO_LEVEL 2u

/* sub-steps of the start (numbering) */
#define STEP_OFF     0u /* 8-bit path, PLL down */
#define STEP_COMPARE 1u
#define STEP_LATCH   2u
#define STEP_USE     3u
#define STEP_LOOK    4u
#define STEP_RUN     5u /* the clock fits the stream */

/*
 * looks at the phase error flag before the PLL starts anew, and starts: at 5 ms a step
 * about 0.4 s in all. The factory looks every 2 ms for 0.2 s and starts anew without an end
 */
#define LOOKS_MAX  20u
#define STARTS_MAX 3u

static struct {
	uint8_t step; /* STEP_* */
	uint8_t looks;
	uint8_t starts;
	uint8_t flags; /* HDMIRX_P_DEEP_FLAGS at the last look */
} XDATA deep;

/* the PLL set up from deep_clk, powered, before its calibration */
static void pll_start(void)
{
	reg_fwr(DPRX_MAC_RESET_SCLKG_RESET, DEEP_ON);
	reg_fwr(DPRX_MAC_RESET_SCLKG_RESET, DEEP_OFF);
	reg_wr_byte(DPRX_SCLK_PLL_PWR, reg_fval(DPRX_SCLK_PLL_PWR_REG_DPLL_PWDN, DEEP_ON));
	/* a fixed ratio: no tracking of syncs or of M / N */
	reg_upd(DPRX_SCLK_TRACK_CTRL_REG,
		DPRX_SCLK_TRACK_CTRL_SCLKG_MN_EN_MASK | DPRX_SCLK_TRACK_CTRL_SCLKG_VS_EN_MASK,
		REG_FIELDS_OFF);
	sclk_pll_filter(REG_FIELDS_OFF);
	reg_wr_byte(DPRX_SCLK_PLL_WD, reg_fval(DPRX_SCLK_PLL_WD_REG_DPLL_VCOMD, VCO_LEVEL) |
					      reg_fval(DPRX_SCLK_PLL_WD_REG_DPLL_RESERVE, DEEP_ON) |
					      reg_fval(DPRX_SCLK_PLL_WD_REG_DPLL_STOP, DEEP_ON));
	sclk_pll_load(&deep_clk.pll, deep_clk.n,
		      reg_fval(DPRX_SCLK_CTRL_SCLKG_PLL_IN_SEL, SCLK_IN_TMDS));
	reg_fwr(DPRX_SCLK_PLL_CAL_REG_DPLL_VCORSTB, DEEP_OFF);
	reg_wr_byte(DPRX_SCLK_PLL_PWR, REG_FIELDS_OFF);
	deep.step = STEP_COMPARE;
	deep.looks = LOOKS_MAX;
}

static void flags_clear(void)
{
	PORT_UPD(HDMIRX_P_DEEP_FLAGS,
		 HDMIRX_P_DEEP_FLAGS_CLR_PHASE_FLAG_MASK | HDMIRX_P_DEEP_FLAGS_CLR_FIFO_FLAG_MASK,
		 HDMIRX_P_DEEP_FLAGS_CLR_PHASE_FLAG_MASK | HDMIRX_P_DEEP_FLAGS_CLR_FIFO_FLAG_MASK);
}

/* the phase error flag, cleared at the look before; a set one: look again, then start anew */
static uint8_t phase_look(void)
{
	deep.flags = PORT_RD(HDMIRX_P_DEEP_FLAGS);
	if ((deep.flags & HDMIRX_P_DEEP_FLAGS_DPC_PHASE_ERR_FLAG_MASK) == 0u) {
		deep.step = STEP_RUN;
		return HDMIRX_DEEP_OK;
	}
	flags_clear();
	deep.looks--;
	if (deep.looks == 0u) {
		deep.starts--;
		if (deep.starts == 0u)
			return HDMIRX_DEEP_FAIL;
		pll_start();
	}
	return HDMIRX_DEEP_BUSY;
}

uint8_t hdmirx_deep_step(uint16_t rate_100khz, uint8_t bpc) BANKED
{
	/* no switch: gate_xbank takes its jump table in this bank for an indirect call */
	if (deep.step == STEP_OFF) {
		if (deep_clk_plan(rate_100khz, bpc) == 0u)
			return HDMIRX_DEEP_FAIL;
		PORT_UPD(HDMIRX_P_DEEP_SET0, HDMIRX_P_DEEP_SET0_DPC_EN_MASK,
			 reg_fval(HDMIRX_P_DEEP_SET0_DPC_EN, DEEP_ON));
		deep.starts = STARTS_MAX;
		pll_start();
		return HDMIRX_DEEP_BUSY;
	}
	if (deep.step == STEP_COMPARE) {
		reg_fwr(DPRX_SCLK_PLL_PWR_REG_DPLL_CMPEN, DEEP_ON);
	} else if (deep.step == STEP_LATCH) {
		reg_fwr(DPRX_SCLK_PLL_PWR_REG_DPLL_CALLCH, DEEP_ON);
	} else if (deep.step == STEP_USE) {
		sclk_pll_cal(deep_clk.pll.m, SCLK_PUMP_TMDS);
		flags_clear();
	} else if (deep.step == STEP_LOOK) {
		return phase_look();
	} else {
		return deep.step == STEP_RUN ? HDMIRX_DEEP_OK : HDMIRX_DEEP_FAIL;
	}
	deep.step++;
	return HDMIRX_DEEP_BUSY;
}

void hdmirx_deep_on(void) BANKED
{
	reg_fwr(HDMIRX_DEEP_CTRL_DPC_BYPASS_DIS, DEEP_ON);
}

void hdmirx_deep_off(void) BANKED
{
	if (deep.step == STEP_OFF)
		return;
	deep.step = STEP_OFF;
	reg_fwr(HDMIRX_DEEP_CTRL_DPC_BYPASS_DIS, DEEP_OFF);
	/* a DP stream may have the generator by now, with the link clock as its input */
	if (reg_frd(DPRX_SCLK_CTRL_SCLKG_PLL_IN_SEL) != SCLK_IN_TMDS)
		return;
	reg_wr_byte(DPRX_SCLK_PLL_PWR, reg_fval(DPRX_SCLK_PLL_PWR_REG_DPLL_PWDN, DEEP_ON));
}
