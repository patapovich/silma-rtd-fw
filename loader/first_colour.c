// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The colour look (spec/first.md "The colour look"): display PLL, free-running display timing, the
 * video stream on the trained link, plain colours with their display CRC, the panel's verdict, all
 * off. Timing, stream and CRC follow seq/display_freerun.tsv and seq/video_on.tsv; the
 * display PLL of this die is another one than there. Every value but the bytes of co_dtg is written
 * as a constant, so that the write gate sees it (spec/first/writes_colour.tsv).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "loader/first_core.h"
#include "lib/dpcd.h"
#include "loader/first_look.h"
#include "loader/first_link.h"
#include "loader/first_colour.h"
#include "loader/first_light.h"
#include "loader/first_stream.h"

/* record numbers after those of loader/first_link.c */
#define CO_T_CLOCK  0x3Eu /* display PLL and display side, a = 0: found, 1: set up */
#define CO_T_FRAMES 0x3Fu /* CO_FRAMES frames measured with the tick */
#define CO_T_CRC    0x40u /* a colour and its display CRC, read twice; a = place in co_colour */
#define CO_T_SINK   0x41u /* DPCD 200-207, 210-217, a = 0: at the start, 1: at the end */
#define CO_T_OFF    0x42u /* idle pattern again, display side off */
#define CO_T_HOLD   0x43u /* HOLD=1: white held, a = 0: a first count, 1: at the end */

/* with the backlight on (LIGHT=1, loader/first_light.c) */
#define LI_STEP_S  3u /* seconds a colour */
#define LI_COLOURS 5u /* red, green, blue, white, black: the places 1 to 5 of co_colour */

/* the panel's timing (hw/panels/097l1jy12a.conf) */
#define CO_H_ACTIVE STREAM_H_ACTIVE
#define CO_H_TOTAL  2208u
#define CO_H_SYNC   STREAM_H_SYNC
#define CO_H_START  STREAM_H_START
#define CO_V_ACTIVE STREAM_V_ACTIVE
#define CO_V_TOTAL  1550u
#define CO_V_SYNC   STREAM_V_SYNC
#define CO_V_START  6u
/* what the display timing registers want (seq/display_freerun.tsv steps 4-32) */
#define CO_H_END  (CO_H_START + CO_H_ACTIVE)
#define CO_V_END  (CO_V_START + CO_V_ACTIVE)
#define CO_H_REG  (CO_H_TOTAL - 4u)
#define CO_V_WDOG (CO_V_TOTAL + 64u)
#define CO_V_FREE (CO_V_TOTAL + 1u)

/*
 * display clock: crystal x (M + 2) / 4 x (1 - offset / 32768) = 205.343 MHz, for
 * 2208 x 1550 at 60 Hz
 */
#define CO_PLL_MUL    61u   /* 218.350 MHz */
#define CO_PLL_M_LESS 2u    /* the register has the factor less 2 */
#define DPLL_OFFSET   1952u /* of 32768, down */

/* the waits of the second source (openbezel-fw display.c), longer than the first one's */
#define DPLL_APPLY_MS  30u
#define DPLL_LOCK_MS   8u
#define DPLL_WDSET_MS  2u
#define DPLL_SETTLE_MS 75u

/*
 * the stream at 2.7 Gb/s on four lanes (seq/video_on.tsv steps 5-42). worked out by hand,
 * the transmitter counts the same
 */
#define CO_MVID 24921u /* 205.343 MHz / 270 MHz x 32768 */
#define CO_TU   146u   /* symbols of a transfer unit in 1 / 8: 18 and 2 / 8 */

