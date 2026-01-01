// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of what a chip that comes up in any state gets for its scale-down (ip/scaler/scaler.c
 * scaling_known): both filter tables through the port P00.26 / P00.27 with
 * every phase summing to the unit, and the low bits of both start phases cleared.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* the SFR bits and Timer2 bytes (chip_sfr.h declares them for SDCC only) */
#define TH2 0u
#define TL2 0u
static unsigned char EX1 = 1;
static unsigned char ET1 = 1;
static unsigned char TR1 = 1;
/* kernel/kirq.h wants the SFR bit as a type the host has not */
#define SILMA_KERNEL_KIRQ_H
static void k_int1_off(void)
{
}

static void k_int1_on(void)
{
}

static volatile uint8_t *model(uint16_t a);
#define REG8(a) (*model((uint16_t)(a)))

#include "ip/scaler/scaler.c"
#include "tests/host/expect.h"

#define LOG_MAX    256u
#define SD_ENTRIES 128u
#define SD_CHANCE  0xA5u /* what the entries hold before */
#define V_TABLE    130u  /* log entry of the first byte of table 2 */

/* what else scaler.c links with; the functions under test use none of it */
union work_arena work_arena;
const struct panel_profile panel;
uint16_t k_pass_tick;

uint8_t disp_sync_bob(uint16_t lines, uint16_t rest, uint16_t ih_total, struct sync_bob XDATA *out)
{
	(void)lines;
	(void)rest;
	(void)ih_total;
	(void)out;
	return E_ARG;
}

void long_div_far(void)
{
}

uint16_t k_now16(void)
{
	return 0u;
}

/* one access = one cell: every access of the table port is a write */
static struct {
	uint16_t reg;
	uint8_t val;
} port[LOG_MAX];
static unsigned int n;
static uint8_t cells[0x10000];
static uint8_t sd[SD_ENTRIES];

static volatile uint8_t *model(uint16_t a)
{
	if (a == SCALER_SD_COEF_CTRL_REG || a == SCALER_SD_COEF_DATA_REG) {
		if (n >= LOG_MAX - 1u)
			n = 0u;
		port[n].reg = a;
		return &port[n++].val;
	}
	if (a == SCALER_SD_DATA_REG)
		return &sd[cells[SCALER_SD_IDX_REG] % SD_ENTRIES];
	return &cells[a];
}

/* weight @w of the table at log entry @at, 12-bit two's complement */
static int weight(unsigned int at, unsigned int w)
{
	int v = port[at + 2u * w].val | port[at + 2u * w + 1u].val << 8;

	return v < 0x800 ? v : v - 0x1000;
}

static void check_tables(void)
{
	unsigned int i;
	unsigned int phase;
	unsigned int data = 0u;

	EXPECT(n == 3u + SCALER_COEF_TABLE_BYTES + SCALER_COEF_PHASES * 4u, "%u writes", n);
	if (n != 3u + SCALER_COEF_TABLE_BYTES + SCALER_COEF_PHASES * 4u)
		return; /* no tables to look at */
	EXPECT(port[0].reg == SCALER_SD_COEF_CTRL_REG && port[0].val == 0x80u,
	       "table 1 select %02X", port[0].val);
	EXPECT(port[V_TABLE - 1u].reg == SCALER_SD_COEF_CTRL_REG && port[V_TABLE - 1u].val == 0xC0u,
	       "table 2 select %02X", port[V_TABLE - 1u].val);
	EXPECT(port[n - 1u].reg == SCALER_SD_COEF_CTRL_REG && port[n - 1u].val == 0u,
	       "write enable left %02X", port[n - 1u].val);
	for (i = 0u; i < n; i++)
		data += port[i].reg == SCALER_SD_COEF_DATA_REG;
	EXPECT(data == n - 3u, "%u data bytes", data);
	for (phase = 0u; phase < SCALER_COEF_PHASES; phase++) {
		int h = 0;

		for (i = 0u; i < SCALER_COEF_TAPS; i++)
			h += weight(1u, i * SCALER_COEF_PHASES + phase);
		EXPECT(h == (int)SCALER_COEF_UNIT, "H phase %u sums to %d", phase, h);
		EXPECT(weight(V_TABLE, phase) == (int)(phase * 32u), "V phase %u next line %d",
		       phase, weight(V_TABLE, phase));
		EXPECT(weight(V_TABLE, phase) + weight(V_TABLE, SCALER_COEF_PHASES + phase) ==
			       (int)SCALER_COEF_UNIT,
		       "V phase %u sum", phase);
	}
}

int main(void)
{
	unsigned int i;

	memset(sd, SD_CHANCE, sizeof(sd));
	scaling_known();
	check_tables();
	for (i = 0x40u; i <= 0x45u; i++)
		EXPECT(i == 0x42u || sd[i] == 0u, "scale-down entry %02X left %02X", i, sd[i]);
	/* the self-test of the block and its clock keep what a reset gives them */
	EXPECT(sd[0x50] == SD_CHANCE && sd[0x51] == SD_CHANCE, "self-test %02X %02X", sd[0x50],
	       sd[0x51]);
	return expect_summary("test_scaler_sdcoef");
}
