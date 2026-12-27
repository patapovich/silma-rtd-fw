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