#define CO_FRAME_MS 50u /* no display V sync for this long = none at all */
#define CO_LOCK_N   3u  /* frames before a new setting counts */
#define CO_FRAMES   30u /* half a second, so 1 ms of the tick is 0.2 percent */
#define CO_CRC_MS   2u  /* the result is there after the V sync */
#define CO_CRC_LEN  (SCALER_DCRC_5_REG - SCALER_DCRC_0_REG + 1u)
#define CO_COLOURS  6u /* as co_colour */
#define CO_RGB      3u /* bytes of a colour */
#define CO_LANES    DPCD_LANES_MAX
#define CO_WHITE    4u /* place in co_colour */
#if FIRST_LIGHT_IMAGE
#define SILMA_FIRST_HOLD SILMA_FIRST_LIGHT
#endif
#define CO_HOLD_S     (SILMA_FIRST_HOLD + 0u) /* make WHITE_SECONDS: 900 = 15 minutes */
#define CO_HOLD_EARLY (CO_HOLD_S / 15u)       /* a first count, should the rest not come */
#define CO_SECOND     1000u                   /* ms, a look a second */
/* bytes of the record of CO_T_HOLD, the counts stop at 255 */
#define HO_S_H   0u /* seconds */
#define HO_S_L   1u
#define HO_VALID 0x80u /* the symbol error count is valid */
#define HO_LINK  2u    /* reads with a lane or the alignment lost */
#define HO_SYNC  3u    /* reads with the panel not in sync */
#define HO_AUX   4u    /* no answer */
#define HO_CRC   5u    /* another display CRC than white's */
#define HO_FRAME 6u    /* no display V sync */
#define HO_FIFO  7u    /* the FIFO flags seen, all together */
#define HO_ERR   8u    /* symbol errors, a byte a lane */
#define HO_BAD_H 12u   /* the first second with one of them, 0 = none */
#define HO_BAD_L 13u
#define HO_204   14u /* the last DPCD 204, 205 */
#define HO_205   15u

/* index and data of the display format port; the low byte of the H total loads the timing */
static const uint8_t CODE co_dtg[][2] = {
	{ DTG_DH_SYNC_END_INDEX, CO_H_SYNC },
	{ DTG_DH_BG_START_HI_INDEX, HI8(CO_H_START) },
	{ DTG_DH_BG_START_INDEX, LO8(CO_H_START) },
	{ DTG_DH_BG_END_HI_INDEX, HI8(CO_H_END) },
	{ DTG_DH_BG_END_INDEX, LO8(CO_H_END) },
	{ DTG_DH_ACT_START_HI_INDEX, HI8(CO_H_START) },
	{ DTG_DH_ACT_START_INDEX, LO8(CO_H_START) },
	{ DTG_DH_ACT_END_HI_INDEX, HI8(CO_H_END) },
	{ DTG_DH_ACT_END_INDEX, LO8(CO_H_END) },
	{ DTG_DV_SYNC_END_INDEX, CO_V_SYNC },
	{ DTG_DV_BG_START_HI_INDEX, HI8(CO_V_START) },
	{ DTG_DV_BG_START_INDEX, LO8(CO_V_START) },
	{ DTG_DV_BG_END_HI_INDEX, HI8(CO_V_END) },
	{ DTG_DV_BG_END_INDEX, LO8(CO_V_END) },
	{ DTG_DV_ACT_START_HI_INDEX, HI8(CO_V_START) },
	{ DTG_DV_ACT_START_INDEX, LO8(CO_V_START) },
	{ DTG_DV_ACT_END_HI_INDEX, HI8(CO_V_END) },
	{ DTG_DV_ACT_END_INDEX, LO8(CO_V_END) },
	{ DTG_FRAME_RATE_CTRL_INDEX, 0u }, /* no frame rate conversion */
	{ DTG_FIXED_LAST_LINE_HI_INDEX, HI8(CO_H_REG) },
	{ DTG_FIXED_LAST_LINE_INDEX, LO8(CO_H_REG) },
	{ DTG_DV_TOTAL_HI_INDEX, HI8(CO_V_WDOG) },
	{ DTG_DV_TOTAL_INDEX, LO8(CO_V_WDOG) },
	{ DTG_FREE_RUN_DV_TOTAL_HI_INDEX, HI8(CO_V_FREE) },
	{ DTG_FREE_RUN_DV_TOTAL_INDEX, LO8(CO_V_FREE) },
	{ DTG_DH_TOTAL_HI_INDEX, HI8(CO_H_REG) },
	{ DTG_DH_TOTAL_INDEX, LO8(CO_H_REG) },
};

#define CO_DTG_N ARRAY_LEN(co_dtg)

/*
 * black gives a CRC of zeros, the CRC is linear, so that white has to be red ^ green ^
 * blue. Black last: what the panel has when the video ends
 */
