// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel service: are the panel's data in this image whole and fit to be used (spec/edp/
 * panel_block.md, design:panel-block). One call at start, before any of them reaches a register and
 * before the panel's supply can go on. First the head and the sum, then the values that could hurt
 * a panel or that the code cannot count with. The bounds are constants of the code: a block with a
 * right sum is held against them too. tools/gen_panel.py makes the same checks when it writes the
 * block, so a build stops there and not on the board.
 */
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/dpcd.h"
#include "lib/long_div.h"
#include "lib/panel.h"
#include "lib/records.h"
#include "svc/svc_panel_int.h"

/* (spec/edp/panel_block.md): the panel's logic has to discharge before its supply returns */
#define FLOOR_OFF_MS 500u
/* (spec/edp/panel_block.md): no light without a picture, at both ends of it */
#define FLOOR_LIGHT_MS 50u
#define CEIL_WAIT_MS   5000u   /* no wait of the power sequence is as long */
#define WAITS          7u      /* t_vcc_settle.. t_vcc_off_min of struct panel_profile */
#define TOTAL_OVER     0xE000u /* a total of the display timing generator has 13 bits */
#define DCLK_MIN_KHZ   25000UL /* the slowest plain video clock */
#define LANES_ALL      4u
#define BPC_MIN        6u
#define BPC_MAX        10u /* 6, 8 and 10 bits per colour */
#define KHZ_TOP        16u /* the first of three bytes */
#define HALF(n)        ((uint8_t)((n) >> 1))

/* the CRC of slog_crc16() (lib/settings_log.c, bank 6), here over the image */
/* CRC-16/CCITT-FALSE (spec/edp/panel_block.md), both bytes of its start value */
#define SUM_INIT 0xFFu
STATIC_ASSERT(sizeof(struct panel_profile) <= U8_MAX, "its size is one byte");

/* no XDATA of its own, the DP images have none left. LDIV of the clock stands first */
struct data_work {
	struct long_div dv;
	const uint16_t CODE *t;
	uint8_t hi, lo, x; /* sum_wrong() */
};

WORK_ARENA_FITS(struct data_work);
LONG_DIV_FIRST(struct data_work, dv);
#define W (*WORK_ARENA(struct data_work))

static uint8_t sum_wrong(void)
{
	const uint8_t CODE *p = (const uint8_t CODE *)&panel;

	W.hi = SUM_INIT;
	W.lo = SUM_INIT;
	do {
		W.x = W.hi ^ *p++;
		W.x ^= (uint8_t)(W.x >> 4u);
		W.hi = (uint8_t)(W.lo ^ (uint8_t)(W.x << 4u) ^ (uint8_t)(W.x >> 3u));
		W.lo = (uint8_t)((uint8_t)(W.x << 5u) ^ W.x);
	} while (p != (const uint8_t CODE *)&panel.sum);
	return (uint8_t)((W.hi ^ HI8(panel.sum)) | (W.lo ^ LO8(panel.sum)));
}

/* the waits that protect the panel, and none so long that it must be a mistake */
static uint8_t waits_wrong(void)
{
	const uint16_t CODE *t = &panel.t_vcc_settle;
	uint8_t n = WAITS;

	if (panel.t_vcc_off_min < FLOOR_OFF_MS || panel.t_bl_after_video < FLOOR_LIGHT_MS ||
	    panel.t_video_after_bl_off < FLOOR_LIGHT_MS)
		return 1u;
	do {
		if (*t++ > CEIL_WAIT_MS)
			return 1u;
	} while (--n != 0u);
	return 0u;
}

static uint8_t link_wrong(void)
{
	uint8_t v = panel.lanes;

	if (v != 1u && v != HALF(LANES_ALL) && v != LANES_ALL)
		return 1u;
	v = panel.link_rate;
	if (v != DPCD_LINK_BW_1_62 && v != DPCD_LINK_BW_2_7)
		return 1u;
	v = panel.bpc;
	return (v < BPC_MIN || v > BPC_MAX || (v & 1u) != 0u) ? 1u : 0u;
}

/* one direction, W.t at its total: the picture lies inside the total */
static uint8_t span_wrong(void)
{
	/* total, active, start: three members in a row in both directions */
	const uint16_t CODE *t = W.t;
	uint16_t total = *t++;
	uint16_t active = *t++;

	if ((total & TOTAL_OVER) != 0u || active == 0u || active >= total)
		return 1u;
	return *t > total - active ? 1u : 0u;
}

/* what the mode policy divides by and compares with */
static uint8_t limits_wrong(void)
{
	const struct panel_tier CODE *t = panel.tier;
	uint16_t v;

	do {
		if (t->dclk_min_khz < DCLK_MIN_KHZ || t->dclk_min_khz > t->dclk_max_khz)
			return 1u;
		v = t->dh_max;
		if ((v & TOTAL_OVER) != 0u || v < panel.dh_min)
			return 1u;
	} while (++t != &panel.tier[PANEL_TIERS]);
	v = panel.v_active;
	if (panel.dv_min_full <= v || panel.dv_min_win <= v || panel.dh_mult == 0u)
		return 1u;
	return panel.dh_min <= panel.h_active ? 1u : 0u;
}

/* 0 = the data may be used, else PANEL_BAD_* */
static uint8_t data_look(void)
{
	uint32_t khz;

	if (panel.magic[0] != PANEL_BLOCK_MAGIC0 || panel.magic[1] != PANEL_BLOCK_MAGIC1)
		return PANEL_BAD_MAGIC;
	if (panel.layout != PANEL_BLOCK_LAYOUT)
		return PANEL_BAD_LAYOUT;
	if (panel.size != sizeof(struct panel_profile))
		return PANEL_BAD_SIZE;
	if (sum_wrong() != 0u)
		return PANEL_BAD_SUM;
	if (waits_wrong() != 0u)
		return PANEL_BAD_WAITS;
	if (link_wrong() != 0u)
		return PANEL_BAD_LINK;
	W.t = &panel.h_total;
	if (span_wrong() != 0u)
		return PANEL_BAD_TIMING;
	W.t = &panel.v_total;
	if (span_wrong() != 0u)
		return PANEL_BAD_TIMING;
	/* not by panel_dclk_khz(): it lies in HICODE, which this bank cannot call */
	khz = (uint32_t)panel.freerun_khz[0] << KHZ_TOP;
	khz |= U16(panel.freerun_khz[1], panel.freerun_khz[2]);
	if (khz < DCLK_MIN_KHZ || khz > CHIP_DCLK_MAX_KHZ)
		return PANEL_BAD_CLOCK;
	return limits_wrong() != 0u ? PANEL_BAD_LIMITS : 0u;
}

uint8_t pnl_data_check(void) BANKED
{
	uint8_t bad = data_look();

#if !SILMA_LAB /* D8C0-D8FF is the LAB block */
	if (bad != 0u) {
		st_pid[PID_MAGIC] = 'I';
		st_pid[PID_MAGIC + 1u] = 'D';
		st_pid[PID_RESULT] = PID_BAD_DATA | bad;
	}
#endif
	return bad;
}
