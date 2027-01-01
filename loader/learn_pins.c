// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The pins of the learner (spec/learn/README.md). pin_put() is the only place of this image that
 * writes a pin whose number is not a constant, and a pin gets there only through the table: as the
 * factory firmware of this board held it without a picture or with one, or let go.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "loader/first_aux.h"
#include "loader/learn.h"

/*
 * spec/flash/device_read.tsv, part pins: ports 1 and 3 have a bit a pin in their port register, the
 * ports from 4 on a register a pin
 */
#define PORT_PINS 8u  /* the bits of a port register */
#define PIN_P3    8u  /* spec/flash/device_read.tsv: function register 1008 */
#define PIN_P4    16u /* spec/flash/device_read.tsv: function register 1010 */

volatile uint8_t XDATA __at(LB_BASE) learn_blk[LB_LEN];
uint8_t XDATA __at(LR_BASE) learn_res[LR_LEN];
static uint8_t XDATA __at(LT_BASE) lt[LT_LEN];

static uint16_t XDATA rest_from; /* the tick at which a pin came back from its picture state */
static uint8_t XDATA rested;     /* 1: that is long ago, whatever the tick says */

#define PIN_AT(i, o) lt[(uint8_t)(LT_PINS + (uint8_t)((i) * LT_SIZE) + (o))]
#define PIN_NO(i)    PIN_AT(i, 0u)
#define PIN_OFF(i)   PIN_AT(i, 1u)
#define PIN_ON(i)    PIN_AT(i, 2u)
#define PIN_NOW(i)   learn_blk[(uint8_t)(LB_PINS + (i))]

/* one pin: the level before the function, so that an output starts at it */
static void pin_put(uint8_t pin, uint8_t v)
{
	uint8_t fn = v & LT_FN;
	uint8_t bit;

	if (pin > LT_LAST || fn > LT_FN_MAX)
		return;
	if (fn != 0u) {
		if (pin >= PIN_P4) {
			reg_wr(SYS_PIN_PORT40_REG + (uint8_t)(pin - PIN_P4),
			       (v & LT_HIGH) ? 1u : 0u);
		} else {
			bit = (uint8_t)(1u << (pin & (PORT_PINS - 1u)));
			/* ORL, ANL: they change the latch, whatever the pins beside it read */
			if (pin >= PIN_P3) {
				if (v & LT_HIGH)
					P3 |= bit;
				else
					P3 &= (uint8_t)~bit;
			} else {
				if (v & LT_HIGH)
					P1 |= bit;
				else
					P1 &= (uint8_t)~bit;
			}
		}
	}
	reg_wr(SYS_PINFN_DP_AUX_P_REG + pin, fn);
}

static uint16_t table_sum(uint8_t n)
{
	uint8_t i;
	uint8_t end = (uint8_t)(LT_PINS + n * LT_SIZE);
	uint8_t a = n;
	uint8_t b = n;

	for (i = LT_PINS; i < end; i++) {
		a = (uint8_t)(a + lt[i]);
		b = (uint8_t)(b + a);
	}
	return U16(b, a);
}

static bool table_good(void)
{
	return lt[LT_MAGIC] == LT_MAGIC0_V && lt[LT_MAGIC + 1u] == LT_MAGIC1_V && lt[LT_N] != 0u &&
	       lt[LT_N] <= LT_MAX && table_sum(lt[LT_N]) == U16(lt[LT_SUM], lt[LT_SUM + 1u]);
}

static void all_off(void)
{
	uint8_t i;

	learn_link_off(); /* the panel loses its link before its supply */
	for (i = 0u; i < lt[LT_N]; i++) {
		pin_put(PIN_NO(i), PIN_OFF(i));
		PIN_NOW(i) = LP_OFF;
	}
	learn_blk[LB_ON] = 0u;
	rest_from = k_now16();
	rested = 0u;
}

