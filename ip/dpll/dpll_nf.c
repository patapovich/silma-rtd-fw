// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display PLL with an N.F feedback code (seq/display_freerun.tsv steps 34-47,
 * seq/dpll_plan.tsv).
 *
 * The N.F code of a clock comes from lib/disp_plan (disp_dpll_nf); the module keeps the code it
 * wrote and the analog codes in its state struct (the tune math reads the code, dpll_trim moves
 * it); the code counts only after a dpll_set_khz_step() STEP_DONE and is cleared at power off.
 * dpll_power(true) writes the panel profile's analog bytes; dpll_set_khz_step() rewrites only
 * the analog fields whose code differs for the new clock (ip/dpll/dpll_fit.c, panel fit rows), in
 * place with the DPLL powered (the post divider, charge pump and PI current rows of
 * seq/dpll_plan.tsv): the boot clock writes nothing extra, the N30 plans change only
 * the post divider (p 0 -> 1; icp 3 and ipi 1 stay, D0 38).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/delay.h"
#include "chip/chip.h"
#include "ip/dpll/dpll.h"
#include "ip/dpll/dpll_fit.h"
#include "lib/disp_plan.h"
#include "lib/records.h"
#include "lib/panel.h"

/*
 * settle minimum '>= 150 us' (seq/display_freerun.tsv step 42; a conservative busy
 * wait; with it the DPLL code read back right at four plans)
 */
#define DPLL_SETTLE_US 150u

/*
 * N.F code bit positions of the register bytes: the field widths below each byte
 * (seq/dpll_plan.tsv steps 9-12)
 */
#define NF3_POS DTG_DPLL_NF4_F0_WIDTH
#define NF2_POS (NF3_POS + DTG_DPLL_NF3_F1_WIDTH)
#define NHI_POS (NF2_POS + DTG_DPLL_NF2_NF_WIDTH)
/* the largest code the four register bytes hold (NHI is the top field) */
#define NF_CODE_MAX ((1UL << (NHI_POS + DTG_DPLL_NF1_NHI_WIDTH)) - 1u)
/* kHz above this wrap in Hz (32 bits); disp_dpll_nf refuses far lower clocks anyway */
#define DPLL_KHZ_MAX (CHIP_DPLL_VCO_MAX_HZ / HZ_PER_KHZ)

static struct {
	uint32_t code; /* N.F register code written last (N.F - CHIP_DPLL_NF_BASE) */
	uint8_t post;  /* post divider exponent of the analog settings (DTG_DPLL_DIV_POST_DIV) */
	uint8_t icp;   /* charge pump code in DTG_DPLL_CP_CP_CURRENT */
	uint8_t ipi;   /* PI current code in DTG_DPLL_BIAS_PI_CURRENT */
	bool powered;  /* dpll_power(true) ran: @post is the analog setting */
	bool code_set; /* @code is in the registers (dpll_set_khz_step() STEP_DONE) */
} XDATA dpll;

/*
 * nf_write() - write dpll.code: three low bytes, then the top bits with apply
 * (seq/display_freerun.tsv steps 43-46, seq/dpll_plan.tsv steps 9-12 and
 * 16-19; the apply takes the four bytes at once, bits 6:5 kept). No wait for the code after it: the
 * live code is the new one at the first look, for one code step and for 5 %.
 */
static void nf_write(void)
{
	reg_fwr_rt(DTG_DPLL_NF2_NF, (uint8_t)(dpll.code >> NF2_POS));
	reg_fwr_rt(DTG_DPLL_NF3_F1, (uint8_t)(dpll.code >> NF3_POS));
	reg_fwr_rt(DTG_DPLL_NF4_F0, (uint8_t)dpll.code);
	reg_upd(DTG_DPLL_NF1_REG, DTG_DPLL_NF1_APPLY_MASK | DTG_DPLL_NF1_NHI_MASK,
		DTG_DPLL_NF1_APPLY_MASK |
			reg_fval_rt(DTG_DPLL_NF1_NHI, (uint8_t)(dpll.code >> NHI_POS)));
}

