/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel profile (decision 2026-12-06, docs/DECISIONS.md): every panel-specific value of Silma lives
 * in one profile, panel/<model>.c, written from spec/panel/<model>.md. The M1a sequences name its
 * keys as PANEL.<key>. The profile holds the timing numbers and the register bytes derived from
 * them (formulas in spec/edp and next to each value in the profile);
 * tests/host/test_panel_profile.c derives the bytes again from the numbers. Multi-byte register
 * values are stored as bytes, most significant byte first (coding rule 3).
 */
#ifndef SILMA_PANEL_PANEL_H
#define SILMA_PANEL_PANEL_H

#include "port/compiler.h"

/* display format port writes before P0_28 (spec/seq/display_freerun.tsv steps 4-21) */
#define PANEL_DPORT_A_LEN 18u
/*
 * dport_a / dport_b hold (index, value) byte pairs; the profile writes them and
 * ip/disp reads them through these macros only.
 */
#define PANEL_DPORT_PAIR_SIZE 2u
#define PANEL_DPORT_IDX_OFS   0u
#define PANEL_DPORT_VAL_OFS   1u
#define PANEL_DPORT_IDX(i)    ((uint8_t)((i) * PANEL_DPORT_PAIR_SIZE + PANEL_DPORT_IDX_OFS))
#define PANEL_DPORT_VAL(i)    ((uint8_t)((i) * PANEL_DPORT_PAIR_SIZE + PANEL_DPORT_VAL_OFS))
/*
 * panel.dpll_nf slots in write order (spec/seq/display_freerun.tsv steps 43-46);
 * the profile fills them with designated initializers on these names.
 */
#define PANEL_DPLL_NF2_IDX 0u /* DTG_DPLL_NF2_NF_MASK: (N - 2)[3:0], F[19:16] */
#define PANEL_DPLL_NF3_IDX 1u /* DTG_DPLL_NF3: F[15:8] */
#define PANEL_DPLL_NF4_IDX 2u /* DTG_DPLL_NF4: F[7:0] */
#define PANEL_DPLL_NF1_IDX 3u /* DTG_DPLL_NF1_APPLY_MASK | DTG_DPLL_NF1_NHI_MASK */
#define PANEL_DPLL_NF_LEN  4u
/* gen_panel keys freerun_khz.0-2 (spec/edp/panel_profile.tsv): 24 bits hold the DCLK in kHz */
#define PANEL_DCLK_BYTES  3u
#define PANEL_DPORT_B_LEN 9u  /* after P0_28 (spec/seq/display_freerun.tsv steps 24-32) */
#define PANEL_MSA_LEN     16u /* P9C_B7..P9C_C6 (spec/seq/video_on.tsv steps 16-31) */

struct panel_profile {
	/* ---- power sequence, ms (minimums; spec/edp/panel_power.md) */
	uint16_t t_vcc_settle;         /* VCC on -> transmitter start (T1) */
	uint16_t t_hpd_timeout;        /* HPD poll after the PHY settle (T2) */
	uint16_t t_lt_after_hpd;       /* HPD high -> link training (T3) */
	uint16_t t_bl_after_video;     /* video valid -> backlight on (T8) */
	uint16_t t_video_after_bl_off; /* backlight off -> video off (T9) */
	uint16_t t_vcc_after_idle;     /* idle pattern -> transmitter and VCC off */
	uint16_t t_vcc_off_min;        /* VCC off -> VCC on (T6) */
	/* ---- native timing (free run) */
	uint16_t h_total;
	uint16_t h_active;
	uint16_t h_start;
	uint16_t h_sync;
	uint16_t v_total;
	uint16_t v_active;
	uint16_t v_start;
	uint16_t v_sync;
	uint8_t freerun_khz[PANEL_DCLK_BYTES]; /* free-run DCLK in kHz, big-endian (205344) */
	uint8_t bpc;                           /* bits per colour */
	/* ---- link */
	uint8_t link_rate; /* DPCD 0x100 code */
	uint8_t lanes;
	uint8_t msa_timing_par_ignore; /* 1: DPCD 0x107 bit 7 if the sink allows (0x007 bit 6) */
	uint8_t ssc;                   /* 0: no downspread */
	/* fixed transmitter level (informative; drive and preemph are its values) */
	uint8_t swing_level;
	uint8_t preemph_level;
	uint8_t drive;      /* P55_0C table drive of the fixed level (efuse-scaled at run time) */
	uint8_t preemph;    /* P55_50..53 bits 4:0 of the fixed level */
	uint8_t cmu[3];     /* link clock N.F: P38_DF, P38_DE, P38_DD in write order */
	uint8_t ssc_set[4]; /* transmitter SSC period and step: P38_E1, P38_E2, P38_E3, P38_E4 */
	/* ---- derived display registers */
	uint8_t dport_a[PANEL_DPORT_A_LEN * PANEL_DPORT_PAIR_SIZE];
	uint8_t dport_b[PANEL_DPORT_B_LEN * PANEL_DPORT_PAIR_SIZE];
	uint8_t dpll_div;  /* DTG_DPLL_DIV under DTG_DPLL_DIV_DIV_MASK */
	uint8_t dpll_cp;   /* DTG_DPLL_CP */
	uint8_t dpll_bias; /* DTG_DPLL_BIAS under the CMU_BP_PI, CMU_IPI, CMU_VLDO masks */
	uint8_t dpll_nf[PANEL_DPLL_NF_LEN]; /* slots PANEL_DPLL_NF*_IDX */
	/* ---- derived stream registers */
	uint8_t mvid[3];
	uint8_t nvid[3];
	uint8_t msa[PANEL_MSA_LEN];
	uint8_t misc0;           /* P9C_B5 bits 7:5, 2:1 (mask 0xE6) */
	uint8_t tu_size_symbols; /* P9C_CC */
	uint8_t tu_valid[2];     /* P9C_CD, P9C_CE */
	uint8_t vdata[2];        /* P9C_CA, P9C_CB */
};

/* the profile of the board's panel (board/<board>/board.mk selects the file) */
#ifdef SILMA_LEARN
extern struct panel_profile XDATA panel; /* the learner gets it from its host (spec/learn/) */
#else
extern const struct panel_profile CODE panel;
#endif

/**
 * panel_dclk_khz() - free-run display clock of the profile
 *
 * Context: any.
 * Return: panel.freerun_khz as one number, in kHz.
 */
uint32_t panel_dclk_khz(void);

#endif /* SILMA_PANEL_PANEL_H */