static const uint8_t CODE co_colour[CO_COLOURS][CO_RGB] = {
	{ 0u, 0u, 0u },     { U8_MAX, 0u, 0u },         { 0u, U8_MAX, 0u },
	{ 0u, 0u, U8_MAX }, { U8_MAX, U8_MAX, U8_MAX }, { 0u, 0u, 0u },
};

/* bytes of co_rec_pll, of a record 42 as well, and of a record 3F */
#define CO_PLL_N    12u
#define CO_FRAMES_N 8u

static uint8_t XDATA co_rec[FIRST_LOOK_LEN];

/* wait for @n display V syncs; how many came */
static uint8_t co_frames(uint8_t n)
{
	uint8_t i;
	uint16_t t;

	for (i = 0u; i < n; i++) {
		reg_wr(SYS_STATUS1_REG, SYS_STATUS1_DVS_CLEAR);
		t = k_now16();
		do {
			k_checkin = 1;
			if ((uint16_t)(k_now16() - t) > CO_FRAME_MS)
				return i;
		} while ((reg_rd(SYS_STATUS1_REG) & SYS_STATUS1_DVS_MASK) == 0u);
	}
	return n;
}

static void co_rec_pll(void)
{
	co_rec[0] = reg_rd(DTG_DPLL_M_REG);
	co_rec[1] = reg_rd(DTG_DPLL_N_REG);
	co_rec[2] = reg_rd(DTG_DPLL_LOOP_REG);
	co_rec[3] = reg_rd(DTG_DPLL_PWR_REG);
	co_rec[4] = reg_rd(DTG_DPLL_CAL_REG);
	co_rec[5] = reg_rd(DTG_DPLL_OFFSET_H_REG);
	co_rec[6] = reg_rd(DTG_DPLL_OFFSET_L_REG);
	co_rec[7] = reg_rd(DTG_DPLL_APPLY_REG);
	co_rec[8] = reg_rd(DTG_DPLL_DDS_REG);
	co_rec[9] = reg_rd(DTG_DPLL_MN_HI_REG);
	co_rec[10] = reg_rd(DTG_DPLL_DIV_REG);
	co_rec[11] = reg_rd(DTG_CTRL_REG);
}

static void co_found(void)
{
	co_rec_pll();
	co_rec[12] = reg_rd(DTG_DPLL_SUPPLY_REG);
	co_rec[13] = reg_rd(CLK_DCLK_GATE1_REG);
	co_rec[14] = reg_rd(SCALER_CAP_INPUT_CTRL_REG);
	co_rec[15] = reg_rd(SCALER_DBUF_CTRL_REG);
	first_core_rec(CO_T_CLOCK, 0u, FL_OK, co_rec, FIRST_LOOK_LEN);
}

/* the display PLL from off */
static void co_clock(void)
{
	reg_upd(DTG_DPLL_REF_REG, DTG_DPLL_REF_REF_SEL_MASK, DTG_DPLL_REF_REF_SEL_XTAL);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PWDN_MASK, DTG_DPLL_PWR_PWDN_DOWN);
	reg_upd(DTG_DPLL_CAL_REG, DTG_DPLL_CAL_CAL_MASK, DTG_DPLL_CAL_CAL_MODE2_BYPASS);
	reg_wr(DTG_DPLL_M_REG, CO_PLL_MUL - CO_PLL_M_LESS);
	reg_wr(DTG_DPLL_MN_HI_REG, DTG_DPLL_MN_HI_MN_HI_APPLY_BY_N);
	first_look_wait(DPLL_APPLY_MS);
	reg_wr(DTG_DPLL_N_REG, DTG_DPLL_N_O_DIV1 | DTG_DPLL_N_N_N2);
	reg_upd(DTG_DPLL_DIV_REG, DTG_DPLL_DIV_DIV_MASK, DTG_DPLL_DIV_DIV_DIV1);
	/* the charge pump a step higher */
	reg_wr(DTG_DPLL_LOOP_REG, DTG_DPLL_LOOP_LOOP_PUMP_2 + 1u);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PWDN_MASK, DTG_DPLL_PWR_PWDN_UP);
	first_look_wait(DPLL_LOCK_MS);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_WDSET_MASK, DTG_DPLL_PWR_WDSET_SET);
	first_look_wait(DPLL_WDSET_MS);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_WDSET_MASK, DTG_DPLL_PWR_WDSET_IDLE);
	reg_wr(DTG_DPLL_OFFSET_H_REG, DTG_DPLL_OFFSET_H_UP_DOWN_DOWN | HI8(DPLL_OFFSET));
	reg_wr(DTG_DPLL_OFFSET_L_REG, LO8(DPLL_OFFSET));
	reg_upd(DTG_DPLL_DDS_REG, DTG_DPLL_DDS_DDS_MASK, DTG_DPLL_DDS_DDS_ON);
	reg_upd(DTG_DPLL_APPLY_REG, DTG_DPLL_APPLY_SPREAD_MASK | DTG_DPLL_APPLY_READY_MASK,
		DTG_DPLL_APPLY_SPREAD_OFF | DTG_DPLL_APPLY_READY_OFF);
	reg_upd(DTG_DPLL_APPLY_REG, DTG_DPLL_APPLY_READY_MASK, DTG_DPLL_APPLY_READY_ON);
	first_look_wait(DPLL_SETTLE_MS);
}

