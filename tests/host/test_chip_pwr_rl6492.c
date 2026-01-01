// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the receiver power groups of the RL6492 (chip/rl6492/chip.c, seq/rx_power.tsv) on a
 * fake register space that looks at every write: no supply switch goes off before both isolations
 * of its group are on, none of these goes off before both switches report on, the writes into the
 * sleep come in the order of the factory firmware, and a switch whose flag
 * never comes ends the power-up with E_PWR_FLAG.
 */
#include <stdbool.h>
#include <string.h>
#define __bit unsigned char /* kernel/kshared.h */
#define __critical
#define __interrupt(n)
#define __at(a)
#define __naked
#include "hal/reg.h"
#include "tests/host/expect.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define ISO0       0x00F0u /* bit 0: the PHY group, 1 = normal */
#define ISO1       0x00F1u /* bit 6: the receiver group, 1 = normal */
#define RX_GROUP   0x6F26u
#define PHY_GROUP  0x6F29u
#define PHY_ANALOG 0x6F2Au
#define PHY_BIAS   0x1D15u /* bit 0: the low-voltage switch */

static uint8_t reg_mem[0x10000];
static uint32_t wrote[200];
static unsigned int writes;
static uint16_t dead; /* the group whose switches never report on */
static int delays;

static bool group(uint16_t a)
{
	return a == RX_GROUP || a == PHY_GROUP;
}

/* the flags of a group follow its switches */
static uint8_t get(uint16_t a)
{
	if (!group(a))
		return reg_mem[a];
	if (a == dead)
		return (uint8_t)(reg_mem[a] & 0x3Fu);
	return (uint8_t)((reg_mem[a] & 0x3Fu) | ((reg_mem[a] & 0x30u) << 2));
}

static bool rx_isolated(void)
{
	return (reg_mem[ISO1] & 0x40u) == 0u && (reg_mem[RX_GROUP] & 0x02u) != 0u;
}

static bool phy_isolated(void)
{
	return (reg_mem[ISO0] & 0x01u) == 0u && (reg_mem[PHY_GROUP] & 0x0Au) == 0x0Au;
}

static void put(uint16_t a, uint8_t v)
{
	uint8_t off = (uint8_t)(reg_mem[a] & (uint8_t)~v);
	bool any = group(a) || a == PHY_ANALOG || a == PHY_BIAS || a == ISO0 || a == ISO1;

	if (a == RX_GROUP && (off & 0x30u) != 0u)
		EXPECT(rx_isolated(), "receiver group cut before its isolation");
	if (((a == PHY_GROUP || a == PHY_ANALOG) && (off & 0x30u) != 0u) ||
	    (a == PHY_BIAS && (off & 0x01u) != 0u))
		EXPECT(phy_isolated() && rx_isolated(), "%04X cut before the isolation", a);
	if (a == RX_GROUP && (off & 0x02u) != 0u)
		EXPECT((get(a) & 0xF0u) == 0xF0u, "receiver group connected without its supply");
	if (a == PHY_GROUP && (off & 0x0Au) != 0u)
		EXPECT((get(a) & 0xF0u) == 0xF0u, "PHY group connected without its supply");
	if (any && reg_mem[a] != v && writes < ARRAY_SIZE(wrote))
		wrote[writes++] = (uint32_t)a << 8 | v;
	reg_mem[a] = v;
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

#undef reg_fwr
#define reg_fwr(F, v)            \
	put((uint16_t)(F##_REG), \
	    (uint8_t)((reg_mem[F##_REG] & F##_KEEP) | F##_FIXED | reg_fval(F, v)))

#include "chip/rl6492/chip.c"
#include "chip/rl6492/seq_tables.c"

void hal_delay_5us(uint8_t n)
{
	(void)n;
	delays++;
}

/* the interrupt tables of chip.c are no part of this test */
uint8_t seq_run(const uint8_t SEQ_CODE *table, const uint8_t XDATA *params,
		struct seq_ctx XDATA *ctx)
{
	(void)table;
	(void)params;
	(void)ctx;
	return SEQ_DONE;
}

/* the groups after a reset: off and isolated */
static void start(void)
{
	memset(reg_mem, 0, sizeof(reg_mem));
	reg_mem[RX_GROUP] = 0x02u;
	reg_mem[PHY_GROUP] = 0x0Au;
	chip_pwr.phase = PH_SWITCHES;
	dead = 0u;
	writes = 0u;
	delays = 0;
}

static void up(void)
{
	EXPECT(chip_pwr_up_step(CHIP_PWR_HDMI_RX) == T_PWR_SETTLE_MS, "the settle time");
	EXPECT(chip_pwr_up_step(CHIP_PWR_HDMI_RX) == STEP_DONE, "up");
	EXPECT(chip_pwr_is_up(CHIP_PWR_HDMI_RX), "the end check");
}

/* without the bits of groups that Silma leaves alone */
static const uint32_t down[] = {
	0x00F100u, 0x6F2632u, 0x00F000u, 0x6F293Au, 0x6F2612u,
	0x6F2602u, 0x1D1500u, 0x6F2A00u, 0x6F291Au, 0x6F290Au,
};

static void test_down(void)
{
	unsigned int i;

	start();
	up();
	writes = 0u;
	chip_pwr_down(CHIP_PWR_HDMI_RX);
	EXPECT(writes == ARRAY_SIZE(down), "%u writes into the sleep", writes);
	for (i = 0u; i < ARRAY_SIZE(down) && i < writes; i++)
		EXPECT(wrote[i] == down[i], "write %u is %06X", i, (unsigned int)wrote[i]);
	EXPECT(!chip_pwr_is_up(CHIP_PWR_HDMI_RX), "down");
	up(); /* and back */
}

static void test_dead(uint16_t a)
{
	start();
	dead = a;
	EXPECT(chip_pwr_up_step(CHIP_PWR_HDMI_RX) == STEP_FAIL, "%04X: no flag, no group", a);
	EXPECT(chip_pwr_error() == E_PWR_FLAG, "%04X: error %02X", a, chip_pwr_error());
	EXPECT(delays == (int)PWR_FLAG_POLLS, "%04X: %d waits", a, delays);
	EXPECT(rx_isolated(), "%04X: still isolated", a);
}

int main(void)
{
	test_down();
	test_dead(RX_GROUP);
	test_dead(PHY_GROUP);
	return expect_summary("test_chip_pwr_rl6492");
}
