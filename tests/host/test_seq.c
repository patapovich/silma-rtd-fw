// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the step-table sequencer (lib/seq.c) on a fake register space: every opcode, the
 * resume after a wait, the POLL timeout count and error code, an unknown opcode, and every
 * generated table of chip/rl6492/seq_tables.c played to its end.
 *
 * lib/seq.c is included here with XBYTE() redirected to fake_reg(), which logs each access
 * address (a read-modify-write logs its address twice) and returns the byte in reg_mem[].
 * hal_delay_5us() counts 5 us units in t5 and can make a register match a poll at a set time.
 */
#include <stdio.h>
#include <string.h>
#include "hal/delay.h"
#include "hal/reg.h"
#include "tests/host/expect.h"

static uint8_t reg_mem[0x10000];
static uint16_t acc_log[64];
static unsigned int acc_n;
static unsigned long t5;
static unsigned long flip_at;
static uint16_t flip_addr;
static uint8_t flip_val;

static volatile uint8_t *fake_reg(uint16_t a)
{
	if (acc_n < ARRAY_LEN(acc_log))
		acc_log[acc_n] = a;
	acc_n++;
	return &reg_mem[a];
}

#undef XBYTE
#define XBYTE(a) (*fake_reg((uint16_t)(a)))

void hal_delay_5us(uint8_t n)
{
	t5 += n;
	if (flip_at && t5 >= flip_at)
		reg_mem[flip_addr] = flip_val;
}

#include "lib/seq.c"
#include "chip_seq.h"

static void reset(void)
{
	memset(reg_mem, 0, sizeof(reg_mem));
	acc_n = 0;
	t5 = 0;
	flip_at = 0;
}

static int log_is(const uint16_t *want, unsigned int n)
{
	return acc_n == n && memcmp(acc_log, want, n * sizeof(want[0])) == 0;
}

/* the step tables below are laid out one step per line (clang-format would join them) */

static void test_writes(void)
{
	/* test vector, one step per line */
	/* clang-format off */
	static const uint8_t t[] = {
		SEQ_OP_W,    0x9D, 0x61, 0xE3,		/* write */
		SEQ_OP_WP,   0x9D, 0x62, 1,		/* params[1] */
		SEQ_OP_RMW,  0x9D, 0xA0, 0x01, 0x01,	/* set bit 0 */
		SEQ_OP_RMWP, 0x9D, 0xA1, 0x0F, 0,	/* low nibble from params[0] */
		SEQ_OP_END,
	};
	/* clang-format on */
	static const uint8_t pr[] = { 0x3C, 0x77 };
	static const uint16_t want[] = { 0x9D61, 0x9D62, 0x9DA0, 0x9DA0, 0x9DA1, 0x9DA1 };
	struct seq_ctx c;

	reset();
	reg_mem[0x9DA0] = 0xF0;
	reg_mem[0x9DA1] = 0xA5;
	seq_start(&c);
	EXPECT(seq_run(t, pr, &c) == SEQ_DONE, "writes: DONE");
	EXPECT(reg_mem[0x9D61] == 0xE3 && reg_mem[0x9D62] == 0x77, "W / WP values");
	EXPECT(reg_mem[0x9DA0] == 0xF1, "RMW: 0x%02X", reg_mem[0x9DA0]);
	EXPECT(reg_mem[0x9DA1] == 0xAC, "RMWP: 0x%02X", reg_mem[0x9DA1]);
	EXPECT(log_is(want, 6), "writes: access order (%u accesses)", acc_n);
	EXPECT(t5 == 0, "writes: no delay");
}

static void test_waits(void)
{
	/* test vector, one step per line */
	/* clang-format off */
	static const uint8_t t[] = {
		SEQ_OP_W, 0x80, 0x01, 0x11,
		SEQ_OP_WAIT_MS, 0x2D, 0x01,	/* 301 ms */
		SEQ_OP_W, 0x80, 0x02, 0x22,
		SEQ_OP_WAIT_MSP, 2,
		SEQ_OP_W, 0x80, 0x03, 0x33,
		SEQ_OP_END,
	};
	/* clang-format on */
	static const uint8_t pr[] = { 0, 0, 45 };
	struct seq_ctx c;

	reset();
	seq_start(&c);
	EXPECT(seq_run(t, pr, &c) == SEQ_WAIT && c.wait_ms == 301, "WAIT_MS: %u", c.wait_ms);
	EXPECT(reg_mem[0x8001] == 0x11 && reg_mem[0x8002] == 0,
	       "WAIT_MS: stops before the next step");
	EXPECT(seq_run(t, pr, &c) == SEQ_WAIT && c.wait_ms == 45, "WAIT_MSP: %u", c.wait_ms);
	EXPECT(reg_mem[0x8002] == 0x22 && reg_mem[0x8003] == 0, "WAIT_MSP: resumed after the wait");
	EXPECT(seq_run(t, pr, &c) == SEQ_DONE && reg_mem[0x8003] == 0x33, "resumed to END");
	EXPECT(acc_n == 3 && t5 == 0, "waits: 3 accesses, no busy wait");
}

