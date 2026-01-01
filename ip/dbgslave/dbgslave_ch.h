/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The DDC channel that the debug slave 0x35 answers on, for the code that holds or releases its
 * clock line: the INT1 handler, the crash path and the deliberate reset.
 *
 * An image knows its HDMI connector's channel, DDC1. A first image (SILMA_FIRST, spec/first.md) for
 * a chip with DDC0 to DDC3 does not: the slave goes round them, so the channel is a variable, and
 * a path that never returns releases every channel.
 */
#ifndef SILMA_IP_DBGSLAVE_CH_H
#define SILMA_IP_DBGSLAVE_CH_H

#include "chip_fields.h"
#include "hal/reg.h"
#include "port/compiler.h"

#if defined(SILMA_FIRST) && defined(DDC_CH3_CTRL2_REG)
#define DBGSLAVE_ROUND 1 /* the slave goes round the channels */

/* the channel in use, a code of DDC_DBG_CH_SEL; written by main while no transfer runs */
extern volatile uint8_t XDATA dbgslave_ch;

/* control 2 of the slave's channel = v (the bits of the five registers are the same) */
#define DBGSLAVE_CTRL2_WR(v)                                                          \
	(dbgslave_ch == DDC_DBG_CH_SEL_CH_SEL_DDC1 ? reg_wr(DDC_CH1_CTRL2_REG, (v)) : \
	 dbgslave_ch == DDC_DBG_CH_SEL_CH_SEL_DDC2 ? reg_wr(DDC_CH2_CTRL2_REG, (v)) : \
	 dbgslave_ch == DDC_DBG_CH_SEL_CH_SEL_DDC3 ? reg_wr(DDC_CH3_CTRL2_REG, (v)) : \
						     reg_wr(DDC_CH0_CTRL2_REG, (v)))
/* the clock line of every channel but DDC1, which the caller releases itself */
#define DBGSLAVE_FREE_OTHERS()                                                                  \
	do {                                                                                    \
		reg_wr(DDC_VGA_CTRL2_REG, DDC_VGA_CTRL2_ISP_EN_ON | DDC_VGA_CTRL2_DDCCI_EN_ON); \
		reg_wr(DDC_CH0_CTRL2_REG, DDC_CH0_CTRL2_ISP_EN_ON | DDC_CH0_CTRL2_DDCCI_EN_ON); \
		reg_wr(DDC_CH2_CTRL2_REG, DDC_CH2_CTRL2_ISP_EN_ON | DDC_CH2_CTRL2_DDCCI_EN_ON); \
		reg_wr(DDC_CH3_CTRL2_REG, DDC_CH3_CTRL2_ISP_EN_ON | DDC_CH3_CTRL2_DDCCI_EN_ON); \
	} while (0)
#else
#define DBGSLAVE_ROUND         0
#define DBGSLAVE_CTRL2_WR(v)   reg_wr(DDC_CH1_CTRL2_REG, (v))
#define DBGSLAVE_FREE_OTHERS() ((void)0)
#endif

#endif /* SILMA_IP_DBGSLAVE_CH_H */
