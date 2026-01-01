// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Display power group A of the RL6432 (spec/chip/rl6432/power.md). The die has no switch and no
 * flag for it: the board switches its supply with a pin (gpio_group_a_on()). The group comes up
 * neither isolated nor in reset, and the first images never touched these bits; they are written
 * here all the same, because a warm start may have left them. No mask includes the crystal clock
 * select (rule M1A.XTALSEL).
 */
#include "chip_fields.h"
#include "hal/gpio.h"
#include "hal/reg.h"
#include "ip/pwr/pwr_group.h"
#include "lib/records.h"

uint8_t pwr_group_up(void)
{
	/*
	 * 10 ms until the group can be used. The panel service begins with the
	 * ready probe at once and tries for 21 ms: a group without its supply keeps nothing, so an
	 * early probe only fails
	 */
	gpio_group_a_on();
	/* digital isolation off, then the analog one: here 0 is normal, not 1 as on the RL6492 */
	reg_upd(PWR_GA_CTRL_REG, PWR_GA_CTRL_ISO_MASK, PWR_GA_CTRL_ISO_NORMAL);
	reg_upd(PWR_ISO_CTRL0_REG, PWR_ISO_CTRL0_GAISO_MASK, PWR_ISO_CTRL0_GAISO_NORMAL);
	return E_OK;
}

uint8_t pwr_group_ready_probe(void)
{
	/* LVDS, kept only by a group that has power */
	reg_wr_byte(EDPTX_OUT_TYPE, EDPTX_OUT_TYPE_TYPE_LVDS);
	return ((reg_rd(EDPTX_OUT_TYPE_REG) & EDPTX_OUT_TYPE_TYPE_MASK) ==
		EDPTX_OUT_TYPE_TYPE_LVDS) ?
		       1u :
		       0u;
}

void pwr_group_supply(void)
{
	gpio_group_a_on();
}

void pwr_group_down(void)
{
	/* the analog isolation first, then the digital one, the supply last */
	reg_upd(PWR_ISO_CTRL0_REG, PWR_ISO_CTRL0_GAISO_MASK, PWR_ISO_CTRL0_GAISO_ISOLATED);
	reg_upd(PWR_GA_CTRL_REG, PWR_GA_CTRL_ISO_MASK, PWR_GA_CTRL_ISO_ISOLATED);
	gpio_group_a_off();
}

void pwr_group_release(void)
{
	reg_upd(PWR_GA_CTRL_REG, PWR_GA_CTRL_RST_MASK, PWR_GA_CTRL_RST_RUN);
	/* the group feeds the panel's pins too: what they were set to before it was lost */
	gpio_panel_pins();
}