void learn_restore(void)
{
	uint8_t i;
	bool held = table_good() && lt[LT_HELD] == LT_HELD_V;

	for (i = 0u; i < LB_LEN; i++)
		learn_blk[i] = 0u;
	for (i = 0u; i < LR_LEN; i++)
		learn_res[i] = 0u;
	learn_blk[LB_PIN] = LN_NO_PIN;
	learn_blk[LB_LINKPIN] = LN_NO_PIN;
	if (!held) {
		lt[LT_MAGIC] = 0u;
		rested = 1u; /* the firmware before kept its own times */
		return;
	}
	all_off();
	learn_blk[LB_N] = lt[LT_N];
	learn_blk[LB_START] = 1u;
	learn_blk[LB_STATE] = LS_HELD;
}

uint8_t learn_put(uint8_t at, uint8_t n)
{
	uint8_t i;

	if (learn_blk[LB_STATE] == LS_HELD)
		return LE_STATE;
	if (n == 0u || at > LT_LEN - LT_PINS || n > (uint8_t)(LT_LEN - LT_PINS - at))
		return LE_ARG;
	lt[LT_MAGIC] = 0u;
	lt[LT_HELD] = 0u;
	learn_blk[LB_STATE] = LS_EMPTY;
	learn_blk[LB_N] = 0u;
	at += LT_PINS;
	for (i = 0u; i < n; i++)
		lt[(uint8_t)(at + i)] = learn_rq[(uint8_t)(i + 2u)];
	return LE_OK;
}

/* a pin can be taken: its states are levels, and the chip has it on no function of its own */
static bool pin_good(uint8_t i)
{
	uint8_t pin = PIN_NO(i);
	uint8_t j;

	/* the chip's own eDP pins: loader/learn_panel.c sets them up */
	if ((pin >= LO8(SYS_PIN58_FN_REG) && pin <= LO8(SYS_PIN67_FN_REG)) ||
	    (pin >= LO8(SYS_PIN83_FN_REG) && pin <= LO8(SYS_PIN85_FN_REG)))
		return false;
	if (pin > LT_LAST || (PIN_OFF(i) & (uint8_t)~(LT_FN | LT_HIGH)) != 0u ||
	    (PIN_ON(i) & (uint8_t)~(LT_FN | LT_HIGH)) != 0u || (PIN_OFF(i) & LT_FN) > LT_FN_MAX ||
	    (PIN_ON(i) & LT_FN) > LT_FN_MAX || reg_rd(SYS_PINFN_DP_AUX_P_REG + pin) > LT_FN_MAX)
		return false;
	for (j = 0u; j < i; j++) {
		if (PIN_NO(j) == pin)
			return false;
	}
	return true;
}

uint8_t learn_place(uint8_t pin)
{
	uint8_t i;

	for (i = 0u; i < learn_blk[LB_N]; i++) {
		if (PIN_NO(i) == pin)
			return i;
	}
	return LN_NO_PIN;
}

uint8_t learn_take(uint8_t n, uint16_t sum)
{
	uint8_t i;

	if (learn_blk[LB_STATE] == LS_HELD)
		return LE_STATE;
	if (n == 0u || n > LT_MAX)
		return LE_ARG;
	if (table_sum(n) != sum)
		return LE_SUM;
	for (i = 0u; i < n; i++) {
		if (!pin_good(i)) {
			learn_blk[LB_PIN] = i;
			return LE_PIN;
		}
	}
	lt[LT_N] = n;
	lt[LT_SUM] = HI8(sum);
	lt[LT_SUM + 1u] = LO8(sum);
	lt[LT_HELD] = 0u;
	lt[LT_MAGIC] = LT_MAGIC0_V;
	lt[LT_MAGIC + 1u] = LT_MAGIC1_V;
	learn_blk[LB_N] = n;
	learn_blk[LB_STATE] = LS_READY;
	return LE_OK;
}

uint8_t learn_hold(void)
{
	if (learn_blk[LB_STATE] == LS_EMPTY)
		return LE_STATE;
	lt[LT_HELD] = LT_HELD_V; /* first: a crash in the middle ends in the same state */
	learn_tx_off();          /* the lanes of the firmware before, ahead of the panel's supply */
	all_off();
	learn_blk[LB_STATE] = LS_HELD;
	return LE_OK;
}

