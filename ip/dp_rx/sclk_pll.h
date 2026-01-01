/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The PLL of the stream clock generator: the steps its two users have in common, the stream clock
 * of a DP input (ip/dp_rx/dp_stream.c, seq/dprx_stream.tsv) and the pixel clock of an HDMI deep
 * colour input (ip/hdmi_rx/mac_deep.c, seq/rx_deep.tsv). The user that has the shared receive path
 * owns the generator. Context: main; plain calls in the code bank of the two.
 */
#ifndef SILMA_IP_DP_RX_SCLK_PLL_H
#define SILMA_IP_DP_RX_SCLK_PLL_H

#include "lib/sclk_pll.h"

/* the PLL's input (DPRX_SCLK_CTRL.sclkg_pll_in_sel): it also tells whose clock it is */
#define SCLK_IN_LINK 1u /* the link clock: a DP stream */
#define SCLK_IN_TMDS 2u /* the TMDS clock: HDMI deep colour */

/**
 * sclk_pll_load() - the PLL's numbers, while it is down
 * @c: the codes
 * @n: the PLL's N code
 * @ctrl: DPRX_SCLK_CTRL of the first write: the PLL's input, with or without the load bit
 */
void sclk_pll_load(const struct sclk_pll XDATA *c, uint8_t n, uint8_t ctrl);

/**
 * sclk_pll_filter() - loop filter codes 3 / 3 and the charge pump code
 * @pump: the charge pump code
 */
void sclk_pll_filter(uint8_t pump);

/**
 * sclk_pll_cal() - last step of the calibration: its VCO code in use, the charge pump code by it
 * @m: the PLL's M code
 * @user: SCLK_PUMP_* of lib/sclk_pll.h
 */
void sclk_pll_cal(uint8_t m, uint8_t user);

#endif /* SILMA_IP_DP_RX_SCLK_PLL_H */
