/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The input look: the core image that also switches the terminations of the HDMI input on and
 * counts the TMDS clock of the source, and with a clock of 24 to 290 MHz the lock of the receiver
 * PHY and the size of the picture, the capture, and a display timing in step with it
 * (spec/first.md "The input look"; make first INPUT=1). It shows nothing: the panel stays without
 * its supply, but for the show look (loader/first_show.h).
 */
#ifndef SILMA_FIRST_INPUT_H
#define SILMA_FIRST_INPUT_H

#include <stdbool.h>
#include <stdint.h>

#include "port/compiler.h"
#include "loader/first_show.h"

#ifdef SILMA_FIRST_INPUT
#define FIRST_INPUT_IMAGE 1
#else
#define FIRST_INPUT_IMAGE 0
#endif

#if FIRST_INPUT_IMAGE
/**
 * first_input_start() - supply of the analog part, receiver bias, terminations and clock lane on,
 * the detector running; records 45 to 51 of the log
 *
 * Context: boot, main context, after first_core_tests() and before the hot plug. Without the RUN
 * clock, whose PLL is the reference of the detector, it only writes the record 46 with detail 1.
 */
void first_input_start(void);

/**
 * first_input_pass() - look at the detector, bring the records 47 to 51 up to date in the log,
 * lock the PHY when a clock came, then measure and capture the picture and run the display
 * side after it; let the hot plug go when it is time
 * @now: the tick of this pass
 *
 * Context: main loop, once a tick, after first_input_start(). Reads every 64 ms, and at the
 * tick after INT0 told of the clock. A lock keeps the main loop for some 35 ms.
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
 * @n: how many, up to CORE_TEST_SIZE - CORE_TEST_RES
 *
 * Return: the place of its bytes in first_core_log.
 * Context: boot, main context.
 */
uint16_t first_input_rec(uint8_t t, const uint8_t XDATA *res, uint8_t n);

/* ---- loader/first_rxmac.c */
/**
 * first_rxmac_start() - the records 49, 4A, 4D and 4E, all 0
 *
 * Context: boot, main context, of first_input_start() only.
 */
void first_rxmac_start(void);

/**
 * first_rxmac_pass() - set the MAC up once the PHY is locked, then read the size of the picture
 * @locked: the PHY is locked and was not locked anew since the last call
 * @clock: the count of the TMDS clock at this look, for the list of pictures (records 4D, 4E)
 *
 * Context: main loop, every look of first_input_pass().
 */
void first_rxmac_pass(bool locked, uint16_t clock);

/**
 * first_rxmac_picture() - the last result of the measure is of now, not from before a loss
 *
 * Context: main context.
 */
bool first_rxmac_picture(void);

#define FIRST_SIZE_N 4u /* bytes of first_rxmac_size() */

/**
 * first_rxmac_size() - active width and height of the picture, once two results gave the same
 *
 * Return: two words, high byte first, or 0 without a steady picture.
 * Context: main context.
 */
const uint8_t XDATA *first_rxmac_size(void);

/**
 * first_rxmac_misfit() - the capture found another size than the measure: measure again
 * @row: how often in a row; every fourth time the MAC is set up as well
 *
 * Context: main context, after first_rxmac_pass().
 */
void first_rxmac_misfit(uint8_t row);

/**
 * first_rxmac_relock() - does the PHY have to be locked anew, since nothing less helped?
 *
 * Return: true once for every time it is wanted.
 * Context: main context.
 */
bool first_rxmac_relock(void);

/* ---- loader/first_rxcap.c */
/**
 * first_rxcap_start() - the records 4F and 50, all 0
 *
 * Context: boot, main context, of first_input_start() only.
 */
void first_rxcap_start(void);

/**
 * first_rxcap_pass() - capture the measured picture and compare its CRC with the decoder's
 * @clock: the count of the TMDS clock at this look, for the list of pictures (record 50)
 *
 * Context: main loop, every look of first_input_pass(), after first_rxmac_pass().
 */
void first_rxcap_pass(uint16_t clock);

/**
 * first_rxcap_start_at() - where the captured picture begins after its syncs
 *
 * Return: two words, high byte first, clocks and lines, or 0 while nothing is captured.
 * Context: main context.
 */
const uint8_t XDATA *first_rxcap_start_at(void);

/* ---- loader/first_display.c */
/**
 * first_display_start() - the record 51, all 0
 *
 * Context: boot, main context, of first_input_start() only.
 */