static void test_wait_us(void)
{
	static const uint8_t us[] = { 0, 1, 5, 6, 50 };
	static const unsigned long units[] = { 0, 1, 1, 2, 10 };
	uint8_t t[] = { SEQ_OP_WAIT_US, 0, SEQ_OP_END };
	struct seq_ctx c;
	unsigned int i;

	for (i = 0; i < sizeof(us); i++) {
		reset();
		t[1] = us[i];
		seq_start(&c);
		EXPECT(seq_run(t, NULL, &c) == SEQ_DONE && t5 == units[i], "WAIT_US %u: %lu x 5 us",
		       us[i], t5);
	}
}

/* POLL 0x9DB0 bit 3 == 1 with the timeout tmo, error code 0x42, then one write */
static uint8_t poll(uint16_t tmo, struct seq_ctx *c)
{
	/* test vector, one step per line */
	/* clang-format off */
	const uint8_t t[] = {
		SEQ_OP_POLL, 0x9D, 0xB0, 0x08, 0x08, (uint8_t)tmo, (uint8_t)(tmo >> 8), 0x42,
		SEQ_OP_W, 0x80, 0x10, 0x5A,
		SEQ_OP_END,
	};
	/* clang-format on */

	seq_start(c);
	return seq_run(t, NULL, c);
}

static void test_poll(void)
{
	static const uint16_t tmo[] = { 0, 1, 5, 12, 1000, 0xFFFF };
	static const unsigned long units[] = { 0, 1, 1, 3, 200, 13107 };
	struct seq_ctx c;
	unsigned int i;

	reset();
	reg_mem[0x9DB0] = 0xF7 | 0x08;
	EXPECT(poll(1000, &c) == SEQ_DONE && t5 == 0 && acc_n == 2, "POLL: match at once");
	for (i = 0; i < ARRAY_LEN(tmo); i++) {
		reset();
		reg_mem[0x9DB0] = 0xF7;
		c.err = 0;
		EXPECT(poll(tmo[i], &c) == SEQ_ERR && c.err == 0x42, "POLL tmo %u: ERR 0x42",
		       tmo[i]);
		/* at least tmo us: ceil(tmo / 5) waits, a read before and after each */
		EXPECT(t5 == units[i] && t5 * 5 >= tmo[i], "POLL tmo %u: %lu x 5 us", tmo[i], t5);
		EXPECT(acc_n == units[i] + 1 && reg_mem[0x8010] == 0,
		       "POLL tmo %u: %u reads, no write", tmo[i], acc_n);
	}
	reset();
	flip_at = 2;
	flip_addr = 0x9DB0;
	flip_val = 0x08;
	EXPECT(poll(1000, &c) == SEQ_DONE && t5 == 2 && reg_mem[0x8010] == 0x5A,
	       "POLL: match after 2 waits, next step runs (%lu)", t5);
}

static void test_bad_op(void)
{
	static const uint8_t t[] = { SEQ_OP_W, 0x80, 0x20, 0x01, 9, SEQ_OP_W, 0x80, 0x21, 0x01 };
	struct seq_ctx c;

	reset();
	seq_start(&c);
	EXPECT(seq_run(t, NULL, &c) == SEQ_ERR && c.err == SEQ_E_OP,
	       "unknown opcode: ERR SEQ_E_OP");
	EXPECT(reg_mem[0x8020] == 1 && reg_mem[0x8021] == 0, "unknown opcode: stops there");
}

/* every generated table (chip/rl6492/seq_tables.h; add new tables here) plays to END */
static void test_tables(void)
{
	static const struct {
		const char *name;
		const uint8_t *t;
	} tabs[] = {
		{ "aux_phy", seq_aux_phy },       { "aux_hpd", seq_aux_hpd },
		{ "hpd_on", seq_hpd_on },         { "aux_end", seq_aux_end },
		{ "video_msa", seq_video_msa },   { "video_pixgen", seq_video_pixgen },
		{ "tx_off", seq_tx_off },         { "tx_safe_off", seq_tx_safe_off },
		{ "tx_cmu_cfg", seq_tx_cmu_cfg }, { "tx_phy_on", seq_tx_phy_on },
		{ "lt_bist", seq_lt_bist },
	};
	struct seq_ctx c;
	unsigned int i;
	unsigned int k;
	uint8_t r;

	for (i = 0; i < ARRAY_LEN(tabs); i++) {
		reset();
		seq_start(&c);
		for (k = 0; k < 16; k++) {
			r = seq_run(tabs[i].t, NULL, &c);
			if (r != SEQ_WAIT)
				break;
		}
		EXPECT(r == SEQ_DONE && acc_n > 0, "table %s: %u, %u accesses", tabs[i].name, r,
		       acc_n);
	}
}

int main(void)
{
	test_writes();
	test_waits();
	test_wait_us();
	test_poll();
	test_bad_op();
	test_tables();
	return expect_summary("seq");
}