static void co_set_colour(uint8_t i)
{
	uint8_t k;

	reg_upd(COLOR_OVERLAY_CTRL_REG, COLOR_OVERLAY_CTRL_BGACC_MASK,
		COLOR_OVERLAY_CTRL_BGACC_OFF);
	reg_upd(COLOR_OVERLAY_CTRL_REG, COLOR_OVERLAY_CTRL_BGACC_MASK, COLOR_OVERLAY_CTRL_BGACC_ON);
	for (k = 0u; k < CO_RGB; k++)
		reg_wr(COLOR_BG_DATA_REG, co_colour[i][k]);
	reg_wr(COLOR_BG_DATA_REG, COLOR_BG_DATA_DATA_LOW_ZERO);
	reg_upd(COLOR_OVERLAY_CTRL_REG, COLOR_OVERLAY_CTRL_BGACC_MASK,
		COLOR_OVERLAY_CTRL_BGACC_OFF);
}

/* the display timing runs free, the output is the background colour */
static void co_timing(void)
{
	uint8_t i;

	reg_upd(DTG_FMT_DB_REG, DTG_FMT_DB_DB_MASK, DTG_FMT_DB_DB_OFF);
	reg_wr(COLOR_DDITHER_REG, COLOR_DDITHER_BYTE_OFF);
	for (i = 0u; i < CO_DTG_N; i++) {
		reg_wr(DTG_FMT_IDX_REG, co_dtg[i][0]);
		reg_wr(DTG_FMT_DATA_REG, co_dtg[i][1]);
	}
	reg_upd(DTG_LAST_LINE_H_REG, DTG_LAST_LINE_H_SEL_MASK, DTG_LAST_LINE_H_SEL_DV_TOTAL);
	reg_wr(DTG_CTRL_REG, DTG_CTRL_FORCE_EN_ON | DTG_CTRL_FORCE_BG_EN_ON | DTG_CTRL_DOUT_EN_ON |
				     DTG_CTRL_DTIME_EN_ON);
	co_set_colour(0u);
	reg_wr(SCALER_DCRC_CTRL_REG,
	       SCALER_DCRC_CTRL_POINT_AFTER_DDITHER | SCALER_DCRC_CTRL_START_STOP);
	reg_wr(SCALER_DCRC_CTRL_REG,
	       SCALER_DCRC_CTRL_POINT_AFTER_DDITHER | SCALER_DCRC_CTRL_START_RUN);
}

/* the stream of this timing; what it found and counted goes into the record of the display side */
static void co_stream(void)
{
	uint8_t i;

	first_stream.h_total = CO_H_TOTAL;
	first_stream.v_total = CO_V_TOTAL;
	first_stream.v_start = CO_V_START;
	first_stream.mvid = CO_MVID;
	first_stream.tu = CO_TU;
	first_stream_set();
	for (i = 0u; i < sizeof(first_stream_seen); i++)
		co_rec[CO_PLL_N + i] = first_stream_seen[i];
}

