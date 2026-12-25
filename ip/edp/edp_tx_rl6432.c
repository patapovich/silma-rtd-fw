// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * eDP transmitter of the RL6432: the verbs that ip/edp/edp_clk.c, edp_phy.c and edp_lt.c hold for
 * the RL6492. STAND-IN: nothing is written, the panel never answers and the PHY check finds every
 * byte wrong. The steps are known from the first images (loader/first_link.c, spec/first.md) and
 * move here when the transmitter of the full firmware is made for that chip (BL-446).
 */
#include "chip_seq.h"
#include "ip/edp/edp.h"
#include "ip/edp/edp_int.h"

#define PHY_ALL_BAD 0xFFu /* every bit of the edptx_phy_check mask */
#define HPD_REC_LEN 4u    /* bytes of edptx_hpd_record_read */

SEQ_CODE const uint8_t seq_tx_off[] = { SEQ_OP_END };

struct seq_ctx XDATA edptx_seq_ctx;

uint8_t edp_gdiclk_xtal(void)
{
	return 0u;
}

void edptx_clk_on(void)
{
}

void edptx_safe_off(void)
{
}

void edp_sysclk_select(void)
{
}

void edp_sysclk_xtal(void)
{
}

void edp_gdiclk_select(void)
{
}

void edptx_pins_init(void)
{
}

void edp_adc_bandgap(void)
{
}

void edptx_cmu_start(void)
{
}

void edp_cmu_wdt(uint8_t on)
{
	(void)on;
}

void edptx_cmu_off(void)
{
}

void edptx_send_idle(void)
{
}

void edptx_aux_hpd_init(void)
{
}

uint8_t edptx_efuse_read(void)
{
	return E_EFUSE;
}

uint8_t edptx_efuse_byte(void)
{
	return 0u;
}

void edptx_aux_opts(void)
{
}

void edptx_phy_on(void)
{
}

uint8_t edptx_phy_check(void)
{
	return PHY_ALL_BAD;
}

uint8_t edptx_hpd(void)
{
	return 0u;
}

uint8_t edptx_hpd_ctrl(void)
{
	return 0u;
}

void edptx_hpd_record_clear(void)
{
}

void edptx_hpd_record_read(uint8_t XDATA *out4)
{
	uint8_t i;

	for (i = 0u; i < HPD_REC_LEN; i++)
		out4[i] = 0u;
}

uint8_t edptx_cmu_status(void)
{
	return 0u;
}

void edptx_set_link(bool enhanced_framing)
{
	(void)enhanced_framing;
}

void edptx_set_drive(uint8_t drive, uint8_t preemph)
{
	(void)drive;
	(void)preemph;
}

void edptx_training_begin(void) BANKED
{
}

void edptx_send_tps1(bool ssc)
{
	(void)ssc;
}

void edptx_send_tps2(void)
{
}

void edptx_scrambler_on(bool assr)
{
	(void)assr;
}

void edptx_training_off(void)
{
}
