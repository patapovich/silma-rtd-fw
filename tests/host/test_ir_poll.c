// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of ir_poll() (ip/ir/ir.c; spec/ir/README.md "Two codes in the store") on a model of the
 * decoder's store of two codes. What the chip does is not known, so every form is tried in which
 * one code comes out right with both orders the maker uses (the factory firmware reads and then
 * clears, the published driver clears and then reads): the read that frees the store (the first
 * byte with the rest latched, the last byte, the last extension byte) and the flag (up exactly as
 * long as a code waits, or raised when a code comes or a read brings the next one up). One code,
 * two codes, a second code that comes at every register access of the first poll, a repeat code:
 * every code comes out once, whole and in order.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "chip_fields.h"
#include "hal/reg.h"
#include "lib/ir_key.h"
#include "tests/host/expect.h"

#undef reg_rd
#undef reg_wr_byte
#define reg_rd(a)         model_rd(a)
#define reg_wr_byte(R, v) model_wr(R##_REG, v)

enum pop {
	POP_FIRST,
	POP_LAST,
	POP_EXT,
	POPS
};

enum flag {
	FLAG_LEVEL,
	FLAG_RAISED,
	FLAGS
};

static enum pop pop;
static enum flag flag;
static uint32_t store[2], latch; /* the address in the lowest byte */
static unsigned int n, lost;
static uint8_t flags_up;
static int at;          /* register accesses until the next code comes, -1 = none */
static uint32_t coming; /* that code */

static uint32_t code(uint8_t cmd)
{
	return 0xFF00u | (uint32_t)cmd << 16 | (uint32_t)(uint8_t)~cmd << 24;
}

static void arrive(uint32_t c, uint8_t flags)
{
	if (n == 2u) {
		lost++;
		return;
	}
	store[n] = c;
	n++;
	flags_up |= flags;
}

static void freed(void)
{
	if (n == 0u)
		return;
	n--;
	store[0] = store[1];
	if (n != 0u)
		flags_up |= IR_STATUS_DATA_VALID_MASK;
}

static void access(void)
{
	if (at >= 0 && at-- == 0)
		arrive(coming, IR_STATUS_DATA_VALID_MASK);
}

static uint8_t model_rd(uint16_t a)
{
	uint32_t head = n != 0u ? store[0] : 0u;
	uint8_t v = 0u;

	access();
	if (a == IR_STATUS_REG) {
		if (flag == FLAG_LEVEL)
			flags_up = (uint8_t)((flags_up & ~IR_STATUS_DATA_VALID_MASK) |
					     (n != 0u ? IR_STATUS_DATA_VALID_MASK : 0u));
		return flags_up;
	}
	if (a == IR_DATA0_REG)
		latch = head;
	if (a >= IR_DATA0_REG && a <= IR_DATA3_REG) {
		if (pop == POP_FIRST)
			head = latch;
		v = (uint8_t)(head >> 8 * (IR_DATA3_REG - a));
	}
	if ((pop == POP_FIRST && a == IR_DATA0_REG) || (pop == POP_LAST && a == IR_DATA3_REG) ||
	    (pop == POP_EXT && a == IR_DATA_EXT3_REG))
		freed();
	return v;
}

static void model_wr(uint16_t a, uint8_t v)
{
	access();
	if (a == IR_STATUS_REG)
		flags_up &= (uint8_t)~v;
}

#include "ip/ir/ir.c"

void ir_pin(void)
{
}

/* polls until nothing is left; the codes that came out, IR_GOT_* of each in @how */
static unsigned int polls(struct ir_code *out, uint8_t *how)
{
	struct ir_code c;
	unsigned int i, k = 0u;
	uint8_t flags, got;

	for (i = 0u; i < 8u; i++) {
		memset(&c, 0, sizeof(c));
		got = ir_poll(&c, &flags);
		if (got == IR_GOT_NONE)
			continue;
		if (k < 4u) {
			out[k] = c;
			how[k] = got;
		}
		k++;
	}
	return k;
}

static bool is(const struct ir_code *c, uint8_t cmd)
{
	return c->addr == 0u && c->addr_n == 0xFFu && c->cmd == cmd && c->cmd_n == (uint8_t)~cmd;
}

static void fresh(void)
{
	n = 0u;
	lost = 0u;
	flags_up = 0u;
	at = -1;
	latch = 0u;
}

static void test_form(void)
{
	struct ir_code c[4];
	uint8_t how[4];
	unsigned int k;
	int i;

	fresh();
	EXPECT(polls(c, how) == 0u, "pop %d flag %d: nothing there", pop, flag);
	arrive(code(0x18u), IR_STATUS_DATA_VALID_MASK);
	k = polls(c, how);
	EXPECT(k == 1u && is(&c[0], 0x18u) && how[0] == IR_GOT_CODE && flags_up == 0u,
	       "pop %d flag %d: one code: %u out", pop, flag, k);
	arrive(code(0x18u), IR_STATUS_DATA_VALID_MASK | IR_STATUS_REPEAT_MASK);
	k = polls(c, how);
	EXPECT(k == 1u && how[0] == IR_GOT_REPEAT, "pop %d flag %d: repeat code", pop, flag);
	arrive(code(0x18u), IR_STATUS_DATA_VALID_MASK);
	arrive(code(0x52u), IR_STATUS_DATA_VALID_MASK);
	k = polls(c, how);
	EXPECT(k == 2u && is(&c[0], 0x18u) && is(&c[1], 0x52u), "pop %d flag %d: two codes: %u out",
	       pop, flag, k);
	for (i = 0; i < 12; i++) {
		fresh();
		arrive(code(0x18u), IR_STATUS_DATA_VALID_MASK);
		coming = code(0x52u);
		at = i;
		k = polls(c, how);
		EXPECT(k == 2u && is(&c[0], 0x18u) && is(&c[1], 0x52u) && lost == 0u,
		       "pop %d flag %d: the second at access %d: %u out", pop, flag, i, k);
	}
}

int main(void)
{
	for (pop = POP_FIRST; pop < POPS; pop++) {
		for (flag = FLAG_LEVEL; flag < FLAGS; flag++)
			test_form();
	}
	return expect_summary("test_ir_poll");
}
