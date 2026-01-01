// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The colour look (spec/first.md "The colour look"): display PLL, free-running display timing, the
 * video stream on the trained link, plain colours with their display CRC, the panel's verdict, all
 * off. Timing, stream and CRC follow spec/seq/display_freerun.tsv and spec/seq/video_on.tsv; the
 * display PLL of this die is another one than there. Every value but the bytes of co_dtg is written
 * as a constant, so that the write gate sees it (spec/first/writes_colour.tsv).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "board_pins.h"
#include "loader/first_core.h"
#include "loader/first_look.h"
#include "loader/first_link.h"
#include "loader/first_colour.h"

/* record numbers after those of loader/first_link.c */
#define CO_T_CLOCK  0x3Eu /* display PLL and display side, a = 0: found, 1: set up */
#define CO_T_FRAMES 0x3Fu /* CO_FRAMES frames measured with the tick */
#define CO_T_CRC    0x40u /* a colour and its display CRC, read twice; a = place in co_colour */
#define CO_T_SINK   0x41u /* DPCD 200-207, 210-217, a = 0: at the start, 1: at the end */
#define CO_T_OFF    0x42u /* idle pattern again, display side off */
#define CO_T_HOLD                                                        \
	0x43u /* HOLD=1: white held, a = 0: a first count, 1: at the end \
	       */

#define CO_T_LIGHT 0x44u /* LIGHT=1: the backlight's pins and PWM, a = 0: on, 1: off again */

/* the backlight (LIGHT=1) */
#define LI_PWM_N    0xE8u /* 14.318 MHz / 233 / 256 = 240 Hz, four times the frame rate */
#define LI_DUTY     0x7Fu /* half, what the factory firmware starts with */
#define LI_PWM_MS   20u   /* T14, T15 >= 10 ms: PWM around the enable */
#define LI_VIDEO_MS 200u  /* T8, T9 >= 200 ms: video around the enable */
#define LI_STEP_S   3u    /* seconds a colour */
#define LI_COLOURS  5u    /* red, green, blue, white, black: the places 1 to 5 of co_colour */

/* the panel's timing (spec/panel/lp097qx1.tsv) */
#define CO_H_ACTIVE 2048u
#define CO_H_TOTAL  2208u
#define CO_H_SYNC   4u
#define CO_H_START  48u
#define CO_V_ACTIVE 1536u
#define CO_V_TOTAL  1550u
#define CO_V_SYNC   2u
#define CO_V_START  6u
/* what the display timing registers want (spec/seq/display_freerun.tsv steps 4-32) */
#define CO_H_END  (CO_H_START + CO_H_ACTIVE)
#define CO_V_END  (CO_V_START + CO_V_ACTIVE)
#define CO_H_REG  (CO_H_TOTAL - 4u)
#define CO_V_WDOG (CO_V_TOTAL + 64u)
#define CO_V_FREE (CO_V_TOTAL + 1u)

/*
 * display clock: crystal x (M + 2) / 4 x (1 - offset / 32768) = 205.343 MHz, for
 * 2208 x 1550 at 60 Hz
 */
#define DPLL_M_V    0x3Bu /* M + 2 = 61, 218.350 MHz */
#define DPLL_OFFS_H 0x07u /* 1952 of 32768 down */
#define DPLL_OFFS_L 0xA0u /* 1952 of 32768 down */
#define DPLL_LOOP_V 0x7Bu
#define DPLL_CAL_V  0xA0u /* VCO default mode 2, calibration bypassed */
/* the waits of the second source (openbezel-fw display.c), longer than the first one's */
#define DPLL_APPLY_MS  30u
#define DPLL_LOCK_MS   8u
#define DPLL_WDSET_MS  2u
#define DPLL_SETTLE_MS 75u

/* the stream at 2.7 Gb/s on four lanes (spec/seq/video_on.tsv steps 5-42) */
#define CO_MVID_M  0x61u /* 205.343 MHz / 270 MHz x 32768 = 24921 */
#define CO_MVID_L  0x59u /* 205.343 MHz / 270 MHz x 32768 = 24921 */
#define CO_NVID_M  0x80u /* spec/seq/video_on.tsv step 9 */
#define CO_MISC0   0x20u /* RGB, 8 bits a colour */
#define CO_TU_SIZE 0x20u /* spec/seq/video_on.tsv step 38 */
#define CO_TU_INT  0x12u /* spec/seq/video_on.tsv step 39 */
#define CO_TU_FRAC 0x02u /* spec/seq/video_on.tsv step 40 */
#define CO_VDATA   1536u /* spec/seq/video_on.tsv step 41 */

