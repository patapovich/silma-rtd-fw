/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel profile (decision 2026-12-06, docs/DECISIONS.md): every panel-specific value of Silma lives
 * in one profile, the generated panel_profile.c, made from the file of the panel in hw/panels/. The
 * M1a sequences name its keys as PANEL.<key>. The profile holds the timing numbers and the register
 * bytes derived from them (formulas in spec/edp and next to each value in the profile);
 * tests/host/test_panel_profile.c derives the bytes again from the numbers. Multi-byte register
 * values are stored as bytes, most significant byte first (coding rule 3).
 *
 * In the image it is one block of data at a fixed place, with a head and a sum (spec/edp/
 * panel_block.md, design:panel-block). It holds values only: no pin, no register address and no
 * place in the flash.
 */
#ifndef SILMA_LIB_PANEL_H
#define SILMA_LIB_PANEL_H

#include "port/compiler.h"

/*
 * (spec/edp/panel_block.md): the last 256 bytes of the common area, which every code bank
 * has at the same address, so code of any bank reads the block in place. tools/linkcheck.py keeps
 * the code below it
 */
#define PANEL_BLOCK_AT 0x6F00u
/* what is wrong with a block that is not used (svc/svc_panel_data.c, tools/gen_panel.py) */
#define PANEL_BAD_MAGIC  1u
#define PANEL_BAD_LAYOUT 2u
#define PANEL_BAD_SIZE   3u
#define PANEL_BAD_SUM    4u
#define PANEL_BAD_WAITS  5u /* a wait of the power sequence */
#define PANEL_BAD_LINK   6u /* lanes, lane speed or colour depth */
#define PANEL_BAD_TIMING 7u
#define PANEL_BAD_CLOCK  8u
#define PANEL_BAD_LIMITS 9u
/* the head. The layout number goes up when a member changes its place or its meaning */
#define PANEL_BLOCK_MAGIC0 0x53u /* 'S' */
#define PANEL_BLOCK_MAGIC1 0x50u /* 'P' */
#define PANEL_BLOCK_LAYOUT 1u
#define PANEL_MAGIC_LEN    2u
/* the sum: CRC-16 of settings_log.h over every byte of the block before it */
#define PANEL_SUM_LEN 2u

/*
 * display format port values before P0_28 (seq/display_freerun.tsv steps 4-21); their indexes are
 * code: ip/scaler/dport_idx.h
 */
#define PANEL_DPORT_A_LEN 18u
/*
 * panel.dpll_nf slots in write order (seq/display_freerun.tsv steps 43-46);
 * the profile fills them with designated initializers on these names.
 */
#define PANEL_DPLL_NF2_IDX 0u /* DTG_DPLL_NF2_NF_MASK: (N - 2)[3:0], F[19:16] */
#define PANEL_DPLL_NF3_IDX 1u /* DTG_DPLL_NF3: F[15:8] */
#define PANEL_DPLL_NF4_IDX 2u /* DTG_DPLL_NF4: F[7:0] */
#define PANEL_DPLL_NF1_IDX 3u /* DTG_DPLL_NF1_APPLY_MASK | DTG_DPLL_NF1_NHI_MASK */
#define PANEL_DPLL_NF_LEN  4u
/* gen_panel keys freerun_khz.0-2 (spec/edp/panel_profile.tsv): 24 bits hold the DCLK in kHz */
#define PANEL_DCLK_BYTES  3u
#define PANEL_DPORT_B_LEN 9u /* after P0_28 (seq/display_freerun.tsv steps 24-32) */
#define PANEL_DPORT_LEN   (PANEL_DPORT_A_LEN + PANEL_DPORT_B_LEN)
#define PANEL_MSA_LEN     16u /* P9C_B7..P9C_C6 (seq/video_on.tsv steps 16-31) */
#define PANEL_TIERS       2u  /* the tiers a plan may use: 0 verified, 1 nominal */
#define PANEL_IDS         4u  /* the rows id_1.. id_4 of spec/video/panel_limits.tsv */
#define PANEL_ID_LEN      4u  /* EDID bytes 8-11, maker id and product code */

/* the window of one confidence tier (lib/mode_policy.c) */
struct panel_tier {
	uint32_t dclk_min_khz;
	uint32_t dclk_max_khz;
	uint32_t lr_cap_hz; /* 0 = no cap beyond dclk_max / dh_min */
	uint32_t f_min_mhz;
	uint16_t vblank_us;
	uint16_t dh_max;
};

/*
 * The members of the block lie at multiples of their size, so every compiler lays them out without
 * gaps (the generated file checks the size). The learner's has the panel's part alone
 */
struct panel_profile {
#ifndef SILMA_LEARN
	/* ---- head of the block */
	uint8_t magic[PANEL_MAGIC_LEN]; /* PANEL_BLOCK_MAGIC0, PANEL_BLOCK_MAGIC1 */
	uint8_t layout;                 /* PANEL_BLOCK_LAYOUT */
	uint8_t size;                   /* bytes of the block, the sum too */
	/* ---- limits (spec/video/panel_limits.tsv, design:panel-limits) */
	struct panel_tier tier[PANEL_TIERS]; /* verified, nominal */
	uint32_t dclk_typ_khz;               /* display clock the DH rule aims at */
	uint16_t follow_vblank_us; /* longest blank of one frame of a variable refresh source */
	uint16_t dh_min;           /* shortest display H total of every tier, pixels */
	uint16_t dv_min_full;      /* shortest display V total at full height, lines */
	uint16_t dv_min_win;       /* the same of a window under full height */
#endif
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
	/* PANEL_DPORT_A_LEN of them go before P0_28 */
	uint8_t dport[PANEL_DPORT_A_LEN + PANEL_DPORT_B_LEN];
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
#ifndef SILMA_LEARN
	/* ---- the limits of one byte */
	uint8_t dh_mult; /* the display H total is a multiple of it */
	uint8_t fp_min;  /* shortest display V front porch, lines */
	/* ---- what the panel says it is (spec/edp/panel_id.md): PANEL_IDS ids, all 0 = no more */
	uint8_t id[PANEL_IDS * PANEL_ID_LEN];
	uint8_t fill; /* 0: the sum lies at an even place */
	uint16_t sum;
#endif
};

/* the profile of the panel (the Makefile's PAIR_DIR selects the file) */
#ifdef SILMA_LEARN
extern struct panel_profile XDATA panel; /* the learner gets it from its host (spec/learn/) */
#else
extern const struct panel_profile CODE PLACED_AT(PANEL_BLOCK_AT) panel;
#endif

/**
 * panel_dclk_khz() - free-run display clock of the profile
 *
 * Context: any.
 * Return: panel.freerun_khz as one number, in kHz.
 */
uint32_t panel_dclk_khz(void);

#endif /* SILMA_LIB_PANEL_H */
