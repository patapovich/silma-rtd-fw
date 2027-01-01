// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The video stream on the trained main link (seq/video_on.tsv), for the display timing the
 * caller runs: M / N, MSA, transfer unit, then video instead of the idle pattern. What does not
 * depend on the timing is written as a constant, so that the write gate sees it
 * (spec/first/writes_stream.tsv).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/kshared.h"
#include "loader/first_look.h"
#include "loader/first_stream.h"

#define ST_NVID    32768u /* seq/video_on.tsv steps 8-10 */
#define ST_DEPTH_8 1u     /* bits 7:5 of MISC0, 8 bits a colour; RGB = 0 below */
#define ST_TU      32u    /* seq/video_on.tsv step 38: symbols of a transfer unit */
#define ST_TU_BITS 3u     /* seq/video_on.tsv steps 39, 40: eighths of a symbol */
#define ST_TU_REST 7u     /* seq/video_on.tsv step 40 */
/* 3 bytes a pixel on 4 lanes: bytes of a line on each (seq/video_on.tsv step 41) */
#define ST_VDATA   (STREAM_H_ACTIVE / 4u * 3u)
#define ST_MVID_MS 5u  /* many times the 121 us of 32768 link clocks */
#define ST_HDLY_MS 45u /* seq/video_on.tsv step 44 */
#define ST_IDLE_MS 45u /* spec/panel/lp097qx1.md t_vcc_after_idle, 40 ms, and more */

struct first_stream XDATA first_stream;
uint8_t XDATA first_stream_seen[4];

/* the display clock against the link clock, counted by the transmitter: Mvid for Nvid 8000 */
static void st_count(void)
{
	reg_upd(EDPTX_MN_CTRL_REG, EDPTX_MN_CTRL_HWCNT_MASK, EDPTX_MN_CTRL_HWCNT_HW_COUNT);
	first_look_wait(ST_MVID_MS);
	first_stream_seen[1] = reg_rd(EDPTX_MVID_HW_H_REG);
	first_stream_seen[2] = reg_rd(EDPTX_MVID_HW_M_REG);
	first_stream_seen[3] = reg_rd(EDPTX_MVID_HW_L_REG);
	reg_upd(EDPTX_MN_CTRL_REG, EDPTX_MN_CTRL_HWCNT_MASK, EDPTX_MN_CTRL_HWCNT_FIRMWARE);
}

/* the timing of the stream as the panel is told of it (steps 14-34) */
static void st_msa(void)
{
	reg_upd(EDPTX_MAC_RST_REG, EDPTX_MAC_RST_MSA_RST_MASK, REG_FIELDS_ON);
	reg_upd(EDPTX_MAC_RST_REG, EDPTX_MAC_RST_MSA_RST_MASK, REG_FIELDS_OFF);
	reg_wr(EDPTX_MSA_HTOTAL_H_REG, HI8(first_stream.h_total));
	reg_wr(EDPTX_MSA_HTOTAL_L_REG, LO8(first_stream.h_total));
	reg_wr(EDPTX_MSA_HSTART_H_REG, HI8(STREAM_H_START));
	reg_wr(EDPTX_MSA_HSTART_L_REG, LO8(STREAM_H_START));
	reg_wr(EDPTX_MSA_HWIDTH_H_REG, HI8(STREAM_H_ACTIVE));
	reg_wr(EDPTX_MSA_HWIDTH_L_REG, LO8(STREAM_H_ACTIVE));
	reg_wr(EDPTX_MSA_HSYNC_H_REG, HI8(STREAM_H_SYNC));
	reg_wr(EDPTX_MSA_HSYNC_L_REG, LO8(STREAM_H_SYNC));
	reg_wr(EDPTX_MSA_VTOTAL_H_REG, HI8(first_stream.v_total));
	reg_wr(EDPTX_MSA_VTOTAL_L_REG, LO8(first_stream.v_total));
	reg_wr(EDPTX_MSA_VSTART_H_REG, HI8(first_stream.v_start));
	reg_wr(EDPTX_MSA_VSTART_L_REG, LO8(first_stream.v_start));
	reg_wr(EDPTX_MSA_VHEIGHT_H_REG, HI8(STREAM_V_ACTIVE));
	reg_wr(EDPTX_MSA_VHEIGHT_L_REG, LO8(STREAM_V_ACTIVE));
	reg_wr(EDPTX_MSA_VSYNC_H_REG, HI8(STREAM_V_SYNC));
	reg_wr(EDPTX_MSA_VSYNC_L_REG, LO8(STREAM_V_SYNC));
	reg_upd(EDPTX_MSA_MISC0_REG, EDPTX_MSA_MISC0_MISC0_MASK, ST_DEPTH_8 << 5);
	reg_upd(EDPTX_MSA_MISC1_REG,
		EDPTX_MSA_MISC1_Y_ONLY_MASK | EDPTX_MSA_MISC1_STEREO_MASK |
			EDPTX_MSA_MISC1_VTOTAL_EVEN_MASK,
		REG_FIELDS_OFF);
	reg_upd(EDPTX_MSA_CTRL_REG, EDPTX_MSA_CTRL_MSA_MASK | EDPTX_MSA_CTRL_WHEN_MASK,
		EDPTX_MSA_CTRL_MSA_LOAD | EDPTX_MSA_CTRL_WHEN_AT_TRIGGER);
}