#define CO_FRAME_MS 50u /* no display V sync for this long = none at all */
#define CO_LOCK_N   3u  /* frames before a new setting counts */
#define CO_FRAMES   30u /* half a second, so 1 ms of the tick is 0.2 percent */
#define CO_CRC_MS   2u  /* spec/seq/display_freerun.tsv: the result is there after the V sync */
#define CO_MVID_MS  5u  /* many times the 121 us of 32768 link clocks */
#define CO_HDLY_MS  45u /* spec/seq/video_on.tsv step 44 */
#define CO_IDLE_MS  45u /* spec/panel/lp097qx1.tsv t_vcc_after_idle >= 40 ms */
#define CO_CRC_LEN  6u  /* P36.2D-32 */
#define CO_COLOURS  6u
#define CO_RGB      3u
#define CO_LANES    4u
#define CO_WHITE    4u /* place in co_colour */
#if FIRST_LIGHT_IMAGE
#define SILMA_FIRST_HOLD SILMA_FIRST_LIGHT
#endif
#define CO_HOLD_S     (SILMA_FIRST_HOLD + 0u) /* make WHITE_SECONDS: 900 = 15 minutes */
#define CO_HOLD_EARLY (CO_HOLD_S / 15u)       /* a first count, should the rest not come */
#define CO_SECOND     1000u                   /* ms */
/* bytes of the record of CO_T_HOLD, the counts stop at 255 */
#define HO_S_H   0u /* seconds */
#define HO_S_L   1u
#define HO_LANES 0x77u /* two lanes with clock, equalisation and symbol lock */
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
#define DTG_HI(v) ((uint8_t)((v) >> 8))
#define DTG_LO(v) ((uint8_t)((v) & 0xFFu))
#define CO_DTG_N  27u
static const uint8_t CODE co_dtg[CO_DTG_N][2] = {
	{ 0x02u, CO_H_SYNC },          /* H sync end */
	{ 0x03u, DTG_HI(CO_H_START) }, /* H background start */
	{ 0x04u, DTG_LO(CO_H_START) }, /* H background start */
	{ 0x09u, DTG_HI(CO_H_END) },   /* H background end */
	{ 0x0Au, DTG_LO(CO_H_END) },   /* H background end */
	{ 0x05u, DTG_HI(CO_H_START) }, /* H active start */
	{ 0x06u, DTG_LO(CO_H_START) }, /* H active start */
	{ 0x07u, DTG_HI(CO_H_END) },   /* H active end */
	{ 0x08u, DTG_LO(CO_H_END) },   /* H active end */
	{ 0x0Du, CO_V_SYNC },          /* V sync end */
	{ 0x0Eu, DTG_HI(CO_V_START) }, /* V background start */
	{ 0x0Fu, DTG_LO(CO_V_START) }, /* V background start */
	{ 0x14u, DTG_HI(CO_V_END) },   /* V background end */
	{ 0x15u, DTG_LO(CO_V_END) },   /* V background end */
	{ 0x10u, DTG_HI(CO_V_START) }, /* V active start */
	{ 0x11u, DTG_LO(CO_V_START) }, /* V active start */
	{ 0x12u, DTG_HI(CO_V_END) },   /* V active end */
	{ 0x13u, DTG_LO(CO_V_END) },   /* V active end */
	{ 0x25u, 0u },                 /* no frame rate conversion */
	{ 0x32u, DTG_HI(CO_H_REG) },   /* fixed last line */
	{ 0x33u, DTG_LO(CO_H_REG) },   /* fixed last line */
	{ 0x0Bu, DTG_HI(CO_V_WDOG) },  /* watchdog V total */
	{ 0x0Cu, DTG_LO(CO_V_WDOG) },  /* watchdog V total */
	{ 0x30u, DTG_HI(CO_V_FREE) },  /* free-run V total */
	{ 0x31u, DTG_LO(CO_V_FREE) },  /* free-run V total */
	{ 0x00u, DTG_HI(CO_H_REG) },   /* H total */
	{ 0x01u, DTG_LO(CO_H_REG) },   /* and the timing is loaded */
};

