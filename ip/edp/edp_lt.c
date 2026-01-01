// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * eDP transmitter verbs of link training: link and drive set-up, training patterns,
 * scrambler, end of training.
 *
 * Register sequences: spec/seq/link_training.tsv. Panel values come
 * from the caller (panel profile); the board's lane wiring (P/N swap, no lane swap) is a
 * board fact of spec/edp/edp_phy.md. Shared run state: ip/edp/edp_int.h.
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

/* repeat the BIST pattern, a training pattern */
#define edptx_bist_train()                                                                  \
	reg_upd(EDPTX_BIST0_REG, EDPTX_BIST0_BIST_REPEAT_MASK | EDPTX_BIST0_TRAIN_PAT_MASK, \
		EDPTX_BIST0_BIST_REPEAT_ON | EDPTX_BIST0_TRAIN_PAT_TRAIN)

/* one SSC period / step register from the profile bytes (panel.ssc_set: P38_E1 first) */
#define WR_SSC(r) reg_wr(r##_REG, panel.ssc_set[(uint8_t)(r##_REG - P38_E1_REG)])

/* ---- link training */
/**
 * edptx_set_link() - framing and lane routing of the main link
 *
 * See spec/seq/link_training.tsv steps 10-15.
 * @enhanced_framing: true = enhanced framing (the sink offers it or asks for a framing change)
 *
 * The lane routing (P/N swap on every lane, no lane swap) is the board wiring of
 * spec/edp/edp_phy.md. Call before edptx_set_drive() and edptx_training_begin().
 *
 * Context: main.
 */
void edptx_set_link(bool enhanced_framing)
{
	/* digital PHY enhancement off */
	reg_upd(EDPTX_SCR_REG, EDPTX_SCR_ENH_MODE_MASK, EDPTX_SCR_ENH_MODE_OFF);
	/* enhanced framing */
	reg_upd(EDPTX_MAC_CTRL_REG, EDPTX_MAC_CTRL_ENH_FRAME_MASK,
		enhanced_framing ? EDPTX_MAC_CTRL_ENH_FRAME_ON : EDPTX_MAC_CTRL_ENH_FRAME_OFF);
	/* P/N swap on lanes 0-3 (board wiring) */
	reg_upd(EDPTX_PNSWAP_REG, EDPTX_PNSWAP_SWAP_MASK, EDPTX_PNSWAP_SWAP_ALL);
	/* no lane swap */
	reg_wr(EDPTX_LANESEL32_REG, EDPTX_LANESEL32_SEL_LANE3 | EDPTX_LANESEL32_SEL_L2_LANE2);
	reg_wr(EDPTX_LANESEL10_REG, EDPTX_LANESEL10_SEL_LANE1 | EDPTX_LANESEL10_SEL_L0_LANE0);
	reg_wr(EDPTX_SFIFO_ORDER_REG, EDPTX_SFIFO_ORDER_ORDER_BOARD); /* MAC lane order */
}

/**
 * edptx_set_drive() - transmitter level of every lane
 *
 * See spec/seq/link_training.tsv steps 16-20.
 * @drive: drive byte of the fixed level (the panel profile's value, efuse-scaled by the caller)
 * @preemph: pre-emphasis field of the fixed level (panel profile)
 *
 * Lanes 3 to 0, each pre-emphasis write followed by the drive write: this order and the one
 * drive write after every lane are the traced order (spec/edp/link_training.md row 'fixed level',
 *); the drive register is shared by the lanes, so it is
 * written again after each lane's pre-emphasis.
 *
 * Context: main.
 */
void edptx_set_drive(uint8_t drive, uint8_t preemph)
{
	reg_upd(EDPTX_PRE_L3_REG, EDPTX_PRE_L3_PRE_MASK, preemph); /* lane 3 */
	reg_wr(EDPTX_DRIVE_REG, drive);                            /* drive after each lane */
	reg_upd(EDPTX_PRE_L2_REG, EDPTX_PRE_L2_PRE_MASK, preemph); /* lane 2 */
	reg_wr(EDPTX_DRIVE_REG, drive);
	reg_upd(EDPTX_PRE_L1_REG, EDPTX_PRE_L1_PRE_MASK, preemph); /* lane 1 */
	reg_wr(EDPTX_DRIVE_REG, drive);
	reg_upd(EDPTX_PRE_L0_REG, EDPTX_PRE_L0_PRE_MASK, preemph); /* lane 0 */
	reg_wr(EDPTX_DRIVE_REG, drive);
}

/**
 * edptx_training_begin() - pattern generator ready for training
 *
 * See spec/seq/link_training.tsv steps 21-26.
 *
 * BIST mode for patterns, scrambling and enhancement off, MAC and digital PHY 4 lanes, small
 * FIFO reset pulse (sequence seq_lt_bist).
 *
 * Context: main. BANKED: common area, entered through the bank trampoline, because the link
 * training steps in code bank 5 call it and it reaches the HICODE sequencer (docs/banking.md).
 */
