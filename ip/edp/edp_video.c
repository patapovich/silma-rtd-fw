// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * eDP transmitter stream: video set-up and on, pattern, FIFO; power-down.
 *
 * Register sequences: spec/seq/video_on.tsv and spec/seq/panel_off.tsv.
 * Values of the panel come from the panel profile; the board's lane wiring (P/N swap, no lane
 * swap) is a board fact of spec/edp/edp_phy.md. Shared run state: ip/edp/edp_int.h.
 */
#include "chip_fields.h"
#include "chip_seq.h"
#include "hal/reg.h"
#include "hal/delay.h"
#include "ip/edp/aux.h"
#include "ip/edp/edp.h"
#include "ip/edp/edp_int.h"
#include "kernel/k.h"
#include "panel/panel.h"

/*
 * panel/panel.h: the profile arrays hold their register bytes in address order (cmu: descending),
 * so the index of a byte is its register distance from the first one (profile-index)
 */
#define WR_UP(arr, first, r) reg_wr(r##_REG, panel.arr[(uint8_t)(r##_REG - first##_REG)])

/* ---- video stream */
/**
 * edptx_video_setup() - stream timing, MSA, TU and FIFO set-up
 *
 * See spec/seq/video_on.tsv steps 2-43.
 *
 * Context: main.
 */
void edptx_video_setup(void)
{
	/* progressive, single MAC */
	reg_upd(EDPTX_TOP_REG, EDPTX_TOP_FB_MASK, EDPTX_TOP_FB_SINGLE);
	/* CTS FIFO reset */
	reg_upd(EDPTX_CTSFIFO_REG, EDPTX_CTSFIFO_CTS_MASK, EDPTX_CTSFIFO_CTS_RESET);
	reg_upd(EDPTX_CTSFIFO_REG, EDPTX_CTSFIFO_CTS_MASK, EDPTX_CTSFIFO_CTS_RUN);
	WR_UP(mvid, EDPTX_MVID_H, EDPTX_MVID_H); /* Mvid, high byte first */
	WR_UP(mvid, EDPTX_MVID_H, EDPTX_MVID_M);
	WR_UP(mvid, EDPTX_MVID_H, EDPTX_MVID_L);
	WR_UP(nvid, EDPTX_NVID_H, EDPTX_NVID_H); /* Nvid */
	WR_UP(nvid, EDPTX_NVID_H, EDPTX_NVID_M);
	WR_UP(nvid, EDPTX_NVID_H, EDPTX_NVID_L);
	/* buffers on their triggers, firmware M/N (self-clearing trigger), MSA block reset */
	(void)seq_play(seq_video_msa, &edptx_seq_ctx);
	/*
	 * MSA timing in address order, high byte first (constant addresses: the gates follow
	 * each write)
	 */
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_HTOTAL_H);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_HTOTAL_L);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_HSTART_H);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_HSTART_L);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_HWIDTH_H);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_HWIDTH_L);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_HSYNC_H);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_HSYNC_L);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_VTOTAL_H);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_VTOTAL_L);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_VSTART_H);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_VSTART_L);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_VHEIGHT_H);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_VHEIGHT_L);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_VSYNC_H);
	WR_UP(msa, EDPTX_MSA_HTOTAL_H, EDPTX_MSA_VSYNC_L);
	/* RGB, 8 bpc */
	reg_upd(EDPTX_MSA_MISC0_REG, EDPTX_MSA_MISC0_MISC0_MASK, panel.misc0);
	/* MISC1, MSA trigger now (self-clearing), H delay off, pixel gen. reset */
	(void)seq_play(seq_video_pixgen, &edptx_seq_ctx);
	reg_wr(EDPTX_TU_SIZE_REG, panel.tu_size_symbols); /* TU size */
	WR_UP(tu_valid, EDPTX_TU_INT, EDPTX_TU_INT);      /* TU valid, integer part */
	WR_UP(tu_valid, EDPTX_TU_INT, EDPTX_TU_FRAC);     /* TU valid, fraction */
	WR_UP(vdata, EDPTX_VDATA_H, EDPTX_VDATA_H);       /* valid data, high byte */
	WR_UP(vdata, EDPTX_VDATA_H, EDPTX_VDATA_L);       /* valid data, low byte */
	/* hardware H delay on (then >= 45 ms) */
	reg_upd(EDPTX_LFIFO_WL_REG, EDPTX_LFIFO_WL_HDLY_MASK, EDPTX_LFIFO_WL_HDLY_ON);
}

