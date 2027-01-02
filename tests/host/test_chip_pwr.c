// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the power groups of the RL6432 (chip/rl6432/chip.c, ip/pwr/pwr_group_rl6432.c,
 * spec/chip/rl6432/power.md "Order") on a fake register space that keeps every write: the order of
 * the factory firmware into the sleep and out of it, isolation on before a
 * switch goes off and off only after both flags, nothing of it at a start, where the groups are on,
 * and a switch whose flag never comes: the wait ends.
 */
#include <stdbool.h>
#include <string.h>
#define __bit unsigned char /* kernel/kshared.h, ip/hdmi_rx/port3.h */
#define __critical
#define __interrupt(n)
#define __at(a)
#define __naked
extern unsigned char P1_1; /* the second connector's hot plug: a port bit of the MCU */
#include "hal/reg.h"
#include "tests/host/expect.h"

#define LOG_MAX       200
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static uint8_t reg_mem[0x10000];
static struct {
	uint16_t a;
	uint8_t v;
} wrote[LOG_MAX];
static int writes;
static uint16_t dead; /* the group whose switch never reports on */
static int delays;

unsigned char P1_1;
unsigned char hdmirx_on_port3;

void put(uint16_t a, uint8_t v)
{
	reg_mem[a] = v;
	if (writes < LOG_MAX) {
		wrote[writes].a = a;
		wrote[writes].v = v;
	}
	writes++;
}

static bool group(uint16_t a)
{
	return a == 0xC00Au || a == 0x6F26u || (a >= 0x6F20u && a <= 0x6F23u);
}

/* the flags of a group follow its switches */
uint8_t get(uint16_t a)
{
	if (group(a) && a != dead)
		return (uint8_t)((reg_mem[a] & 0x3Fu) | ((reg_mem[a] & 0x30u) << 2));
	return group(a) ? (uint8_t)(reg_mem[a] & 0x3Fu) : reg_mem[a];
}

#undef REG8
#define REG8(a) (reg_mem[(uint16_t)(a)])
#undef reg_wr
#define reg_wr(a, v) put((a), (uint8_t)(v))
#undef reg_wr_byte
#define reg_wr_byte(R, v) put(R##_REG, (uint8_t)(v))
#undef reg_rd
#define reg_rd(a) get(a)
#undef reg_upd
#define reg_upd(a, m, v) put((a), (uint8_t)((reg_mem[a] & (uint8_t)~(m)) | (v)))

#include "ip/pwr/pwr_group_rl6432.c"
#include "chip/rl6432/chip.c"
#include "chip/rl6432/seq_tables.c"

void hal_delay_5us(uint8_t n)
{
	(void)n;
	delays++;
}

/* the steps of the tables of chip.c on the registers above; lib/seq.c has a test of its own */
uint8_t seq_run(const uint8_t SEQ_CODE *table, const uint8_t XDATA *params,
		struct seq_ctx XDATA *ctx)
{
	const uint8_t *p = table + ctx->pos;
	uint16_t a;
	int us;

	(void)params;
	for (; *p != SEQ_OP_END; p += p[0] == SEQ_OP_RMW ? 5 : 8) {
		a = (uint16_t)(p[1] << 8 | p[2]);
		if (p[0] == SEQ_OP_RMW) {
			reg_upd(a, p[3], p[4]);
			continue;
		}
		EXPECT(p[0] == SEQ_OP_POLL, "no step %u in these tables", p[0]);
		for (us = p[5] | p[6] << 8; us > 0 && (reg_rd(a) & p[3]) != p[4]; us -= 5)
			delays++;
		if (us <= 0) {
			ctx->err = p[7];
			ctx->pos = (uint16_t)(p + 8 - table);
			return SEQ_ERR;
		}
	}
	return SEQ_DONE;
}

/* what the board has after a start, with a picture or without */
static void start(void)
{
	static const uint16_t on[] = { 0xC00Au, 0x6F26u, 0x6F20u, 0x6F21u, 0x6F22u, 0x6F23u };
	unsigned int i;

	memset(reg_mem, 0, sizeof(reg_mem));
	for (i = 0; i < ARRAY_SIZE(on); i++)
		reg_mem[on[i]] = 0x30u;
	reg_mem[BOARD_PIN_GA_SUPPLY_REG] = 1u;
	chip_pwr.phase = PH_CHECK;
	writes = 0;
	delays = 0;
}

/* the writes to the groups and their isolation, in this order; others are left out */
static void order(const char *what, const uint32_t *want, int n)
{
	int i, k = 0;

	for (i = 0; i < writes && i < LOG_MAX; i++) {
		uint16_t a = wrote[i].a;

		if (!group(a) && a != 0x00F0u && a != 0x00F1u && a != 0x0009u &&
		    a != BOARD_PIN_GA_SUPPLY_REG)
			continue;
		EXPECT(k < n && want[k] == ((uint32_t)a << 8 | wrote[i].v),
		       "%s: write %d is %04X=%02X", what, k, a, wrote[i].v);
		k++;
	}
	EXPECT(k == n, "%s: %d writes, not %d", what, k, n);
}