void first_display_start(void);

/**
 * first_display_pass() - display clock and timing after the captured picture, and their check
 * @clock: the count of the TMDS clock at this look
 *
 * Context: main loop, every look of first_input_pass(), after first_rxcap_pass(). One look of a
 * set-up waits some 10 ms.
 */
void first_display_pass(uint16_t clock);

/* ---- loader/first_scale.c: all of it for loader/first_display.c only, main context */
/**
 * first_scale_start() - the records 52 and 53, all 0
 */
void first_scale_start(void);

/**
 * first_scale_set() - scale-up and line buffer for the picture in first_dplan_in, the
 * background still forced
 */
void first_scale_set(void);

/**
 * first_scale_show() - the picture in place of the background, in frame sync
 */
void first_scale_show(void);

/**
 * first_scale_on() - is it there?
 */
bool first_scale_on(void);

/**
 * first_scale_off() - the display side was switched off
 */
void first_scale_off(void);

/**
 * first_scale_round() - a round begins: the input's CRC, the flags of the line buffer cleared
 */
void first_scale_round(void);

/**
 * first_scale_judge() - its end, two looks later: flags, and the display CRC of a still picture
 * @crc: the first three bytes of the display CRC
 */
void first_scale_judge(const uint8_t XDATA *crc);

/**
 * first_scale_log() - bring the records 52 and 53 up to date in the log
 */
void first_scale_log(void);

/* ---- loader/first_stages.c: for loader/first_scale.c only, main context */
/**
 * first_stages_start() - record 55: the switches of the colour stages as they came up
 */
void first_stages_start(void);

/**
 * first_stages_off() - every colour stage out of the way of the picture
 */
void first_stages_off(void);

/* ---- loader/first_rxirq.c */
/**
 * first_rxirq_start() - INT0 for the scaler's interrupts alone, still closed; record 4B
 *
 * Context: boot, main context, of first_input_start() only.
 */
void first_rxirq_start(void);

/**
 * first_rxirq_due() - INT0 told of the detector since the last look
 *
 * Context: main context.
 */
bool first_rxirq_due(void);

/**
 * first_rxirq_hold() - INT0 closed and both sources of the detector masked, for a look
 *
 * Context: main context, before anything writes the detector.
 */
void first_rxirq_hold(void);

/**
 * first_rxirq_arm() - open INT0 for one change of the clock and bring the record 4B up to date
 * @what: CLKDET_WATCH_* of ip/hdmi_rx/clkdet.h
 *
 * Context: main context, at the end of a look.
 */
void first_rxirq_arm(uint8_t what);

/* ---- loader/first_rxdrop.c */
/* what the last look saw */
#define FIRST_SEEN_CLOCK   0x01u
#define FIRST_SEEN_LOCK    0x02u
#define FIRST_SEEN_PICTURE 0x04u

#if FIRST_SHOW_IMAGE
/* the show look keeps its source */
inline void first_rxdrop_start(void)
{
}

inline void first_rxdrop_pass(uint16_t now, uint8_t seen)
{
	(void)now;
	(void)seen;
}
#else
/**
 * first_rxdrop_start() - the record 4C, nothing let go yet
 *
 * Context: boot, main context, of first_input_start() only.
 */
void first_rxdrop_start(void);

/**
 * first_rxdrop_pass() - let the hot plug go when it is time, and write down how the source and
 * the receiver come back
 * @now: the tick of this pass
 * @seen: FIRST_SEEN_* bits of the last look
 *
 * Context: main loop, once a tick, after the look.
 */
void first_rxdrop_pass(uint16_t now, uint8_t seen);
#endif

/* ---- loader/first_rxphy.c */
/* the lanes of first_rxphy_count, as HDMIRX_CLKMEAS_CTRL.clkv_meas_sel names them */
#define FIRST_LANE_RED   0u
#define FIRST_LANE_BLUE  1u
#define FIRST_LANE_GREEN 2u
#define FIRST_LANE_CLOCK 3u

/* 290 MHz, the highest count (26.984 kHz each) first_rxphy_lock has values for */
#define FIRST_RXPHY_TOP 10742u

/**
 * first_rxphy_lock() - set the receiver PHY up for the clock and let it lock
 * @count: the count of the clock detector, up to FIRST_RXPHY_TOP
 *
 * Context: main context, some 35 ms, with a stable clock at the input. first_rxphy_count() tells
 * whether it locked.
 */
void first_rxphy_lock(uint16_t count);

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