/*
 * black gives a CRC of zeros, the CRC is linear, so that white has to be red ^ green ^
 * blue. Black last: what the panel has when the video ends
 */
static const uint8_t CODE co_colour[CO_COLOURS][CO_RGB] = {
	{ 0x00u, 0x00u, 0x00u }, { 0xFFu, 0x00u, 0x00u }, { 0x00u, 0xFFu, 0x00u },
	{ 0x00u, 0x00u, 0xFFu }, { 0xFFu, 0xFFu, 0xFFu }, { 0x00u, 0x00u, 0x00u },
};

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
	first_core_rec(CO_T_CLOCK, 0u, FL_OK, co_rec, 16u);
}

/* the display PLL from off */
static void co_clock(void)
{
	reg_upd(DTG_DPLL_REF_REG, DTG_DPLL_REF_REF_SEL_MASK, DTG_DPLL_REF_REF_SEL_XTAL);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PWDN_MASK, DTG_DPLL_PWR_PWDN_DOWN);
	reg_upd(DTG_DPLL_CAL_REG, DTG_DPLL_CAL_CAL_MASK, DPLL_CAL_V);
	reg_wr(DTG_DPLL_M_REG, DPLL_M_V);
	reg_wr(DTG_DPLL_MN_HI_REG, DTG_DPLL_MN_HI_MN_HI_APPLY_BY_N);
	first_look_wait(DPLL_APPLY_MS);
	reg_wr(DTG_DPLL_N_REG, DTG_DPLL_N_O_DIV1 | DTG_DPLL_N_N_N2);
	reg_upd(DTG_DPLL_DIV_REG, DTG_DPLL_DIV_DIV_MASK, DTG_DPLL_DIV_DIV_DIV1);
	reg_wr(DTG_DPLL_LOOP_REG, DPLL_LOOP_V);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_PWDN_MASK, DTG_DPLL_PWR_PWDN_UP);
	first_look_wait(DPLL_LOCK_MS);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_WDSET_MASK, DTG_DPLL_PWR_WDSET_SET);
	first_look_wait(DPLL_WDSET_MS);
	reg_upd(DTG_DPLL_PWR_REG, DTG_DPLL_PWR_WDSET_MASK, DTG_DPLL_PWR_WDSET_IDLE);
	reg_wr(DTG_DPLL_OFFSET_H_REG, DTG_DPLL_OFFSET_H_UP_DOWN_DOWN | DPLL_OFFS_H);
	reg_wr(DTG_DPLL_OFFSET_L_REG, DPLL_OFFS_L);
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

/* the display clock against the link clock, counted by the transmitter: Mvid for Nvid 8000 */
static void co_mvid(void)
{
	reg_upd(EDPTX_MN_CTRL_REG, EDPTX_MN_CTRL_HWCNT_MASK, EDPTX_MN_CTRL_HWCNT_HW_COUNT);
	first_look_wait(CO_MVID_MS);
	co_rec[13] = reg_rd(EDPTX_MVID_HW_H_REG);
	co_rec[14] = reg_rd(EDPTX_MVID_HW_M_REG);
	co_rec[15] = reg_rd(EDPTX_MVID_HW_L_REG);
	reg_upd(EDPTX_MN_CTRL_REG, EDPTX_MN_CTRL_HWCNT_MASK, EDPTX_MN_CTRL_HWCNT_FIRMWARE);
}

/*
 * the stream (spec/seq/video_on.tsv steps 2-43), before it the framing of the main link
 * (spec/seq/dptx_init.tsv step 24): the idle pattern does without it, a picture does not
 */
