// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Deep colour path of the HDMI receiver (spec/seq/rx_deep.tsv, design:hdmi-deep). The MAC unpacks
 * 10 or 12 bits per component on a path of its own, which needs the pixel clock: the PLL of the
 * stream clock generator makes it from the TMDS clock (lib/deep_clk.h). A DP stream uses the same
 * generator (ip/dp_rx/dp_stream.c), so no image links both. Code bank 7, with the port functions
 * of the audio side (ip/hdmi_rx/mac_audio_port.h).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/mac_audio_port.h"
#include "ip/hdmi_rx/mac_deep.h"
#include "lib/deep_clk.h"

#define DEEP_OFF 0u
#define DEEP_ON  1u

/* PLL input = the TMDS clock; a write with the load bit loads the PLL's codes */
#define SCLK_IN_TMDS 2u
/* default VCO level; phase swallow and frequency tuning are on with it */
#define VCO_LEVEL 2u
/* loop filter codes; the charge pump code comes from the calibration */
#define LOOP_RS 3u
#define LOOP_CS 3u
/* the PLL's codes hold M and N less 2 */
#define CODE_LESS 2u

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
	uint8_t cal;   /* the VCO code the calibration found */
	uint8_t flags; /* HDMIRX_P_DEEP_FLAGS at the last look */
	struct deep_clk clk;
} XDATA deep;

static void loop_filter(uint8_t pump)
{
	reg_wr(DPRX_SCLK_PLL_LOOP_REG,
	       (uint8_t)(reg_fval(DPRX_SCLK_PLL_LOOP_REG_DPLL_RS, LOOP_RS) |
			 reg_fval(DPRX_SCLK_PLL_LOOP_REG_DPLL_CS, LOOP_CS) | pump));
}

/* the PLL set up from deep.clk, powered, before its calibration */
static void pll_start(void)
{
	reg_fwr(DPRX_MAC_RESET_SCLKG_RESET, DEEP_ON);
	reg_fwr(DPRX_MAC_RESET_SCLKG_RESET, DEEP_OFF);
	reg_wr_byte(DPRX_SCLK_PLL_PWR, reg_fval(DPRX_SCLK_PLL_PWR_REG_DPLL_PWDN, DEEP_ON));
	/* a fixed ratio: no tracking of syncs or of M / N */
	reg_upd(DPRX_SCLK_TRACK_CTRL_REG,
		DPRX_SCLK_TRACK_CTRL_SCLKG_MN_EN_MASK | DPRX_SCLK_TRACK_CTRL_SCLKG_VS_EN_MASK,
		REG_FIELDS_OFF);
	loop_filter(REG_FIELDS_OFF);
	reg_wr_byte(DPRX_SCLK_PLL_WD, reg_fval(DPRX_SCLK_PLL_WD_REG_DPLL_VCOMD, VCO_LEVEL) |
					      reg_fval(DPRX_SCLK_PLL_WD_REG_DPLL_RESERVE, DEEP_ON) |
					      reg_fval(DPRX_SCLK_PLL_WD_REG_DPLL_STOP, DEEP_ON));
	reg_wr(DPRX_SCLK_PLL_DIVS_REG, deep.clk.s);
	reg_wr_byte(DPRX_SCLK_OFFS_LO, REG_FIELDS_OFF);
	reg_wr_byte(DPRX_SCLK_OFFS_MID, REG_FIELDS_OFF);
	reg_wr_byte(DPRX_SCLK_OFFS_HI, REG_FIELDS_OFF);
	reg_wr_byte(DPRX_SCLK_SDM, reg_fval(DPRX_SCLK_SDM_SDM_EN, DEEP_ON));
	reg_wr_byte(DPRX_SCLK_CTRL, reg_fval(DPRX_SCLK_CTRL_SCLKG_PLL_IN_SEL, SCLK_IN_TMDS));
	reg_wr(DPRX_SCLK_PLL_M_REG, (uint8_t)(deep.clk.m - CODE_LESS));
	reg_wr(DPRX_SCLK_PLL_N_REG, (uint8_t)(deep.clk.n - CODE_LESS));
	reg_wr_byte(DPRX_SCLK_OFFS_HI, reg_fval(DPRX_SCLK_OFFS_HI_SCLKG_LD_D_CODE, DEEP_ON));
	reg_wr_byte(DPRX_SCLK_CTRL, reg_fval(DPRX_SCLK_CTRL_SCLKG_PLL_IN_SEL, SCLK_IN_TMDS) |
					    reg_fval(DPRX_SCLK_CTRL_SCLKG_DBUF, DEEP_ON));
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

bool hdmirx_deep_begin(uint16_t rate_100khz, uint8_t bpc) BANKED
{
	if (!deep_clk_plan(rate_100khz, bpc, &deep.clk))
		return false;
	PORT_UPD(HDMIRX_P_DEEP_SET0, HDMIRX_P_DEEP_SET0_DPC_EN_MASK,
		 reg_fval(HDMIRX_P_DEEP_SET0_DPC_EN, DEEP_ON));
	deep.starts = STARTS_MAX;
	pll_start();
	return true;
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

uint8_t hdmirx_deep_step(void) BANKED
{
	/* no switch: gate_xbank takes its jump table in this bank for an indirect call */
	if (deep.step == STEP_COMPARE) {
		reg_fwr(DPRX_SCLK_PLL_PWR_REG_DPLL_CMPEN, DEEP_ON);
	} else if (deep.step == STEP_LATCH) {
		reg_fwr(DPRX_SCLK_PLL_PWR_REG_DPLL_CALLCH, DEEP_ON);
	} else if (deep.step == STEP_USE) {
		reg_fwr(DPRX_SCLK_PLL_PWR_REG_DPLL_CALSW, DEEP_ON);
		deep.cal = reg_frd(DPRX_SCLK_PLL_CAL_REG_DPLL_CAL);
		loop_filter(deep_clk_pump(deep.clk.m, deep.cal));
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
	reg_wr_byte(DPRX_SCLK_PLL_PWR, reg_fval(DPRX_SCLK_PLL_PWR_REG_DPLL_PWDN, DEEP_ON));
}