/* power down or up, see seq/display_freerun.tsv steps 34-42 */
void dpll_power(bool on) BANKED
{
	if (!on) {
		/* crystal reference, fixed /2 kept */
		reg_upd(DTG_DPLL_CLK_REG, DTG_DPLL_CLK_BYPASS2_MASK | DTG_DPLL_CLK_REF_MASK,
			DTG_DPLL_CLK_BYPASS2_OFF | DTG_DPLL_CLK_REF_XTAL);
		/* LDO off */
		reg_upd(DTG_DPLL_BIAS_REG, DTG_DPLL_BIAS_LDO_EN_MASK, DTG_DPLL_BIAS_LDO_EN_OFF);
		/* power down */
		reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PD_MASK, DTG_DPLL_PWR_PD_DOWN);
		dpll.code = 0u;
		dpll.post = 0u;
		dpll.powered = false;
		dpll.code_set = false;
		return;
	}
	/* post divider, pre-divider flag, VCO band (panel profile) */
	reg_upd(DTG_DPLL_DIV_REG, DTG_DPLL_DIV_DIV_MASK, panel.dpll_div);
	dpll.post = REG_VGET(DTG_DPLL_DIV_POST_DIV, panel.dpll_div);
	dpll.icp = REG_VGET(DTG_DPLL_CP_CP_CURRENT, panel.dpll_cp);
	dpll.ipi = REG_VGET(DTG_DPLL_BIAS_PI_CURRENT, panel.dpll_bias);
	/* charge pump current and loop filter (panel profile) */
	reg_wr(DTG_DPLL_CP_REG, panel.dpll_cp);
	/* PI current, LDO voltage, PI bypass (panel profile) */
	reg_upd(DTG_DPLL_BIAS_REG,
		DTG_DPLL_BIAS_PI_BYPASS_MASK | DTG_DPLL_BIAS_PI_CURRENT_MASK |
			DTG_DPLL_BIAS_LDO_VOLT_MASK,
		panel.dpll_bias);
	/* power on */
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PD_MASK, DTG_DPLL_PWR_PD_RUN);
	/* LDO on */
	reg_upd(DTG_DPLL_BIAS_REG, DTG_DPLL_BIAS_LDO_EN_MASK, DTG_DPLL_BIAS_LDO_EN_ON);
	/* DPLL settle before the code */
	hal_delay_us(DPLL_SETTLE_US);
	dpll.powered = true;
}

/*
 * analog_write() - charge pump and PI current of a new clock where they differ from the ones
 * written (seq/dpll_plan.tsv steps 7, 8; the DPLL stays powered).
 */
static void analog_write(uint8_t icp, uint8_t ipi)
{
	if (icp != dpll.icp) {
		reg_fwr_rt(DTG_DPLL_CP_CP_CURRENT, icp);
		dpll.icp = icp;
	}
	if (ipi != dpll.ipi) {
		reg_fwr_rt(DTG_DPLL_BIAS_PI_CURRENT, ipi);
		dpll.ipi = ipi;
	}
}

/*
 * set the clock, see seq/display_freerun.tsv steps 43-47
 * and seq/dpll_plan.tsv steps 3-12
 */
uint8_t dpll_set_khz_step(uint32_t khz) BANKED
{
	uint8_t post;
	uint8_t icp;
	uint8_t ipi;
	uint32_t code;

	if (!dpll.powered || khz > DPLL_KHZ_MAX)
		return STEP_FAIL;
	/* post divider and code */
	if (disp_dpll_nf(khz * HZ_PER_KHZ, &post, &code) != E_OK)
		return STEP_FAIL;
	/* a clock below the VCO range wraps the code far above the top */
	if (code > NF_CODE_MAX)
		return STEP_FAIL;
	/* the state changes only with the registers: a refused clock leaves both as they were */
	dpll_fit_codes(khz, post, &icp, &ipi);
	analog_write(icp, ipi);
	dpll.code = code;
	dpll.code_set = true;
	/*
	 * Nothing gates the display clock here, and the apply takes the post divider at once, the
	 * PLL (300 to 600 MHz) only as it settles. So the code goes ahead of a smaller divider:
	 * no clock on the way is above the faster of the old and the new one
	 */
	if (post < dpll.post) {
		nf_write();
		hal_delay_us(DPLL_SETTLE_US);
	}
	if (post != dpll.post) {
		reg_fwr_rt(DTG_DPLL_DIV_POST_DIV, post);
		dpll.post = post;
	}
	nf_write();
	/* spread off */
	reg_wr_byte(DTG_DPLL_SSC, DTG_DPLL_SSC_BYTE_OFF);
	return STEP_DONE;
}

/* the code moves, see seq/dpll_plan.tsv steps 16-19 */
void dpll_trim(int16_t steps) BANKED
{
	uint32_t code;

	if (!dpll.code_set)
		return;
	/* one apply; signed add of the two's complement steps */
	code = dpll.code + (uint32_t)(int32_t)steps;
	/* below 0 wraps far above the top: one check refuses both ends */
	if (code > NF_CODE_MAX)
		return;
	dpll.code = code;
	nf_write();
}

/* the clock stops and comes back with the same code, see seq/dpll_plan.tsv steps 20-27 */
void dpll_sleep(void) BANKED
{
	/* LDO off, then power down: the divider, charge pump and code registers keep their values
	 */
	reg_upd(DTG_DPLL_BIAS_REG, DTG_DPLL_BIAS_LDO_EN_MASK, DTG_DPLL_BIAS_LDO_EN_OFF);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PD_MASK, DTG_DPLL_PWR_PD_DOWN);
}

bool dpll_wake(void) BANKED
{
	if (!dpll.code_set)
		return false;
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PD_MASK, DTG_DPLL_PWR_PD_RUN);
	reg_upd(DTG_DPLL_BIAS_REG, DTG_DPLL_BIAS_LDO_EN_MASK, DTG_DPLL_BIAS_LDO_EN_ON);
	hal_delay_us(DPLL_SETTLE_US);
	nf_write(); /* the code applied again, as after a power-on */
	return true;
}

uint32_t dpll_code(void) BANKED
{
	return dpll.code;
}

bool dpll_is_on(void) BANKED
{
	return reg_ftest(DTG_DPLL_PWR_PD) == DTG_DPLL_PWR_PD_RUN;
}