static void co_stream(void)
{
	co_rec[12] = reg_rd(P9C_C9_REG); /* as found */
	reg_upd(P9C_C9_REG, P9C_C9_ARB_MASK, REG_FIELDS_ON);
	reg_upd(EDPTX_TOP_REG, EDPTX_TOP_FB_MASK, EDPTX_TOP_FB_SINGLE);
	reg_upd(EDPTX_CTSFIFO_REG, EDPTX_CTSFIFO_CTS_MASK, EDPTX_CTSFIFO_CTS_RESET);
	reg_upd(EDPTX_CTSFIFO_REG, EDPTX_CTSFIFO_CTS_MASK, EDPTX_CTSFIFO_CTS_RUN);
	reg_wr(EDPTX_NVID_H_REG, 0u);
	reg_wr(EDPTX_NVID_M_REG, CO_NVID_M);
	reg_wr(EDPTX_NVID_L_REG, 0u);
	co_mvid();
	reg_wr(EDPTX_MVID_H_REG, 0u);
	reg_wr(EDPTX_MVID_M_REG, CO_MVID_M);
	reg_wr(EDPTX_MVID_L_REG, CO_MVID_L);
	reg_upd(EDPTX_MSA_CTRL_REG, EDPTX_MSA_CTRL_WHEN_MASK, EDPTX_MSA_CTRL_WHEN_AT_TRIGGER);
	reg_upd(EDPTX_MN_CTRL_REG, EDPTX_MN_CTRL_HWCNT_MASK | EDPTX_MN_CTRL_DB_MASK,
		EDPTX_MN_CTRL_HWCNT_FIRMWARE | EDPTX_MN_CTRL_DB_LOAD);
	reg_upd(P9C_F3_REG, P9C_F3_MNAUTO_MASK, REG_FIELDS_OFF);
	reg_upd(P9C_A1_REG, P9C_A1_MSA_RST_MASK, REG_FIELDS_ON);
	reg_upd(P9C_A1_REG, P9C_A1_MSA_RST_MASK, REG_FIELDS_OFF);
	reg_wr(EDPTX_MSA_HTOTAL_H_REG, CO_H_TOTAL >> 8);
	reg_wr(EDPTX_MSA_HTOTAL_L_REG, CO_H_TOTAL & 0xFFu);
	reg_wr(EDPTX_MSA_HSTART_H_REG, CO_H_START >> 8);
	reg_wr(EDPTX_MSA_HSTART_L_REG, CO_H_START & 0xFFu);
	reg_wr(EDPTX_MSA_HWIDTH_H_REG, CO_H_ACTIVE >> 8);
	reg_wr(EDPTX_MSA_HWIDTH_L_REG, CO_H_ACTIVE & 0xFFu);
	reg_wr(EDPTX_MSA_HSYNC_H_REG, CO_H_SYNC >> 8);
	reg_wr(EDPTX_MSA_HSYNC_L_REG, CO_H_SYNC & 0xFFu);
	reg_wr(EDPTX_MSA_VTOTAL_H_REG, CO_V_TOTAL >> 8);
	reg_wr(EDPTX_MSA_VTOTAL_L_REG, CO_V_TOTAL & 0xFFu);
	reg_wr(EDPTX_MSA_VSTART_H_REG, CO_V_START >> 8);
	reg_wr(EDPTX_MSA_VSTART_L_REG, CO_V_START & 0xFFu);
	reg_wr(EDPTX_MSA_VHEIGHT_H_REG, CO_V_ACTIVE >> 8);
	reg_wr(EDPTX_MSA_VHEIGHT_L_REG, CO_V_ACTIVE & 0xFFu);
	reg_wr(EDPTX_MSA_VSYNC_H_REG, CO_V_SYNC >> 8);
	reg_wr(EDPTX_MSA_VSYNC_L_REG, CO_V_SYNC & 0xFFu);
	reg_upd(EDPTX_MSA_MISC0_REG, EDPTX_MSA_MISC0_MISC0_MASK, CO_MISC0);
	reg_upd(P9C_B6_REG, P9C_B6_Y_ONLY_MASK | P9C_B6_STEREO_MASK | P9C_B6_VTOTAL_EVEN_MASK,
		REG_FIELDS_OFF);
	reg_upd(EDPTX_MSA_CTRL_REG, EDPTX_MSA_CTRL_MSA_MASK | EDPTX_MSA_CTRL_WHEN_MASK,
		EDPTX_MSA_CTRL_MSA_LOAD | EDPTX_MSA_CTRL_WHEN_AT_TRIGGER);
	reg_upd(EDPTX_LFIFO_WL_REG, EDPTX_LFIFO_WL_HDLY_MASK, EDPTX_LFIFO_WL_HDLY_OFF);
	reg_upd(P9C_A1_REG, P9C_A1_PIXGEN_RST_MASK, REG_FIELDS_ON);
	reg_upd(P9C_A1_REG, P9C_A1_PIXGEN_RST_MASK, REG_FIELDS_OFF);
	reg_wr(EDPTX_TU_SIZE_REG, CO_TU_SIZE);
	reg_wr(EDPTX_TU_INT_REG, CO_TU_INT);
	reg_wr(EDPTX_TU_FRAC_REG, CO_TU_FRAC);
	reg_wr(EDPTX_VDATA_H_REG, CO_VDATA >> 8);
	reg_wr(EDPTX_VDATA_L_REG, CO_VDATA & 0xFFu);
	reg_upd(EDPTX_LFIFO_WL_REG, EDPTX_LFIFO_WL_HDLY_MASK, EDPTX_LFIFO_WL_HDLY_ON);
	first_look_wait(CO_HDLY_MS);
}