/**
 * edptx_send_video() - start the video stream
 *
 * See spec/seq/video_on.tsv steps 45-49.
 *
 * Context: main.
 */
void edptx_send_video(void)
{
	/* secondary end, high byte */
	reg_wr(EDPTX_ARB_SEC_H_REG, EDPTX_ARB_SEC_H_SEC_END_16);
	/* secondary end, low byte */
	reg_wr(EDPTX_ARB_SEC_L_REG, EDPTX_ARB_SEC_L_SEC_END_16);
	/* clear the FIFO status flags */
	/* P9C.A4: W1C every flag, reserved bit 0 written 1 */
	reg_wr(EDPTX_PG_FIFO_REG,
	       EDPTX_PG_FIFO_ERR_CLEAR_ALL | EDPTX_PG_FIFO_WL_CLEAR | EDPTX_PG_FIFO_FIXED);
	/* video pattern */
	reg_upd(EDPTX_ML_PAT_REG, EDPTX_ML_PAT_PAT_MASK, EDPTX_ML_PAT_PAT_VIDEO);
	/* change at V sync */
	reg_upd(EDPTX_ML_PAT_REG, EDPTX_ML_PAT_CHG_MASK, EDPTX_ML_PAT_CHG_VSYNC);
}

/**
 * edptx_pattern() - the main link pattern byte
 *
 * Return: the byte as read.
 * Context: main.
 */
uint8_t edptx_pattern(void)
{
	return reg_rd(EDPTX_ML_PAT_REG);
}

/**
 * edptx_fifo_flags() - the pixel FIFO flags
 *
 * Return: the flag byte as read.
 * Context: main.
 */
uint8_t edptx_fifo_flags(void)
{
	return reg_rd(EDPTX_PG_FIFO_REG);
}

/**
 * edptx_fifo_clear() - clear all pixel FIFO flags
 *
 * Context: main.
 */
void edptx_fifo_clear(void)
{
	/* P9C.A4: W1C every flag, reserved bit 0 written 1 */
	reg_wr(EDPTX_PG_FIFO_REG,
	       EDPTX_PG_FIFO_ERR_CLEAR_ALL | EDPTX_PG_FIFO_WL_CLEAR | EDPTX_PG_FIFO_FIXED);
}

/* ---- power-down */
/**
 * edptx_port_off() - SSC, LDO, bias and port A, pull-down, CMU off
 *
 * See spec/seq/panel_off.tsv steps 7-11.
 *
 * Context: main.
 */
void edptx_port_off(void)
{
	/*
	 * SSC off, LDO off, bias and port A off (bit 5 stays), port A weak pull-down on,
	 * CMU off
	 */
	(void)seq_play(seq_tx_off, &edptx_seq_ctx);
}

/**
 * edptx_clk_off() - eDP clock gate off
 *
 * See spec/seq/panel_off.tsv step 12.
 *
 * The caller clears TX_UP first.
 *
 * Context: main.
 */
void edptx_clk_off(void)
{
	/* eDP clock gate off */
	reg_upd(CLK_DCLK_GATE2_REG, CLK_DCLK_GATE2_EDPCLK_MASK, CLK_DCLK_GATE2_EDPCLK_OFF);
}

/**
 * edptx_lanes_off() - lanes off
 *
 * See spec/seq/panel_off.tsv steps 13-14.
 *
 * Context: main.
 */
void edptx_lanes_off(void)
{
	reg_wr(EDPTX_LANES_REG, EDPTX_LANES_LANES_NONE); /* lanes off */
	/* PHY reset */
	reg_upd(EDPTX_PHYRST_REG, EDPTX_PHYRST_RSTN_MASK, EDPTX_PHYRST_RSTN_RESET);
}
