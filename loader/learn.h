/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The learner (spec/learn/README.md; make first LEARN=1): a first image that holds no pin of its
 * own. A host sends it how the factory firmware of this very board held each pin; the learner puts
 * a pin into those states only, one at a time, and tells what the device says to it.
 */
#ifndef SILMA_LEARN_H
#define SILMA_LEARN_H

#include <stdbool.h>
#include <stdint.h>

#include "port/compiler.h"
#include "loader/learn_prot.h"

#ifdef SILMA_LEARN
#define LEARN_IMAGE 1
#else
#define LEARN_IMAGE 0
#endif

#if LEARN_IMAGE
extern volatile uint8_t XDATA __at(LB_BASE) learn_blk[LB_LEN];
extern uint8_t XDATA __at(LR_BASE) learn_res[LR_LEN];

/*
 * the request: INT1 fills it and sets the length last (kernel/int1_learn.h), the main loop sets the
 * length to 0 when the request has ended
 */
/* the operation, a place or an argument, then bytes from LN_RQ_DATA on */
#define LN_RQ_DATA 2u
extern volatile uint8_t XDATA learn_rq[LN_ARGS_MAX];
extern volatile uint8_t XDATA learn_rq_n;

/**
 * learn_restore() - put the pins back as a table from before this start says
 *
 * Without such a table no pin is touched: they stay as the firmware before left them.
 * Context: boot, main context, before anything else writes a pin.
 */
void learn_restore(void);

/**
 * learn_start() - the RUN clock, which the AUX clock comes from, and the block
 *
 * Context: boot, main context, after wdt_init(); not in safe mode.
 */
void learn_start(void);

/**
 * learn_pass() - serve a request, and put kept pins back when the host is not heard any more
 * @now: the tick of this pass
 *
 * Context: main loop, once a tick. A request may take up to three seconds, with the watchdog fed
 * and INT1 served.
 */
void learn_pass(uint16_t now);

/* ---- the pins, loader/learn_pins.c; all in main context, the result is LE_* */
uint8_t learn_put(uint8_t at, uint8_t n); /* n bytes of learn_rq behind the place */
uint8_t learn_take(uint8_t n, uint16_t sum);
uint8_t learn_hold(void);
uint8_t learn_free(void);
uint8_t learn_let(uint8_t i, uint16_t ms);
uint8_t learn_show(uint8_t i, uint16_t ms);

void learn_rest(void); /* wait until LN_REST_MS are over since the last pin came back */

/**
 * learn_on() - put one pin as it was read with a picture, not before LN_REST_MS after the last one
 * @i: its place in the table
 *
 * Return: LE_*.
 * Context: main context.
 */
uint8_t learn_on(uint8_t i);

/**
 * learn_off() - put one pin back as it was read without a picture
 * @i: its place in the table
 *
 * Return: LE_*.
 * Context: main context.
 */
uint8_t learn_off(uint8_t i);
void learn_all_off(void);
void learn_rest_pass(uint16_t now);

/**
 * learn_side_start() - power for the display side, and its clock from the crystal
 *
 * Before the M2PLL is set up: the firmware before may have left that clock on it. No pin moves but
 * the latch of the regulator the group itself needs, released as every firmware has it.
 * Context: boot, main context, after wdt_init(); loader/learn_panel.c.
 */
void learn_side_start(void);

/**
 * learn_tx_off() - the lanes the firmware before left running off
 *
 * Nothing when power group A is not up, or when the display side is up already.
 * Context: main context, before a pin that may be the panel's supply goes off.
 */
void learn_tx_off(void);

/**
 * learn_since() - wait until @ms are over since the last pin came back
 * @ms: at most LN_REST_MS
 *
 * Context: main context.
 */
void learn_since(uint16_t ms);

/**
 * learn_side_up() - the rest of the display side, once: AUX and the hot plug detector work after it
 *
 * Return: LE_*.
 * Context: main context, loader/learn_panel.c.
 */
uint8_t learn_side_up(void);

/**
 * learn_keys() - pins of the key converter on it, the converter running
 * @lines: a bit a line; only lines whose pin is an input or on the converter already
 *
 * The results are MCU registers that a host reads through the debug slave. FREE does not undo this:
 * a pin on the converter drives nothing.
 *
 * Return: LE_*, LE_PIN for a pin that the table holds as an output (LB_PIN has its place).
 * Context: main context, loader/learn_keys.c.
 */
uint8_t learn_keys(uint8_t lines);

/**
 * learn_place() - where a pin is in the table
 * @pin: its function register minus 1000
 *
 * Return: its place, LN_NO_PIN when it is not there or there is no table.
 * Context: main context.
 */
uint8_t learn_place(uint8_t pin);

/* ---- the link and plain colours, loader/learn_link.c; main context, the result is LE_* */
uint8_t learn_data(uint8_t at, uint8_t n); /* n bytes of learn_rq behind the place */
uint8_t learn_setup(uint8_t n, uint16_t sum);
uint8_t learn_colour(uint8_t r, uint8_t g, uint8_t b);

/**
 * learn_link() - supply on by a pin, link trained, a black picture; all off again when it fails
 * @i: the place of the panel's supply in the table, or LN_NO_PIN
 *
 * Return: LE_*; the block and learn_res tell what the panel said.
 * Context: main context, up to three seconds.
 */
uint8_t learn_link(uint8_t i);

/**
 * learn_link_off() - idle pattern, lanes off, then the supply's pin back; nothing when it is off
 *
 * Context: main context; not from learn_off().
 */
void learn_link_off(void);

/**
 * learn_ask() - ask the panel who it is, with one pin as it was read with a picture meanwhile
 * @i: its place in the table, or LN_NO_PIN
 *
 * Return: LE_*; the answer is in learn_res.
 * Context: main context, loader/learn_panel.c.
 */
uint8_t learn_ask(uint8_t i);
#else
inline void learn_restore(void)
{
}

inline void learn_start(void)
{
}

inline void learn_pass(uint16_t now)
{
	(void)now;
}
#endif

#endif /* SILMA_LEARN_H */