/* video instead of the idle pattern (spec/seq/video_on.tsv steps 45-49) */
static void co_video(void)
{
	reg_wr(EDPTX_ARB_SEC_H_REG, EDPTX_ARB_SEC_H_SEC_END_16);
	reg_wr(EDPTX_ARB_SEC_L_REG, EDPTX_ARB_SEC_L_SEC_END_16);
	reg_wr(EDPTX_PG_FIFO_REG,
	       EDPTX_PG_FIFO_ERR_CLEAR_ALL | EDPTX_PG_FIFO_WL_CLEAR | EDPTX_PG_FIFO_RSV0_MASK);
	reg_upd(EDPTX_ML_PAT_REG, EDPTX_ML_PAT_PAT_MASK, EDPTX_ML_PAT_PAT_VIDEO);
	reg_upd(EDPTX_ML_PAT_REG, EDPTX_ML_PAT_CHG_MASK, EDPTX_ML_PAT_CHG_VSYNC);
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
	first_core_rec(CO_T_FRAMES, 0u, n == CO_FRAMES ? FL_OK : FL_SILENT, co_rec, 8u);
}

static void co_crc(uint8_t i)
{
	uint8_t k;
	uint8_t at;
	uint8_t r = FL_OK;

	co_set_colour(i);
	for (k = 0u; k < CO_RGB; k++)
		co_rec[k] = co_colour[i][k];
	for (at = CO_RGB; at < CO_RGB + 2u * CO_CRC_LEN; at += CO_CRC_LEN) {
		if (co_frames(CO_LOCK_N) != CO_LOCK_N)
			r = FL_SILENT;
		first_look_wait(CO_CRC_MS);
		for (k = 0u; k < CO_CRC_LEN; k++)
			co_rec[at + k] = reg_rd(SCALER_DCRC_0_REG + k);
	}
	co_rec[15] = reg_rd(EDPTX_PG_FIFO_REG);
	first_core_rec(CO_T_CRC, i, r, co_rec, 16u);
}

static void co_sink(uint8_t a)
{
	uint8_t r = first_link_state();

	first_core_rec(CO_T_SINK, a, r, first_link_seen, 16u);
}

#if FIRST_LIGHT_IMAGE
static void co_light_rec(uint8_t a)
{
	co_rec[0] = reg_rd(MCU_FE14_REG);
	co_rec[1] = reg_rd(P10_24_REG);
	co_rec[2] = reg_rd(P10_25_REG);
	co_rec[3] = reg_rd(MCU_PWM45_DIV2_HI_REG);
	co_rec[4] = reg_rd(MCU_PWM5_DIV2_LO_REG);
	co_rec[5] = reg_rd(MCU_PWM_ENABLE_REG);
	co_rec[6] = reg_rd(MCU_PWM_CLK_STAGE_REG);
	co_rec[7] = reg_rd(MCU_PWM5_DUTY_HI_REG);
	first_core_rec(CO_T_LIGHT, a, FL_OK, co_rec, 8u);
}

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