/*
 * steps 2-43, before them the framing of the main link (seq/dptx_init.tsv step 24): the idle
 * pattern does without it, a picture does not
 */
void first_stream_set(void)
{
	first_stream_seen[0] = reg_rd(EDPTX_ARB_CTRL_REG);
	reg_upd(EDPTX_ARB_CTRL_REG, EDPTX_ARB_CTRL_ARB_MASK, REG_FIELDS_ON);
	reg_upd(EDPTX_TOP_REG, EDPTX_TOP_FB_MASK, EDPTX_TOP_FB_SINGLE);
	reg_upd(EDPTX_CTSFIFO_REG, EDPTX_CTSFIFO_CTS_MASK, EDPTX_CTSFIFO_CTS_RESET);
	reg_upd(EDPTX_CTSFIFO_REG, EDPTX_CTSFIFO_CTS_MASK, EDPTX_CTSFIFO_CTS_RUN);
	reg_wr(EDPTX_NVID_H_REG, HI8_24(ST_NVID));
	reg_wr(EDPTX_NVID_M_REG, HI8(ST_NVID));
	reg_wr(EDPTX_NVID_L_REG, LO8(ST_NVID));
	st_count();
	reg_wr(EDPTX_MVID_H_REG, REG_FIELDS_OFF); /* Mvid < Nvid: 16 bits */
	reg_wr(EDPTX_MVID_M_REG, HI8(first_stream.mvid));
	reg_wr(EDPTX_MVID_L_REG, LO8(first_stream.mvid));
	reg_upd(EDPTX_MSA_CTRL_REG, EDPTX_MSA_CTRL_WHEN_MASK, EDPTX_MSA_CTRL_WHEN_AT_TRIGGER);
	reg_upd(EDPTX_MN_CTRL_REG, EDPTX_MN_CTRL_HWCNT_MASK | EDPTX_MN_CTRL_DB_MASK,
		EDPTX_MN_CTRL_HWCNT_FIRMWARE | EDPTX_MN_CTRL_DB_LOAD);
	reg_upd(EDPTX_MN_SRC_REG, EDPTX_MN_SRC_MNAUTO_MASK, REG_FIELDS_OFF);
	st_msa();
	reg_upd(EDPTX_LFIFO_WL_REG, EDPTX_LFIFO_WL_HDLY_MASK, EDPTX_LFIFO_WL_HDLY_OFF);
	reg_upd(EDPTX_MAC_RST_REG, EDPTX_MAC_RST_PIXGEN_RST_MASK, REG_FIELDS_ON);
	reg_upd(EDPTX_MAC_RST_REG, EDPTX_MAC_RST_PIXGEN_RST_MASK, REG_FIELDS_OFF);
	reg_wr(EDPTX_TU_SIZE_REG, LO8(ST_TU));
	reg_wr(EDPTX_TU_INT_REG, LO8(first_stream.tu >> ST_TU_BITS));
	reg_wr(EDPTX_TU_FRAC_REG, LO8(first_stream.tu) & ST_TU_REST);
	reg_wr(EDPTX_VDATA_H_REG, HI8(ST_VDATA));
	reg_wr(EDPTX_VDATA_L_REG, LO8(ST_VDATA));
	reg_upd(EDPTX_LFIFO_WL_REG, EDPTX_LFIFO_WL_HDLY_MASK, EDPTX_LFIFO_WL_HDLY_ON);
	first_look_wait(ST_HDLY_MS);
}

/* steps 45-49 */
void first_stream_video(void)
{
	reg_wr(EDPTX_ARB_SEC_H_REG, EDPTX_ARB_SEC_H_SEC_END_16);
	reg_wr(EDPTX_ARB_SEC_L_REG, EDPTX_ARB_SEC_L_SEC_END_16);
	reg_wr(EDPTX_PG_FIFO_REG,
	       EDPTX_PG_FIFO_ERR_CLEAR_ALL | EDPTX_PG_FIFO_WL_CLEAR | EDPTX_PG_FIFO_RSV0_MASK);
	reg_upd(EDPTX_ML_PAT_REG, EDPTX_ML_PAT_PAT_MASK, EDPTX_ML_PAT_PAT_VIDEO);
	reg_upd(EDPTX_ML_PAT_REG, EDPTX_ML_PAT_CHG_MASK, EDPTX_ML_PAT_CHG_VSYNC);
}

void first_stream_idle(void)
{
	reg_upd(EDPTX_ML_PAT_REG, EDPTX_ML_PAT_PAT_MASK | EDPTX_ML_PAT_CHG_MASK,
		EDPTX_ML_PAT_PAT_IDLE | EDPTX_ML_PAT_CHG_VSYNC);
	first_look_wait(ST_IDLE_MS);
}