/* the refresh rate by the tick, from one V sync to another */
static void co_measure(void)
{
	uint16_t t;
	uint8_t n;

	(void)co_frames(1u);
	t = k_now16();
	n = co_frames(CO_FRAMES);
	t = k_now16() - t;
	co_rec[0] = HI8(t);
	co_rec[1] = LO8(t);
	co_rec[2] = n;
	co_rec[3] = reg_rd(DTG_LAST_LINE_H_REG);
	co_rec[4] = reg_rd(DTG_LAST_LINE_L_REG);
	co_rec[5] = reg_rd(DTG_CTRL_REG);
	co_rec[6] = reg_rd(EDPTX_ML_PAT_REG);
	co_rec[7] = reg_rd(EDPTX_PG_FIFO_REG);
	first_core_rec(CO_T_FRAMES, 0u, n == CO_FRAMES ? FL_OK : FL_SILENT, co_rec, CO_FRAMES_N);
}

static void co_crc(uint8_t i)
{
	uint8_t k;
	uint8_t at;
	uint8_t r = FL_OK;

	co_set_colour(i);
	for (k = 0u; k < CO_RGB; k++)
		co_rec[k] = co_colour[i][k];
	for (at = CO_RGB; at < CO_RGB + CO_CRC_LEN + CO_CRC_LEN; at += CO_CRC_LEN) {
		if (co_frames(CO_LOCK_N) != CO_LOCK_N)
			r = FL_SILENT;
		first_look_wait(CO_CRC_MS);
		for (k = 0u; k < CO_CRC_LEN; k++)
			co_rec[at + k] = reg_rd(SCALER_DCRC_0_REG + k);
	}
	co_rec[15] = reg_rd(EDPTX_PG_FIFO_REG);
	first_core_rec(CO_T_CRC, i, r, co_rec, FIRST_LOOK_LEN);
}

static void co_sink(uint8_t a)
{
	uint8_t r = first_link_state();

	first_core_rec(CO_T_SINK, a, r, first_link_seen, FIRST_LOOK_LEN);
}

#if FIRST_LIGHT_IMAGE
static uint8_t XDATA li_step;
static uint8_t XDATA li_colour;

/* once a second: the next colour after LI_STEP_S of them */
static void co_next(void)
{
	li_step++;
	if (li_step != LI_STEP_S)
		return;
	li_step = 0u;
	li_colour = li_colour == LI_COLOURS ? 1u : li_colour + 1u;
	co_set_colour(li_colour);
}

static void co_light_on(void)
{
	first_look_wait(FIRST_LIGHT_VIDEO_MS);
	li_step = 0u;
	li_colour = CO_WHITE;
	first_light_on();
	first_light_rec(0u);
}

static void co_light_off(void)
{
	first_light_off();
	first_light_rec(1u);
}
#else
#define co_next()      ((void)0)
#define co_light_on()  ((void)0)
#define co_light_off() ((void)0)
#endif

#if FIRST_HOLD_IMAGE || FIRST_LIGHT_IMAGE
/* a byte of the CRC of red, green and blue; white has all three in one */
#define CO_WHITE_CRC0 (0x0Du ^ 0x51u ^ 0x99u)
#define CO_WHITE_CRC1 (0x6Bu ^ 0x0Du ^ 0xC8u)
#define CO_WHITE_CRC2 (0xB3u ^ 0x6Bu ^ 0xC5u)
static const uint8_t
	CODE co_white_crc[CO_CRC_LEN] = { CO_WHITE_CRC0, CO_WHITE_CRC1, CO_WHITE_CRC2, 0u, 0u, 0u };

/* its own function: the write gate has to see where a write goes */
static void co_put(uint8_t at, uint8_t v)
{
	co_rec[at] = v;
}

static void co_count(uint8_t at)
{
	uint8_t v = co_rec[at];

	if (v != U8_MAX)
		co_put(at, v + 1u);
	if (co_rec[HO_BAD_H] == 0u && co_rec[HO_BAD_L] == 0u) {
		co_rec[HO_BAD_H] = co_rec[HO_S_H];
		co_rec[HO_BAD_L] = co_rec[HO_S_L];
	}
}