/* brightness first, the enable last */
static void co_light_on(void)
{
	first_look_wait(LI_VIDEO_MS);
	reg_upd(MCU_PWM45_DIV2_HI_REG, MCU_PWM45_DIV2_HI_PWM5_DIV2_HI_MASK, REG_FIELDS_OFF);
	reg_wr(MCU_PWM5_DIV2_LO_REG, LI_PWM_N);
	reg_upd(MCU_PWM_CLK_STAGE_REG, MCU_PWM_CLK_STAGE_PWM5_STAGE2_MASK,
		MCU_PWM_CLK_STAGE_PWM5_STAGE2_DIV2);
	reg_upd(MCU_PWM_DUTY_WIDTH_REG, MCU_PWM_DUTY_WIDTH_PWM5_DUTY_8BIT_MASK,
		MCU_PWM_DUTY_WIDTH_PWM5_DUTY_8BIT_BITS8);
	reg_wr(MCU_PWM5_DUTY_HI_REG, LI_DUTY);
	reg_upd(MCU_PWM_ENABLE_REG, MCU_PWM_ENABLE_PWM5_EN_MASK, MCU_PWM_ENABLE_PWM5_EN_ON);
	reg_wr(P10_25_REG, P10_25_FN_PWM5);
	first_look_wait(LI_PWM_MS);
	li_step = 0u;
	li_colour = CO_WHITE;
	gpio_panel_bl_on();
	co_light_rec(0u);
}

static void co_light_off(void)
{
	gpio_panel_bl_off();
	first_look_wait(LI_PWM_MS);
	reg_wr(P10_25_REG, P10_25_FN_INPUT); /* as found */
	reg_upd(MCU_PWM_ENABLE_REG, MCU_PWM_ENABLE_PWM5_EN_MASK, MCU_PWM_ENABLE_PWM5_EN_OFF);
	first_look_wait(LI_VIDEO_MS);
	co_light_rec(1u);
}
#else
#define co_next()      ((void)0)
#define co_light_on()  ((void)0)
#define co_light_off() ((void)0)
#endif

#if FIRST_HOLD_IMAGE || FIRST_LIGHT_IMAGE
/* red ^ green ^ blue, as co_colour says */
static const uint8_t CODE co_white_crc[CO_CRC_LEN] = { 0xC5u, 0xAEu, 0x1Du, 0u, 0u, 0u };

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
		if (first_link_seen[2] != HO_LANES || first_link_seen[3] != HO_LANES ||
		    (first_link_seen[4] & 1u) == 0u)
			co_count(HO_LINK);
		if ((first_link_seen[5] & 1u) == 0u)
			co_count(HO_SYNC);
		for (i = 0u; i < CO_LANES; i++) /* a count without its valid bit counts as well */
			if (first_link_seen[8u + 2u * i] != 0u ||
			    first_link_seen[9u + 2u * i] != HO_VALID)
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
			first_core_rec(CO_T_HOLD, 0u, FL_OK, co_rec, 16u);
	}
	first_core_rec(CO_T_HOLD, 1u, FL_OK, co_rec, 16u);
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

	reg_upd(EDPTX_ML_PAT_REG, EDPTX_ML_PAT_PAT_MASK | EDPTX_ML_PAT_CHG_MASK,
		EDPTX_ML_PAT_PAT_IDLE | EDPTX_ML_PAT_CHG_VSYNC);
	first_look_wait(CO_IDLE_MS);
	r = first_link_state();
	for (i = 0u; i < 8u; i++) /* 200-207 */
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
	first_core_rec(CO_T_OFF, 0u, r, co_rec, 12u);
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
		first_core_rec(CO_T_CLOCK, 1u, FL_OK, co_rec, 16u);
		co_video();
		(void)co_frames(CO_LOCK_N);
		co_sink(0u);
		co_measure();
		for (i = 0u; i < CO_COLOURS; i++)
			co_crc(i);
		co_hold();
		co_sink(1u);
	} else { /* the display clock or its timing does not run: no video */
		co_rec_pll();
		first_core_rec(CO_T_CLOCK, 1u, FL_SILENT, co_rec, 12u);
	}
	co_off();
}