static const uint32_t down[] = {
	0x00F008u,                                                        /* B, analog */
	0x00F14Fu,                                                        /* the five others */
	0xC00A32u, 0x6F2632u, 0x6F2132u, 0x6F2232u, 0x6F2332u, 0x6F2032u, /* digital */
	0xC00A12u, 0xC00A02u, 0x6F2612u, 0x6F2602u, 0x6F2112u, 0x6F2102u, /* strong, weak */
	0x6F2212u, 0x6F2202u, 0x6F2312u, 0x6F2302u, 0x6F2012u, 0x6F2002u,
};

static const uint32_t down_a[] = { 0x00F018u, 0x000902u, 0xFE2000u };

static const uint32_t up_first[] = {
	0xC00A03u, 0x6F2603u, 0x6F2203u, 0x6F2303u, 0x6F2003u, 0x6F2103u, 0xFE2001u,
	0xC00A13u, 0xC00A33u, 0x6F2613u, 0x6F2633u, 0x6F2213u, 0x6F2233u, 0x6F2313u,
	0x6F2333u, 0x6F2013u, 0x6F2033u, 0x6F2113u, 0x6F2133u,
};

static const uint32_t up_then[] = {
	0xFE2001u, 0x000900u, 0x00F008u, /* group A */
	0xC00A31u, 0x6F2631u, 0x6F2231u, 0x6F2331u, 0x6F2031u, 0x6F2131u, 0x00F000u,
	0x00F100u, 0xC00A30u, 0x6F2630u, 0x6F2230u, 0x6F2330u, 0x6F2030u, 0x6F2130u,
};

#define ORDER(what, w) order(what, w, (int)(sizeof(w) / sizeof((w)[0])))

static void test_start(void)
{
	start();
	EXPECT(chip_pwr_up_step(CHIP_PWR_HDMI_RX) == T_REF_MS, "%s", "start: the clocks at once");
	order("start", down, 0);
	EXPECT(delays == 0, "start: %d waits for a flag", delays);
	EXPECT(chip_pwr_up_step(CHIP_PWR_HDMI_RX) == STEP_DONE, "%s", "start: done");
	EXPECT(chip_pwr_up_step(CHIP_PWR_DISPLAY) == STEP_FAIL, "%s", "group A is another's");
}

static void test_sleep(void)
{
	start();
	chip_pwr_down(CHIP_PWR_HDMI_RX);
	ORDER("down", down);
	EXPECT(!chip_pwr_is_up(CHIP_PWR_HDMI_RX), "%s", "down: says so");
	writes = 0;
	chip_pwr_down(CHIP_PWR_DISPLAY);
	ORDER("down, group A", down_a);
	writes = 0;
	EXPECT(chip_pwr_up_step(CHIP_PWR_HDMI_RX) == T_GROUP_A_MS, "%s", "up: the wait");
	ORDER("up", up_first);
	writes = 0;
	EXPECT(chip_pwr_up_step(CHIP_PWR_HDMI_RX) == T_REF_MS, "%s", "up: the clocks follow");
	ORDER("up, connected", up_then);
	EXPECT(chip_pwr_up_step(CHIP_PWR_HDMI_RX) == STEP_DONE, "%s", "up: done");
}

/* a turn to the other connector switches nothing */
static void test_again(void)
{
	start();
	(void)chip_pwr_up_step(CHIP_PWR_HDMI_RX);
	writes = 0;
	chip_pwr_again();
	EXPECT(chip_pwr_up_step(CHIP_PWR_HDMI_RX) == T_REF_MS, "%s", "again: from the first step");
	order("again", down, 0);
}

/*
 * a switch that never reports on: each of its two waits ends, the others go on as ever, and only
 * the receiver's own group stops the receiver
 */
static void test_dead_switch(void)
{
	uint16_t a;

	for (a = PWR_RXPORT_THIRD_GROUP_REG; a <= PWR_HDMIRX_GROUP_REG; a += 4u) {
		start();
		chip_pwr_down(CHIP_PWR_HDMI_RX);
		dead = a;
		delays = 0;
		writes = 0;
		EXPECT(chip_pwr_up_step(CHIP_PWR_HDMI_RX) == T_GROUP_A_MS, "dead %04X: wait", a);
		EXPECT(delays == 2 * 50, "dead %04X: %d looks at two flags", a, delays);
		ORDER("dead, up", up_first);
		if (a == PWR_HDMIRX_GROUP_REG)
			EXPECT(chip_pwr_up_step(CHIP_PWR_HDMI_RX) == STEP_FAIL &&
				       chip_pwr_error() == E_PWR,
			       "dead %04X: the receiver says so", a);
		else
			EXPECT(chip_pwr_up_step(CHIP_PWR_HDMI_RX) == T_REF_MS,
			       "dead %04X: the receiver works", a);
		dead = 0u;
	}
}

int main(void)
{
	test_start();
	test_sleep();
	test_again();
	test_dead_switch();
	return expect_summary("test_chip_pwr");
}