void edptx_training_begin(void) BANKED
{
	(void)seq_play(seq_lt_bist, &edptx_seq_ctx);
}

/**
 * edptx_send_tps1() - transmitter spread spectrum on or off, send training pattern 1
 *
 * See spec/seq/link_training.tsv steps 30-32.
 * @ssc: true = 0.5 % down-spread (the caller has set DPCD 0x107 bit 4), false = SSC off
 *
 * SSC on: period and step of the panel profile while SSC is still off, then down-spread,
 * on, bits 4:3 at reset 0 (spec/edp/edp_phy.md "Spread spectrum"; depth
 *). The CMU is locked here and the link is not trained yet, so the sink
 * clock recovery starts on the spread clock. The CMU set-up (edptx_cmu_start()) and the
 * power-down paths (edptx_safe_off(), edptx_port_off()) turn SSC off, so a new link starts
 * without it and no SSC change meets a CMU change here.
 *
 * Context: main.
 */
void edptx_send_tps1(bool ssc)
{
	if (!ssc) {
		/* transmitter SSC off */
		reg_upd(EDPTX_CMU_CTRL_REG, EDPTX_CMU_CTRL_SSC_EN_MASK, EDPTX_CMU_CTRL_SSC_EN_OFF);
	} else if ((reg_rd(EDPTX_CMU_CTRL_REG) & EDPTX_CMU_CTRL_SSC_EN_MASK) == 0u) {
		/* period and step, written while SSC is off */
		WR_SSC(P38_E1); /* tbase[11:8] */
		WR_SSC(P38_E2); /* tbase[7:0] */
		WR_SSC(P38_E3); /* step[15:8] */
		WR_SSC(P38_E4); /* step[7:0] */
		/*
		 * down-spread, SSC on; bits 4:3 (modulator order, wave) keep their reset 0 =
		 * first order, triangle: Silma never writes them, the bench depth was measured so
		 */
		reg_upd(EDPTX_CMU_CTRL_REG, EDPTX_CMU_CTRL_SPREAD_MASK | EDPTX_CMU_CTRL_SSC_EN_MASK,
			EDPTX_CMU_CTRL_SPREAD_DOWN | EDPTX_CMU_CTRL_SSC_EN_ON);
	}
	/* else: a retraining keeps the spread of the training before */
	edptx_bist_train(); /* BIST train */
	/* TP1 */
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_TP_SEL_MASK, EDPTX_BIST1_TP_SEL_TP1);
}

/**
 * edptx_send_tps2() - send training pattern 2
 *
 * See spec/seq/link_training.tsv steps 36-38.
 *
 * Context: main.
 */
void edptx_send_tps2(void)
{
	edptx_bist_train(); /* BIST train */
	/* scrambling off */
	reg_upd(EDPTX_SCR_REG, EDPTX_SCR_SCR_DIS_MASK, EDPTX_SCR_SCR_DIS_YES);
	/* TP2 */
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_TP_SEL_MASK, EDPTX_BIST1_TP_SEL_TP2);
}

/**
 * edptx_scrambler_on() - scrambling for the video after a passed training
 *
 * See spec/seq/link_training.tsv steps 45-46.
 * @assr: true when the panel uses alternate scrambler reset (seed 0xFFFE, else 0xFFFF)
 *
 * Also replaces BS by SR. Call before edptx_training_off().
 *
 * Context: main.
 */
void edptx_scrambler_on(bool assr)
{
	/* seed 0xFFFE (alternate) or 0xFFFF */
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_SEED_MASK,
		assr ? EDPTX_BIST1_SEED_SEED_FFFE : EDPTX_BIST1_SEED_SEED_FFFF);
	/* scrambling on */
	reg_upd(EDPTX_SCR_REG, EDPTX_SCR_SCR_DIS_MASK, EDPTX_SCR_SCR_DIS_NO);
	/* BS replaced by SR */
	reg_upd(EDPTX_PHYCTL_REG, EDPTX_PHYCTL_SRBS_MASK, EDPTX_PHYCTL_SRBS_ON);
}

/**
 * edptx_training_off() - idle pattern, pattern generator out of BIST mode
 *
 * See spec/seq/link_training.tsv step 48.
 *
 * Ends every training, passed or failed.
 *
 * Context: main.
 */
void edptx_training_off(void)
{
	edptx_send_idle(); /* idle pattern, change at V sync */
	/* BIST off */
	reg_upd(EDPTX_BIST1_REG, EDPTX_BIST1_BIST_MODE_MASK, EDPTX_BIST1_BIST_MODE_OFF);
	reg_upd(EDPTX_BIST0_REG, EDPTX_BIST0_BIST_REPEAT_MASK, EDPTX_BIST0_BIST_REPEAT_OFF);
}
