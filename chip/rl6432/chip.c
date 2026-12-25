// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Glue of the RL6432 (chip/chip.h). STAND-IN: the power groups of the HDMI receiver stay off, their
 * power-up fails, and no scaler interrupt is routed. The receiver service goes no further then, so
 * INT0 stays off: with the groups up it would be on before anything routes its sources. The orders
 * are known from the first images (loader/first_rxmac.c and loader/first_rxirq.c, spec/first.md);
 * they move here together, with the receiver of this chip (BL-447).
 */
#include "chip/chip.h"

uint8_t chip_pwr_up_step(uint8_t group)
{
	(void)group;
	return STEP_FAIL;
}

uint8_t chip_pwr_error(void)
{
	return E_PWR;
}

void chip_pwr_down(uint8_t group)
{
	(void)group;
}

bool chip_pwr_is_up(uint8_t group)
{
	(void)group;
	return false;
}

void chip_hdmi_irq_route(void)
{
}

void chip_hdmi_irq_watch(bool on)
{
	(void)on;
}
