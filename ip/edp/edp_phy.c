// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * eDP transmitter PHY: AUX / HPD set-up and efuse drive byte, PHY on and
 * check, HPD state and record, CMU status.
 *
 * Register sequences: spec/seq/dptx_init.tsv and spec/seq/panel_on.tsv.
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
 * Efuse read done (spec/seq/dptx_init.tsv step 29, spec/edp/edp_phy.md): wait >= 10 us
 * after the read start (of that row), then poll the done bit up to 1 ms: one kernel tick,
 * the busy wait
 * stays inside one tick (first-tick). A timeout is status 3 of that row, the AUX status
 * code.
 */
#define EFUSE_WAIT_US 10u
#define EFUSE_POLL_US K_TICK_US
#define EFUSE_POLLS   (EFUSE_POLL_US / HAL_DELAY_STEP_US) /* poll-count */
/* the pad power bits the PHY power-on turns on (bias, port A, port B, CMU) */
#define PAD_PWR_A04_MASK                                             \
	(EDPTX_PAD_PWR_BIAS_EN_MASK | EDPTX_PAD_PWR_PORTA_PWR_MASK | \
	 EDPTX_PAD_PWR_PORTB_PWR_MASK | EDPTX_PAD_PWR_CMU_PWR_MASK)
#define PAD_PWR_A04_ON                                                                        \
	(EDPTX_PAD_PWR_BIAS_EN_ON | EDPTX_PAD_PWR_PORTA_PWR_ON | EDPTX_PAD_PWR_PORTB_PWR_ON | \
	 EDPTX_PAD_PWR_CMU_PWR_ON)
#define CMU_MODE_A04_MASK (EDPTX_CMU_MODE_LDO_EN_MASK | EDPTX_CMU_MODE_DP_MODE_MASK)
#define CMU_MODE_A04_ON   (EDPTX_CMU_MODE_LDO_EN_ON | EDPTX_CMU_MODE_DP_MODE_ON)

/* ---- AUX / HPD set-up and efuse */
/**
 * edptx_aux_hpd_init() - AUX, HPD detection, small FIFO, arbiter
 *
 * See spec/seq/dptx_init.tsv steps 2-24.
 *
 * Context: main.
 */
void edptx_aux_hpd_init(void)
{
	(void)seq_play(seq_aux_phy, &edptx_seq_ctx); /* AUX off, AUX PHY and timing */
	/* firmware handle mode, no address-only, no ALPM; start untouched */
	reg_upd(EDPTX_AUX_TRAN_REG,
		EDPTX_AUX_TRAN_ADDRONLY_MASK | EDPTX_AUX_TRAN_ALPM_MASK |
			EDPTX_AUX_TRAN_FWMODE_MASK,
		EDPTX_AUX_TRAN_ADDRONLY_OFF | EDPTX_AUX_TRAN_ALPM_OFF | EDPTX_AUX_TRAN_FWMODE_ON);
	(void)seq_play(seq_aux_hpd, &edptx_seq_ctx); /* AUX and HPD detection on */
	/* clear HPD events */
	reg_wr(EDPTX_HPD_EVENT_REG, EDPTX_HPD_EVENT_IRQ_CLEAR_ALL);
	(void)seq_play(seq_hpd_on, &edptx_seq_ctx); /* no HPD interrupt, FIFO, arbiter */
}

static uint8_t XDATA efuse_drive;

/**
 * edptx_efuse_byte() - the efuse byte of the last edptx_efuse_read()
 *
 * See spec/seq/dptx_init.tsv step 30.
 *
 * Return: the byte read, 0 when the read did not finish.
 * Context: main.
 */
uint8_t edptx_efuse_byte(void)
{
	return efuse_drive;
}

/**
 * edptx_efuse_read() - read the drive efuse byte
 *
 * See spec/seq/dptx_init.tsv steps 25-32.
 *
 * Return: E_OK, or AUX_REPLY_TIMEOUT when no done came in 1 ms. AUX_REPLY_TIMEOUT is the
 * AUX status code of ip/edp/aux.h, not an E_* code of lib/records.h; the map
 * to an E_* code changes bytes and is left for the layer work.
 * Context: main.
 */