/* one look a second: link, sync, symbol errors, display CRC, FIFO */
static void co_hold_look(void)
{
	uint8_t i;

	if (first_link_state() != FL_OK) {
		co_count(HO_AUX);
	} else {
		if (first_link_seen[2] != DPCD_LANE01_DONE ||
		    first_link_seen[3] != DPCD_LANE23_DONE || (first_link_seen[4] & 1u) == 0u)
			co_count(HO_LINK);
		if ((first_link_seen[5] & 1u) == 0u)
			co_count(HO_SYNC);
		for (i = 0u; i < CO_LANES; i++) /* a count without its valid bit counts as well */
			if (first_link_seen[FIRST_SEEN_ERR_LO(i)] != 0u ||
			    first_link_seen[FIRST_SEEN_ERR_HI(i)] != HO_VALID)
				co_count(HO_ERR + i);
		co_rec[HO_204] = first_link_seen[4];
		co_rec[HO_205] = first_link_seen[5];
	}
	if (co_frames(1u) == 0u)
		co_count(HO_FRAME);
	first_look_wait(CO_CRC_MS);
	for (i = 0u; FIRST_HOLD_IMAGE && i < CO_CRC_LEN; i++)
		if (reg_rd(SCALER_DCRC_0_REG + i) != co_white_crc[i]) {
			co_count(HO_CRC);
			break;
		}
	co_rec[HO_FIFO] |= reg_rd(EDPTX_PG_FIFO_REG);
}

static void co_hold(void)
{
	uint8_t i;
	uint16_t s;
	uint16_t t;

	co_set_colour(CO_WHITE);
	(void)co_frames(CO_LOCK_N);
	co_light_on();
	for (i = 0u; i < FIRST_LOOK_LEN; i++)
		co_put(i, 0u);
	(void)first_link_state(); /* the counts so far: cleared */
	t = k_now16();
	for (s = 1u; s <= CO_HOLD_S; s++) {
		while ((uint16_t)(k_now16() - t) < CO_SECOND)
			k_checkin = 1;
		t += CO_SECOND;
		co_rec[HO_S_H] = HI8(s);
		co_rec[HO_S_L] = LO8(s);
		co_hold_look();
		co_next();
		if (FIRST_HOLD_IMAGE && s == CO_HOLD_EARLY) /* no room in the log with LIGHT=1 */
			first_core_rec(CO_T_HOLD, 0u, FL_OK, co_rec, FIRST_LOOK_LEN);
	}
	first_core_rec(CO_T_HOLD, 1u, FL_OK, co_rec, FIRST_LOOK_LEN);
	co_light_off();
}
#else
#define co_hold() ((void)0)
#endif

/* video off first, the display side while the link has the idle pattern */
static void co_off(void)
{
	uint8_t i;
	uint8_t r;

	first_stream_idle();
	r = first_link_state();
	for (i = 0u; i < DPCD_STATUS_LEN; i++)
		co_rec[i] = first_link_seen[i];
	reg_wr(SCALER_DCRC_CTRL_REG,
	       SCALER_DCRC_CTRL_POINT_AFTER_DDITHER | SCALER_DCRC_CTRL_START_STOP);
	reg_wr(DTG_CTRL_REG, DTG_CTRL_FORCE_BG_EN_ON); /* its reset value */
	reg_upd(DTG_DPLL_DDS_REG, DTG_DPLL_DDS_DDS_MASK, DTG_DPLL_DDS_DDS_OFF);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PWDN_MASK, DTG_DPLL_PWR_PWDN_DOWN);
	co_rec[8] = reg_rd(EDPTX_ML_PAT_REG);
	co_rec[9] = reg_rd(DTG_CTRL_REG);
	co_rec[10] = reg_rd(DTG_DPLL_PWR_REG);
	co_rec[11] = reg_rd(DTG_DPLL_DDS_REG);
	first_core_rec(CO_T_OFF, 0u, r, co_rec, CO_PLL_N);
}

void first_colour(void)
{
	uint8_t i;

	co_found();
	co_clock();
	co_timing();
	if (co_frames(CO_LOCK_N) == CO_LOCK_N) {
		co_stream();
		co_rec_pll();
		first_core_rec(CO_T_CLOCK, 1u, FL_OK, co_rec, FIRST_LOOK_LEN);
		first_stream_video();
		(void)co_frames(CO_LOCK_N);
		co_sink(0u);
		co_measure();
		for (i = 0u; i < CO_COLOURS; i++)
			co_crc(i);
		co_hold();
		co_sink(1u);
	} else { /* the display clock or its timing does not run: no video */
		co_rec_pll();
		first_core_rec(CO_T_CLOCK, 1u, FL_SILENT, co_rec, CO_PLL_N);
	}
	co_off();
}
