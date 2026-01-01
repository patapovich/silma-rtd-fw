// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the EDID of a second HDMI connector (ip/ddc/ddc_second.c) with the bytes of the
 * board that has one: the first connector's EDID with another serial number and physical address,
 * with every set of the menu's blocks, and right checksums,
 * served only when the first one is served and the copy reads back. Runs from the repo root.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "port/compiler.h"

/* the register model: REG8(a) is an lvalue in the model (hal/reg.h takes ours) */
static uint8_t mem[0x10000];
static bool stuck; /* a cell of DDC RAM 3 that takes no value */
static uint16_t stuck_at;

static uint8_t *model(uint16_t a)
{
	static uint8_t cell;

	if (stuck && a == stuck_at) {
		cell = 0u;
		return &cell;
	}
	return &mem[a];
}

#define REG8(a) (*model((uint16_t)(a)))

/* kernel/kshared.h declares SDCC bit variables the host compiler has no type for */
#define SILMA_KERNEL_KSHARED_H
#include "lib/records.h"

static unsigned int errors;

void st_set_error(uint8_t code)
{
	(void)code;
	errors++;
}

#include "ip/ddc/ddc_second.c"
#include "lib/edid_feat.c"

#include "board.h"
#include "tests/host/expect.h"

#define RAM1   (&mem[0xE280])
#define RAM3   (&mem[0xE680])
#define SIZE   256u
#define EN1    0xFF2Cu
#define EN3    0xFE6Du
#define CFG3   0xFE6Eu
#define NACK3  0xFE72u
#define NACK   0x20u
#define SERVED 0x03u
#define KEPT   0xA5u

static uint8_t sum_of(const uint8_t *p)
{
	uint8_t s = 0u;
	unsigned int i;

	for (i = 0u; i < 128u; i++)
		s += p[i];
	return s;
}

static void fresh(uint8_t first)
{
	memset(mem, KEPT, sizeof(mem));
	memcpy(RAM1, board_edid, SIZE);
	mem[EN1] = first;
	mem[EN3] = 0x02u;
	errors = 0u;
	stuck = false;
}

/* the place of the physical address: behind the id of the HDMI block, by the blocks' lengths */
static unsigned int address_at(const uint8_t *e)
{
	unsigned int n = 132u;

	while (n < 128u + e[130] &&
	       ((e[n] >> 5) != 3u || e[n + 1] != 0x03u || e[n + 2] != 0x0Cu || e[n + 3] != 0u))
		n += 1u + (e[n] & 31u);
	return n + 4u;
}

static void test_address(void)
{
	unsigned int feat, i, at, other;

	for (feat = 0u; feat < 1u << EDID_FEATS; feat++) {
		fresh(SERVED);
		for (i = 128u; i < SIZE - 1u; i++)
			RAM1[i] = edid_feat_byte(board_edid, board_edid_feat, (uint8_t)feat,
						 (uint8_t)i);
		RAM1[SIZE - 1u] = 0u;
		RAM1[SIZE - 1u] = (uint8_t)(0u - sum_of(RAM1 + 128));
		ddc_second_edid();
		at = address_at(RAM1);
		other = 0u;
		for (i = 128u; i < SIZE - 1u; i++)
			other += RAM3[i] != RAM1[i];
		EXPECT(errors == 0u && RAM1[at] == 0x10u && RAM3[at] == 0x20u && other == 1u &&
			       sum_of(RAM3 + 128) == 0u,
		       "set %u: address %02X at %02X, %u others", feat, RAM3[at], at, other);
	}
}

static void test_served(void)
{
	unsigned int i, other = 0u;

	fresh(SERVED);
	ddc_second_edid();
	EXPECT(errors == 0u && mem[EN3] == SERVED && mem[NACK3] == 0u && mem[CFG3] == 0x74u,
	       "served, the NACK released: %02X %02X %02X", mem[EN3], mem[NACK3], mem[CFG3]);
	for (i = 0u; i < SIZE; i++)
		other += RAM3[i] != RAM1[i];
	EXPECT(other == 4u && RAM3[0x0C] == (uint8_t)(RAM1[0x0C] + 1u),
	       "serial number, address and both checksums differ, no other byte: %u", other);
	EXPECT(sum_of(RAM3) == 0u && sum_of(RAM3 + 128) == 0u, "both checksums");
	EXPECT(memcmp(RAM1, board_edid, SIZE) == 0 && mem[EN1] == SERVED,
	       "the first connector's is left alone");
	EXPECT(RAM3[-1] == KEPT && RAM3[SIZE] == KEPT, "256 bytes");
}

/* the menu changed the first one: the second one follows, and a carry stays inside its byte */
static void test_again(void)
{
	fresh(SERVED);
	ddc_second_edid();
	RAM1[0x0C] = 0xFFu;
	RAM1[0x7F] = 0u;
	RAM1[0x7F] = (uint8_t)(0u - sum_of(RAM1));
	RAM1[0x90] ^= 0x11u;
	RAM1[0xFF] = 0u;
	RAM1[0xFF] = (uint8_t)(0u - sum_of(RAM1 + 128));
	ddc_second_edid();
	EXPECT(errors == 0u && RAM3[0x0C] == 0u && RAM3[0x0D] == RAM1[0x0D] &&
		       RAM3[0x90] == RAM1[0x90] && sum_of(RAM3) == 0u && sum_of(RAM3 + 128) == 0u &&
		       mem[NACK3] == 0u,
	       "written again after a change of the first one");
}

static void test_not_served(void)
{
	static const uint16_t at[] = { 0xE680u + 0x08u, 0xE680u + 0x7Fu, 0xE680u + 0x80u };
	unsigned int i;

	fresh(0x02u);
	ddc_second_edid();
	EXPECT(mem[NACK3] == NACK && mem[EN3] == 0x02u && RAM3[0] == KEPT,
	       "the first one serves nothing: a NACK here too");
	for (i = 0u; i < ARRAY_LEN(at); i++) {
		fresh(SERVED);
		stuck = true;
		stuck_at = at[i];
		ddc_second_edid();
		EXPECT(errors == 1u && mem[NACK3] == NACK && mem[EN3] == 0x02u,
		       "a cell at %04X that takes no value: not served, an error", at[i]);
	}
}

int main(void)
{
	test_served();
	test_address();
	test_again();
	test_not_served();
	return expect_summary("test_ddc_second");
}