uint8_t edptx_efuse_read(void)
{
	uint8_t i;
	uint8_t err = AUX_REPLY_TIMEOUT;

	efuse_drive = 0u;

	/* efuse clock on */
	reg_upd(SYS_EFUSE_CTRL_REG, SYS_EFUSE_CTRL_CLKOFF_MASK, SYS_EFUSE_CTRL_CLKOFF_RUN);
	/* address type 1 */
	reg_upd(SYS_EFUSE_TYPE_REG, SYS_EFUSE_TYPE_TYPE_MASK, SYS_EFUSE_TYPE_TYPE_TYPE1);
	/* the drive byte (efuse address - 0xA6) */
	reg_wr(SYS_EFUSE_ADDR_REG, SYS_EFUSE_ADDR_ADDR_DRIVE_BYTE);
	/* read, 16 bytes; program never */
	reg_upd(SYS_EFUSE_CTRL_REG,
		SYS_EFUSE_CTRL_PGM_MASK | SYS_EFUSE_CTRL_RD_MASK | SYS_EFUSE_CTRL_RDSEL_MASK,
		SYS_EFUSE_CTRL_PGM_OFF | SYS_EFUSE_CTRL_RD_START | SYS_EFUSE_CTRL_RDSEL_BYTES16);
	hal_delay_us(EFUSE_WAIT_US); /* then the done poll */
	for (i = 0u; i < EFUSE_POLLS; i++) {
		if ((reg_rd(SYS_EFUSE_CTRL_REG) & SYS_EFUSE_CTRL_RD_MASK) == 0u) {
			err = E_OK;
			break;
		}
		hal_delay_us(HAL_DELAY_STEP_US);
	}
	if (err == E_OK)
		efuse_drive = reg_rd(SYS_EFUSE_DATA_REG);
	/* address type 0 */
	reg_upd(SYS_EFUSE_TYPE_REG, SYS_EFUSE_TYPE_TYPE_MASK, SYS_EFUSE_TYPE_TYPE_TYPE0);
	/* efuse clock off */
	reg_upd(SYS_EFUSE_CTRL_REG, SYS_EFUSE_CTRL_CLKOFF_MASK, SYS_EFUSE_CTRL_CLKOFF_STOP);
	return err;
}

/**
 * edptx_aux_opts() - AUX FIFO options, AUX interrupt enables off
 *
 * See spec/seq/dptx_init.tsv steps 34-35.
 *
 * Context: main.
 */
void edptx_aux_opts(void)
{
	/* AUX FIFO options, no AUX interrupt */
	(void)seq_play(seq_aux_end, &edptx_seq_ctx);
}

/* ---- PHY on */
/**
 * edptx_phy_on() - PHY power, lanes and termination on
 *
 * See spec/seq/panel_on.tsv steps 5-22.
 *
 * Context: main.
 */
void edptx_phy_on(void)
{
	/* output type eDP (bits 7:3 kept) */
	reg_upd(EDPTX_OUT_TYPE_REG, EDPTX_OUT_TYPE_TYPE_MASK, EDPTX_OUT_TYPE_TYPE_EDP);
	/*
	 * scrambler seed 0xFFFF and 8-bit interface, common mode 1.000 V, lane currents,
	 * port A weak pull-down off, bias and port A power, transmitter LDO on, transmitter clock
	 * on, CMU power (already on), digital PHY out of reset, lanes 0-3 on, termination, lane
	 * delays 0/2/4/6
	 */
	(void)seq_play(seq_tx_phy_on, &edptx_seq_ctx);
}

/**
 * edptx_phy_check() - read back the PHY set-up
 *
 * See spec/seq/panel_on.tsv step 24.
 *
 * Return: mask of EDPTX_PHY_BAD_* bits of the registers that differ (0 = all as written).
 * Context: main.
 */
