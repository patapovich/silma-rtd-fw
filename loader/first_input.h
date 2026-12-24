/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The input look: the core image that also switches the terminations of the HDMI input on and
 * counts the TMDS clock of the source, and with a clock of 37.5 to 75 MHz the lock of the receiver
 * PHY and the size of the picture (spec/first.md "The input look"; make first INPUT=1). It shows
 * nothing: the panel stays without its supply.
 */
#ifndef SILMA_FIRST_INPUT_H
#define SILMA_FIRST_INPUT_H

#include <stdbool.h>
#include <stdint.h>

#include "port/compiler.h"

#ifdef SILMA_FIRST_INPUT
#define FIRST_INPUT_IMAGE 1
#else
#define FIRST_INPUT_IMAGE 0
#endif

#if FIRST_INPUT_IMAGE
/**
 * first_input_start() - supply of the analog part, receiver bias, terminations and clock lane on,
 * the detector running; records 45 to 4A of the log
 *
 * Context: boot, main context, after first_core_tests() and before the hot plug. Without the RUN
 * clock, whose PLL is the reference of the detector, it only writes the record 46 with detail 1.
 */
void first_input_start(void);

/**
 * first_input_pass() - look at the detector, bring the records 47 to 4A up to date in the log,
 * lock the PHY when a clock came, then measure the picture
 * @now: the tick of this pass
 *
 * Context: main loop, once a tick, after first_input_start(). Reads every 64 ms. A lock keeps the
 * main loop for some 35 ms.
 */
void first_input_pass(uint16_t now);

/**
 * first_input_wait() - let more than @ms ticks pass, the watchdog fed
 *
 * Context: main context, of the input look only.
 */
void first_input_wait(uint8_t ms);

/**
 * first_input_rec() - a record that goes on changing
 * @t: its number
 * @res: XDATA bytes of the record
 * @n: how many
 *
 * Return: the place of its bytes in first_core_log.
 * Context: boot, main context.
 */
uint16_t first_input_rec(uint8_t t, const uint8_t XDATA *res, uint8_t n);

/* ---- loader/first_rxmac.c */
/**
 * first_rxmac_start() - the records 49 and 4A, all 0
 *
 * Context: boot, main context, of first_input_start() only.
 */
void first_rxmac_start(void);

/**
 * first_rxmac_pass() - set the MAC up once the PHY is locked, then read the size of the picture
 * @locked: the PHY is locked and was not locked anew since the last call
 *
 * Context: main loop, every look of first_input_pass().
 */
void first_rxmac_pass(bool locked);

/* ---- loader/first_rxphy.c */
/* the lanes of first_rxphy_count, as HDMIRX_CLKMEAS_CTRL.clkv_meas_sel names them */
#define FIRST_LANE_RED   0u
#define FIRST_LANE_BLUE  1u
#define FIRST_LANE_GREEN 2u
#define FIRST_LANE_CLOCK 3u

/**
 * first_rxphy_lock() - set the receiver PHY up for a clock of 37.5 to 75 MHz and let it lock
 *
 * Context: main context, some 35 ms, with a stable clock at the input. first_rxphy_count() tells
 * whether it locked.
 */
void first_rxphy_lock(void);

/**
 * first_rxphy_count() - the clock of a lane counted for 1024 periods of it
 * @lane: FIRST_LANE_*
 *
 * Return: the count, FFFF when the counter does not come to an end (the lane has no clock).
 * Context: main context.
 */
uint16_t first_rxphy_count(uint8_t lane);

/**
 * first_rxphy_same() - do two counts of first_rxphy_count() belong to one clock?
 * @clock: the clock lane
 * @lane: a data lane
 *
 * Context: main context.
 */
bool first_rxphy_same(uint16_t clock, uint16_t lane);
#else
/* every other first image leaves the receiver alone */
inline void first_input_start(void)
{
}

inline void first_input_pass(uint16_t now)
{
	(void)now;
}
#endif

#endif /* SILMA_FIRST_INPUT_H */
