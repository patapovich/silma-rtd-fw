// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of ip/hdmi_rx/phy_feed.c: start values of the taps from the recorded limits, on both
 * ports of the RL6432. The read-back registers answer by the lane and limit chosen.
 */
#include <stdio.h>
#include <string.h>

#include "port3_host.h"

#include "ip/hdmi_rx/phy_feed.c"
#include "tests/host/expect.h"

#define PAGE1  0x7A00u
#define PAGE2  0x7C00u
#define CELLS  0x100u
#define LIMITS 32u
#define NOTES  128u
#define LANES  HDMIRX_PHY_LANES
#define STEPS  4u /* writes of a lane that gets new start values: tap 2, tap 1, load on and off */

/* the same places on both pages */
#define LANE_TAP1(l) ((uint8_t)(LO8(RXPHY_DFE_L0_INIT3_REG) + ((l) << 4)))
#define LANE_TAP2(l) ((uint8_t)(LO8(RXPHY_DFE_L0_INIT4_REG) + ((l) << 4)))
#define LANE_LOAD(l) ((uint8_t)(LO8(RXPHY_DFE_L0_LOAD_REG) + ((l) << 4)))

uint8_t port3_ex0;
__bit hdmirx_on_port3;

static uint8_t mem[2][CELLS];
static uint8_t limit[LANES + 1u][LIMITS]; /* what the PHY recorded */
static uint16_t note[NOTES];              /* accesses: place, value after it */
static uint16_t notes;
static uint8_t *last;
static uint8_t last_at;
static uint16_t strays;

static void note_last(void)
{
	if (last && notes < NOTES)
		note[notes++] = (uint16_t)((last_at << 8) | *last);
	last = NULL;
}

uint8_t *port3_cell(uint16_t a)
{
	uint8_t *m = mem[hdmirx_on_port3];
	uint8_t at = LO8(a);

	note_last();
	if ((a & 0xFF00u) != (hdmirx_on_port3 ? PAGE2 : PAGE1))
		strays++;
	if (at == LO8(RXPHY_DFE_READ_LIMIT_REG)) {
		uint8_t pick = m[LO8(RXPHY_DFE_READ_LANE_REG)];

		m[at] = limit[pick >> 6][(pick >> 1) & 0x1Fu];
	}
	last = &m[at];
	last_at = at;
	return last;
}

/* the writes to the start values and loads, in order, against what the limits ask for */
static void feed_case(uint8_t port, const uint8_t *four, uint8_t two)
{
	uint16_t want[LANES * STEPS];
	uint16_t got[NOTES] = { 0u };
	uint16_t n = 0u;
	uint16_t k = 0u;
	uint16_t i;
	uint8_t lane;

	memset(mem, 0x0F, sizeof(mem));
	memset(limit, 0x3F, sizeof(limit));
	hdmirx_on_port3 = port;
	notes = 0u;
	for (lane = 0u; lane < LANES; lane++) {
		limit[lane][4] = four[lane];
		limit[lane][2] = (uint8_t)(two + lane);
		if (four[lane] < 0x10u)
			continue;
		want[n++] = (uint16_t)((LANE_TAP2(lane) << 8) | 0x06u);
		want[n++] =
			(uint16_t)((LANE_TAP1(lane) << 8) | ((four[lane] + two + lane) & 0x3Fu));
		want[n++] = (uint16_t)((LANE_LOAD(lane) << 8) | 0x06u);
		want[n++] = (uint16_t)(LANE_LOAD(lane) << 8);
	}
	hdmirx_phy_record(true);
	note_last();
	EXPECT(mem[port][LO8(RXPHY_DFE_READ_LANE_REG)] == 0x01u, "port %u: recording", port);
	hdmirx_phy_record(false);
	note_last();
	EXPECT(mem[port][LO8(RXPHY_DFE_READ_LANE_REG)] == 0x00u, "port %u: recording off", port);
	hdmirx_phy_feed();
	note_last();
	for (i = 0u; i < notes; i++) {
		uint8_t at = (uint8_t)(note[i] >> 8);

		if (at != LO8(RXPHY_DFE_READ_LANE_REG) && at != LO8(RXPHY_DFE_READ_LIMIT_REG))
			got[k++] = note[i];
	}
	EXPECT(k == n && !memcmp(got, want, n * sizeof(got[0])), "port %u: %u writes, %u wanted",
	       port, k, n);
	EXPECT(!(mem[port][LO8(RXPHY_DFE_READ_LANE_REG)] & 1u), "port %u: recording stays off",
	       port);
	EXPECT(strays == 0u, "port %u: %u accesses on another page", port, strays);
}

int main(void)
{
	static const uint8_t low[LANES] = { 0x0Cu, 0x00u, 0x0Fu };
	static const uint8_t high[LANES] = { 0x10u, 0x15u, 0x1Fu };
	static const uint8_t mixed[LANES] = { 0x0Fu, 0x10u, 0x0Fu };
	uint8_t port;

	for (port = 0u; port < 2u; port++) {
		feed_case(port, low, 1u);
		feed_case(port, high, 1u);
		feed_case(port, mixed, 0u);
		feed_case(port, high, 0x28u); /* the sum stays in the six bits of the field */
	}
	return expect_summary("test_phy_feed");
}
