// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The board's DPCD capability table into the DP receiver's DPCD memory (DP build only). Once per
 * receiver set-up, called by ip/dp_rx/dp_rx.c, and the lane count again at a DP Configure
 * (ip/typec/typec.c); in a code bank with the table, because the area of the receiver is full
 * (spec/build/modules.tsv).
 */
#include "ip/dp_rx/dp_caps.h"
#include "chip_fields.h"
#include "dpcd_caps.h" /* the board's capability stream */
#include "hal/reg.h"
#include "lib/dpcd.h"

/*
 * a run head of the capability stream: the count, then the address bits 19:16, 15:8 and 7:0
 * (of tools/gen_dpcd.py, which writes the stream in this order)
 */
#define RUN_HI   1u
#define RUN_MID  2u
#define RUN_LO   3u
#define RUN_HEAD 4u

/*
 * Point the DPCD access port at a 20-bit address. The port counts up by itself after every data
 * access (auto-increment on, set by dprx_aux_init()).
 */
static void caps_port_at(uint8_t hi, uint8_t mid, uint8_t lo)
{
	reg_fwr_rt(DPRX_DPCD_ADDR_HI_ADDR_PORT_H, hi);
	reg_wr(DPRX_DPCD_ADDR_MID_REG, mid);
	reg_wr(DPRX_DPCD_ADDR_LO_REG, lo);
}

#if SILMA_DEBUG
/* DPCD 0x68028-0x68029 (HDCP capability and status) as found before the table's load */
static uint8_t XDATA dp_hdcp[2];
#define HDCP_CAPS_HI 0x06u   /* DP1.2 the HDCP capability cell 0x68028: address bits 19:16 */
#define HDCP_CAPS_LO 0x8028u /* DP1.2 and bits 15:0; the status cell follows */
/* what the two HDCP cells hold before the table's load */
static void dbg_hdcp(void)
{
	caps_port_at(HDCP_CAPS_HI, HI8(HDCP_CAPS_LO), LO8(HDCP_CAPS_LO));
	dp_hdcp[0] = reg_rd(DPRX_DPCD_DATA_REG);
	dp_hdcp[1] = reg_rd(DPRX_DPCD_DATA_REG);
}
#else
#define dbg_hdcp() ((void)0)
#endif

/*
 * Load the board's DPCD capability stream (board/pcb800869/dpcd_caps.h): runs of a byte count, the
 * address bits 19:16, 15:8 and 7:0, then the bytes; a count of 0 ends it. The factory firmware
 * loads its own table at 394-399 ms of its boot, byte by byte; the values are Silma's
 * (spec/dp/dpcd_caps.tsv).
 */
void dprx_caps_load(void) BANKED
{
	const uint8_t CODE *s = board_dpcd_caps;
	uint8_t n;

	dbg_hdcp();
	for (n = *s; n != 0u; n = *s) {
		caps_port_at(s[RUN_HI], s[RUN_MID], s[RUN_LO]);
		s += RUN_HEAD;
		for (; n != 0u; n--) {
			reg_wr(DPRX_DPCD_DATA_REG, *s);
			s++;
		}
	}
}

/* DPCD 0x2200-0x220F: the copy of the capabilities at 0x0000 (spec/dp/dpcd_caps.tsv) */
#define CAPS_COPY_MID 0x22u /* DP1.2 the copy's address bits 15:8 */
#define LANES_PIN_D   2u

/* the lane count field of a capability block, its flag bits stay */
static void lanes_cell(uint8_t mid, uint8_t lanes)
{
	caps_port_at(0u, mid, DPCD_MAX_LANE_COUNT);
	lanes |= (uint8_t)(reg_rd(DPRX_DPCD_DATA_REG) & (uint8_t)~DPCD_MAX_LANE_COUNT_M);
	caps_port_at(0u, mid, DPCD_MAX_LANE_COUNT);
	reg_wr(DPRX_DPCD_DATA_REG, lanes);
}

void dprx_lanes_offer(void) BANKED
{
	uint8_t lanes = DPCD_LANES_MAX;

	/* one of the outer lanes terminated and the other not: two lanes (chip_dp_lanes()) */
	if ((reg_ftest(DPRX_COMBO_LANES_LANE3_Z0_EN) != 0u) !=
	    (reg_ftest(DPRX_COMBO_LANES_LANE0_Z0_EN) != 0u))
		lanes = LANES_PIN_D;
	lanes_cell(0u, lanes);
	lanes_cell(CAPS_COPY_MID, lanes);
}
