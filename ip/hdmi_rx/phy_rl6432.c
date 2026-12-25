// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Receiver PHY, RL6432 variant. STAND-IN: no verb writes a register, the lock step fails and the
 * terminations stay off. The PHY of this chip differs from that of the RL6492; its steps are known
 * from the first images (loader/first_rxphy.c, spec/first.md) and move here when the receiver of
 * the full firmware is made for it (BL-447).
 */
#include "ip/hdmi_rx/phy.h"

void hdmirx_phy_init(void)
{
}

void hdmirx_phy_term(bool on)
{
	(void)on;
}

void hdmirx_phy_lock_begin(uint8_t band, uint16_t tmds_count)
{
	(void)band;
	(void)tmds_count;
}

bool hdmirx_phy_on_analog(void)
{
	return false;
}

uint8_t hdmirx_phy_cdr_path(void)
{
	return 0u;
}

uint8_t hdmirx_phy_lock_step(void)
{
	return STEP_FAIL;
}

uint8_t hdmirx_phy_readapt_step(void)
{
	return STEP_FAIL;
}

void hdmirx_phy_retrig_begin(const struct rxphy_knobs XDATA *k, uint8_t flags) BANKED
{
	(void)k;
	(void)flags;
}

uint8_t hdmirx_phy_retrig_cell(uint8_t cell, uint8_t flags) BANKED
{
	(void)cell;
	(void)flags;
	return STEP_FAIL;
}

uint8_t hdmirx_phy_retrig_step(void) BANKED
{
	return STEP_FAIL;
}

uint8_t hdmirx_phy_error(void)
{
	return E_PHY;
}

void hdmirx_phy_errors_on(bool on)
{
	(void)on;
}

void hdmirx_phy_errors(uint16_t XDATA *lane)
{
	uint8_t i;

	for (i = 0u; i < HDMIRX_PHY_ERR_WORDS; i++)
		lane[i] = 0u;
}