uint8_t edptx_phy_check(void)
{
	uint8_t bad = 0u;

	if ((reg_rd(EDPTX_OUT_TYPE_REG) & EDPTX_OUT_TYPE_TYPE_MASK) != EDPTX_OUT_TYPE_TYPE_EDP)
		bad |= EDPTX_PHY_BAD_TYPE;
	if ((reg_rd(EDPTX_PAD_PWR_REG) & PAD_PWR_A04_MASK) != PAD_PWR_A04_ON)
		bad |= EDPTX_PHY_BAD_PWR;
	if ((reg_rd(EDPTX_CMU_MODE_REG) & CMU_MODE_A04_MASK) != CMU_MODE_A04_ON)
		bad |= EDPTX_PHY_BAD_CMU;
	if ((reg_rd(CLK_DCLK_GATE2_REG) & CLK_DCLK_GATE2_EDPCLK_MASK) == 0u)
		bad |= EDPTX_PHY_BAD_CLK;
	if ((reg_rd(EDPTX_PHYRST_REG) & EDPTX_PHYRST_RSTN_MASK) == 0u)
		bad |= EDPTX_PHY_BAD_RST;
	if ((reg_rd(EDPTX_LANES_REG) & EDPTX_LANES_LANES_MASK) != EDPTX_LANES_LANES_ALL)
		bad |= EDPTX_PHY_BAD_LANES;
	if (reg_rd(EDPTX_DBLCUR_REG) != EDPTX_DBLCUR_BYTE_ALL_2X)
		bad |= EDPTX_PHY_BAD_DBLCUR;
	if (reg_rd(EDPTX_Z0A_REG) != EDPTX_Z0A_Z0_TERM_NOMINAL ||
	    reg_rd(EDPTX_Z0B_REG) != EDPTX_Z0B_Z0_TERM_NOMINAL)
		bad |= EDPTX_PHY_BAD_Z0;
	return bad;
}

/**
 * edptx_hpd() - the debounced HPD level
 *
 * Return: 1 when HPD is high, else 0.
 * Context: main.
 */
uint8_t edptx_hpd(void)
{
	return ((reg_rd(EDPTX_HPD_CTRL_REG) & EDPTX_HPD_CTRL_LEVEL_MASK) != 0u) ? 1u : 0u;
}

/**
 * edptx_hpd_ctrl() - the HPD control byte
 *
 * See spec/seq/panel_on.tsv step 2c.
 *
 * Return: the byte; its level bit is the debounced HPD level.
 * Context: main.
 */
uint8_t edptx_hpd_ctrl(void)
{
	return reg_rd(EDPTX_HPD_CTRL_REG);
}

/**
 * edptx_hpd_record_read() - read the HPD and AUX PHY event record
 * @out4: 4 bytes: HPD events, the two long-pulse bytes, AUX PHY flags
 *
 * See spec/seq/link_training.tsv step 2a (R3.HPD): what happened from VCC on to the end
 * of the first 0x600 transaction
 * (information only).
 *
 * Context: main.
 */
void edptx_hpd_record_read(uint8_t XDATA *out4)
{
	out4[0] = reg_rd(EDPTX_HPD_EVENT_REG);
	out4[1] = reg_rd(EDPTX_HPD_LONG_HI_REG);
	out4[2] = reg_rd(EDPTX_HPD_LONG_LO_REG);
	out4[3] = reg_rd(EDPTX_AUX_PHYINT_REG);
}

/**
 * edptx_hpd_record_clear() - clear the HPD and AUX PHY event flags (R3.HPD): the event flags of
 * this bring-up start
 *
 * See spec/seq/panel_on.tsv steps 2d-2f.
 * clean; bit 7 of each byte is written 0.
 *
 * Context: main.
 */
void edptx_hpd_record_clear(void)
{
	/* HPD event flags 7:1 */
	reg_wr(EDPTX_HPD_EVENT_REG, EDPTX_HPD_EVENT_IRQ_CLEAR_ALL);
	/* AUX PHY toggle flag */
	reg_wr(EDPTX_AUX_PHYINT_REG, EDPTX_AUX_PHYINT_EN_OFF | EDPTX_AUX_PHYINT_TOGGLE_CLEAR);
	/* AUX PHY receive error flags */
	reg_wr(EDPTX_AUX_RXERR_REG, EDPTX_AUX_RXERR_SE_OFF | EDPTX_AUX_RXERR_FLAGS_CLEAR_ALL);
}

/**
 * edptx_cmu_status() - the CMU status byte
 *
 * See spec/seq/dptx_cmu.tsv step 20 and spec/seq/panel_on.tsv step 23b.
 *
 * Return: the byte; its top bit is 1 when the link clock is ready.
 * Context: main.
 */
uint8_t edptx_cmu_status(void)
{
	return reg_rd(EDPTX_CMU_WDOG_REG);
}
