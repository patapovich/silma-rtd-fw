/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * LVDS output of the RL6492 (RTD2556VD), spec/lvds/README.md: verbs for whoever runs the panel's
 * power sequence. No board of this project has an LVDS panel: the code is compiled and tried in an
 * emulator, no image links it and no panel has seen it.
 *
 * Order up:    lvds_pads_on, lvds_setup, lvds_clock, panel supply on, T1, lvds_drivers(true), T2,
 *              lvds_pll_on, LVDS_PLL_MS, lvds_clk_on, T3, backlight.
 * Order down:  backlight off, T4, lvds_stop, lvds_drivers(false), T5, supply off, lvds_pads_off.
 * A new pixel clock: lvds_stop, the display PLL, lvds_clock, lvds_pll_on, LVDS_PLL_MS, lvds_clk_on.
 */
#ifndef SILMA_IP_LVDS_LVDS_H
#define SILMA_IP_LVDS_LVDS_H

#include "lib/lvds_plan.h"

/* belief (never measured): from lvds_pll_on to lvds_clk_on, in ms */
#define LVDS_PLL_MS 2u

void lvds_pads_on(bool two);
void lvds_pads_off(void);
void lvds_setup(const struct lvds_cfg XDATA *cfg, const struct lvds_plan XDATA *p);
void lvds_clock(const struct lvds_plan XDATA *p);
void lvds_drivers(bool on);
void lvds_pll_on(void);
void lvds_clk_on(void);
void lvds_stop(void);

#endif /* SILMA_IP_LVDS_LVDS_H */