uint8_t learn_free(void)
{
	uint8_t i;

	if (learn_blk[LB_STATE] != LS_HELD)
		return LE_STATE;
	all_off();
	for (i = 0u; i < lt[LT_N]; i++) {
		pin_put(PIN_NO(i), 0u);
		PIN_NOW(i) = LP_LET;
	}
	lt[LT_HELD] = 0u;
	lt[LT_MAGIC] = 0u;
	learn_blk[LB_N] = 0u;
	learn_blk[LB_STATE] = LS_EMPTY;
	return LE_OK;
}

/* the pin of a request: held, in the table, and as it was read without a picture */
static uint8_t pin_free(uint8_t i)
{
	learn_blk[LB_PIN] = i;
	if (learn_blk[LB_STATE] != LS_HELD)
		return LE_STATE;
	if (i >= lt[LT_N])
		return LE_ARG;
	return PIN_NOW(i) == LP_OFF ? LE_OK : LE_STATE;
}

static void moved_ms(uint16_t from)
{
	uint16_t ms = k_now16() - from;

	learn_blk[LB_MS] = HI8(ms);
	learn_blk[LB_MS + 1u] = LO8(ms);
}

uint8_t learn_let(uint8_t i, uint16_t ms)
{
	uint8_t r = pin_free(i);
	uint16_t t;

	if (r != LE_OK)
		return r;
	PIN_NOW(i) = LP_LET;
	pin_put(PIN_NO(i), 0u);
	t = k_now16();
	first_look_wait(ms);
	pin_put(PIN_NO(i), PIN_OFF(i));
	PIN_NOW(i) = LP_OFF;
	moved_ms(t);
	return LE_OK;
}

void learn_rest(void)
{
	while (!rested && (uint16_t)(k_now16() - rest_from) <= LN_REST_MS)
		first_look_wait(1u);
}

void learn_since(uint16_t ms)
{
	while (!rested && (uint16_t)(k_now16() - rest_from) <= ms)
		first_look_wait(1u);
}

uint8_t learn_on(uint8_t i)
{
	uint8_t r = pin_free(i);

	if (r != LE_OK)
		return r;
	learn_rest();
	PIN_NOW(i) = LP_ON;
	learn_blk[LB_ON]++;
	pin_put(PIN_NO(i), PIN_ON(i));
	return LE_OK;
}

uint8_t learn_off(uint8_t i)
{
	learn_blk[LB_PIN] = i;
	if (learn_blk[LB_STATE] != LS_HELD)
		return LE_STATE;
	if (i >= lt[LT_N])
		return LE_ARG;
	if (PIN_NOW(i) != LP_ON)
		return LE_STATE;
	pin_put(PIN_NO(i), PIN_OFF(i));
	PIN_NOW(i) = LP_OFF;
	learn_blk[LB_ON]--;
	rest_from = k_now16();
	rested = 0u;
	return LE_OK;
}

uint8_t learn_show(uint8_t i, uint16_t ms)
{
	uint8_t r = learn_on(i);
	uint16_t t = k_now16();

	if (r != LE_OK)
		return r;
	first_look_wait(ms);
	r = learn_off(i);
	moved_ms(t);
	return r;
}

/* the kept pins go back; the one the link needs is the last, after the picture */
void learn_all_off(void)
{
	uint8_t i = lt[LT_N];

	while (i != 0u) {
		i--;
		if (PIN_NOW(i) == LP_ON &&
		    (learn_blk[LB_LINK] != LK_ON || i != learn_blk[LB_LINKPIN]))
			(void)learn_off(i);
	}
	learn_link_off();
}

/* after a rest the tick may wrap: remember it (called once a tick) */
void learn_rest_pass(uint16_t now)
{
	if ((uint16_t)(now - rest_from) > LN_REST_MS)
		rested = 1u;
}
