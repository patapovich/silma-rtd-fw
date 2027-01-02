// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of scaler_watchdog_tripped() (ip/scaler/scaler.c) in an image without the frame
 * memory: the frame sync bit tells a trip of the display watchdog, no fault flag does. The
 * register values are those the board showed. With the frame memory:
 * test_fields_sense.c.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TH2 0u
#define TL2 0u
/* the SFR bits (chip_sfr.h declares them for SDCC only) */
static unsigned char EX1 = 1;
static unsigned char ET1 = 1;
static unsigned char TR1 = 1;
/* kernel/kirq.h wants the SFR bit as a type the host has not */
#define SILMA_KERNEL_KIRQ_H
static void k_int1_off(void)
{
	EX1 = 0;
}

static void k_int1_on(void)
{
	EX1 = 1;
}

static volatile uint8_t *model(uint16_t a);
#define REG8(a) (*model((uint16_t)(a)))

#include "ip/scaler/scaler.c"
#include "tests/host/expect.h"

/* what else scaler.c links with; the functions under test use none of it */
union work_arena work_arena;
const struct panel_profile panel;
const uint8_t scaler_coef_table[SCALER_COEF_TABLE_BYTES];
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

static uint8_t cells[0x10000];

static volatile uint8_t *model(uint16_t a)
{
	return &cells[a];
}

/* armed under a shown picture, no flag latched (the ones it wrote cleared them) */
static void picture_up(void)
{
	memset(cells, 0, sizeof(cells));
	scaler_watchdog_arm();
	memset(cells, 0, sizeof(cells));
	scaler_frame_sync(true);
	EXPECT(cells[DTG_CTRL_REG] == 0x0Bu, "a shown picture reads %02X", cells[DTG_CTRL_REG]);
	EXPECT(!scaler_watchdog_tripped(), "armed, the picture follows its input");
}

int main(void)
{
	picture_up();
	cells[SCALER_FAULT_STATUS_REG] = 0x20u;
	EXPECT(scaler_faults() != SCALER_FAULT_NONE, "a fault flag is up");
	EXPECT(!scaler_watchdog_tripped(), "a flag with the frame sync on is no trip");

	picture_up();
	cells[DTG_CTRL_REG] = 0x23u;
	EXPECT(scaler_faults() == SCALER_FAULT_NONE, "the flag is not there yet");
	EXPECT(scaler_watchdog_tripped(), "a trip without a flag");
	cells[MEAS_ONLINE_IRQ_RANGE_REG] = 0x20u;
	EXPECT(scaler_watchdog_tripped(), "a trip with its flag");

	scaler_frame_sync(false);
	EXPECT(!scaler_watchdog_tripped(), "a free run of our own");
	cells[DTG_CTRL_REG] = 0x23u;
	scaler_watchdog_disarm();
	EXPECT(!scaler_watchdog_tripped(), "disarmed");
	return expect_summary("test_scaler_trip");
}
