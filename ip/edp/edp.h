/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * eDP transmitter: link clock (CMU), PHY, AUX/HPD set-up, efuse drive, training patterns, stream,
 * power-down (spec/edp/edp_phy.md, aux.md, link_training.md, display_timing.md; the sequence
 * tables are named at each part below). Register writes only: the panel service owns the order,
 * the waits and the gate bits. Main context only.
 */
#ifndef SILMA_IP_EDP_H
#define SILMA_IP_EDP_H

#include "port/compiler.h"
#include "lib/records.h" /* bool */
#include "chip_fields.h"
#include "hal/reg.h"

/*
 * ---- the GDI clock back to the crystal before M0 phase 08 (spec/seq/display_power.tsv
 * steps 29-30); returns P80_06 as found
 */
uint8_t edp_gdiclk_xtal(void);
/* ---- system clock, safe-off, pins: spec/seq/sysclk_txoff.tsv */
void edptx_clk_on(void); /* P01_C8 bit 1 = 1 (the caller sets TX_UP); also at the panel power-on */
void edptx_safe_off(void);    /* idle, SSC, LDO, bias and CMU off, lanes off, PHY reset */
void edp_sysclk_select(void); /* internal clock = M2PLL / 13 (RUN clock only) */
void edp_sysclk_xtal(void);   /* internal clock = the crystal (power saving) */
/* GDI clock (DP Tx AUX clock) = M2PLL / 13 (RUN clock only) */
void edp_gdiclk_select(void);
void edptx_pins_init(void); /* P10_20..29 = 0x04, P10_36..38 = 0x03 */
void edp_adc_bandgap(void); /* ADC bandgap/MBIAS on, SOG bias from the ADC */
/* ---- link clock: spec/seq/dptx_cmu.tsv */
void edptx_cmu_start(void);   /* CMU off if on, settings, N.F, CMU power on */
void edp_cmu_wdt(uint8_t on); /* CMU watchdog */
void edptx_cmu_off(void);     /* P55_00 bit 3 = 0 */
/* bits of the edptx_phy_check mask, one per checked register */
#define EDPTX_PHY_BAD_TYPE   (1u << 0u)
#define EDPTX_PHY_BAD_PWR    (1u << 1u)
#define EDPTX_PHY_BAD_CMU    (1u << 2u)
#define EDPTX_PHY_BAD_CLK    (1u << 3u)
#define EDPTX_PHY_BAD_RST    (1u << 4u)
#define EDPTX_PHY_BAD_LANES  (1u << 5u)
#define EDPTX_PHY_BAD_DBLCUR (1u << 6u)
#define EDPTX_PHY_BAD_Z0     (1u << 7u)
/* ---- AUX / HPD set-up and efuse: spec/seq/dptx_init.tsv */
void edptx_aux_hpd_init(void);  /* AUX, HPD detection, small FIFO, arbiter */
uint8_t edptx_efuse_read(void); /* E_OK, AUX_REPLY_TIMEOUT (status 3: no done in 1 ms) */
uint8_t edptx_efuse_byte(void); /* the byte read (0 when the read did not finish) */
/*
 * DEBUG eFuse dump (C5 4C, spec/edp/efuse_dump.md, BL-159): DEBUG builds link
 * ip/edp/edp_efuse_dbg.c (code bank 5); release, LAB and DP builds do not. edptx_efuse_win holds
 * the 16 data bytes P24_A6..P24_B5 (spec/seq/dptx_init.tsv step 28), then the
 * status (E_OK or AUX_REPLY_TIMEOUT), then a sequence byte the dump steps after each run.
 */
#define EDPTX_EFUSE_DATA_LEN 16u                  /* belief: the data window P24_A6..P24_B5 */
#define EDPTX_EFUSE_WIN_ST   EDPTX_EFUSE_DATA_LEN /* the status after the data */
#define EDPTX_EFUSE_WIN_SEQ  (EDPTX_EFUSE_DATA_LEN + 1u) /* the sequence byte last */
#define EDPTX_EFUSE_WIN_LEN  (EDPTX_EFUSE_DATA_LEN + 2u) /* data, status, sequence */
extern uint8_t XDATA edptx_efuse_win[EDPTX_EFUSE_WIN_LEN];
void edptx_efuse_dump(uint8_t type1, uint8_t addr) BANKED; /* main only, DEBUG / DP */
/*
 * DEBUG spread spectrum sampler (C5 4E, spec/edp/edp_phy.md "Spread spectrum", BL-178): DEBUG
 * builds link ip/edp/edp_ssc_dbg.c (code bank 5); release, LAB and DP builds do not. edptx_ssc_win
 * holds the pairs (register byte, Timer2 low byte), then the status (E_OK, or E_ORDER without the
 * display clock), the source, the Timer2 reload low byte and a sequence byte stepped last.
 */
#define EDPTX_SSC_DATA_LEN 128u               /* 64 pairs, about two or more modulation periods */
#define EDPTX_SSC_WIN_ST   EDPTX_SSC_DATA_LEN /* the status after the pairs */
#define EDPTX_SSC_WIN_SRC  (EDPTX_SSC_DATA_LEN + 1u) /* the source sampled */
#define EDPTX_SSC_WIN_RCAP (EDPTX_SSC_DATA_LEN + 2u) /* the Timer2 reload low byte */
#define EDPTX_SSC_WIN_SEQ  (EDPTX_SSC_DATA_LEN + 3u) /* the sequence byte last */
#define EDPTX_SSC_WIN_LEN  (EDPTX_SSC_DATA_LEN + 4u) /* pairs, status bytes, sequence */
extern uint8_t XDATA edptx_ssc_win[EDPTX_SSC_WIN_LEN];
void edptx_ssc_sample(uint8_t src) BANKED; /* main only, DEBUG */
void edptx_aux_opts(void);                 /* AUX FIFO options, AUX interrupt enables off */
/* ---- PHY on: spec/seq/panel_on.tsv */
void edptx_phy_on(void);       /* PHY power, lanes and termination on */
uint8_t edptx_phy_check(void); /* mask of the bytes that differ (0 = all as written) */
uint8_t edptx_hpd(void);       /* P9C_70 bit 2: 1 = HPD high */
uint8_t edptx_hpd_ctrl(void);  /* P9C_70 (bit 2 the debounced HPD level) */
/* clear P9C_71, P9D_F5 bit 6, P9D_F7 bits 3:0 (write 1 to clear) */
void edptx_hpd_record_clear(void);
/* the HPD and AUX PHY event record: P9C_71, P9C_7A, P9C_7B, P9D_F5 */
void edptx_hpd_record_read(uint8_t XDATA *out4);
uint8_t edptx_cmu_status(void); /* P38_D4 (bit 7 ready) */
/* ---- link training, transmitter side: spec/seq/link_training.tsv */
void edptx_set_link(bool enhanced_framing);           /* framing, lane routing */
void edptx_set_drive(uint8_t drive, uint8_t preemph); /* fixed level, every lane */
void edptx_training_begin(void) BANKED;               /* BIST pattern mode, 4 lanes */
void edptx_send_tps1(bool ssc);                       /* SSC on / off, training pattern 1 */
void edptx_send_tps2(void);                           /* training pattern 2 */
void edptx_scrambler_on(bool assr);                   /* after a passed training */
void edptx_training_off(void);                        /* idle pattern, BIST off */
/* ---- video stream: spec/seq/video_on.tsv */
void edptx_video_setup(void);   /* stream timing, MSA, TU and FIFO set-up */
void edptx_send_video(void);    /* video pattern, FIFO flags cleared */
uint8_t edptx_pattern(void);    /* P9C_01 */
uint8_t edptx_fifo_flags(void); /* P9C_A4 */
void edptx_fifo_clear(void);    /* P9C_A4: all flags */
/* ---- M1b handover (ip/edp/edp_stream.c) */
struct dp_stream;                                       /* lib/disp_plan.h */
void edptx_set_stream(const struct dp_stream XDATA *s); /* MSA totals, Mvid, TU */
/* ---- power-down: spec/seq/panel_off.tsv, spec/seq/fault_paths.tsv */
void edptx_send_idle(void); /* idle pattern, change at V sync */
void edptx_port_off(void);  /* SSC, LDO, bias and port A, pull-down, CMU */
void edptx_clk_off(void);   /* eDP clock gate off (the caller clears TX_UP first) */
void edptx_lanes_off(void); /* lanes off, PHY reset */

/* LAB builds (ip/edp/edp_lab.c): raw status reads for the LAB CMU restart (C5 22) */
/**
 * edptx_txa_pwr() - read the Tx analog power register
 *
 * Context: main only, LAB builds; BANKED (code bank 1, docs/banking.md), never from an ISR.
 * Return: the raw byte, exported to the LAB block as it is.
 */
uint8_t edptx_txa_pwr(void) BANKED;

/**
 * edptx_cmu_mode() - read the CMU mode register
 *
 * Context: main only, LAB builds; BANKED (code bank 1, docs/banking.md), never from an ISR.
 * Return: the raw byte, exported to the LAB block as it is.
 */
uint8_t edptx_cmu_mode(void) BANKED;

/**
 * edptx_clk_gate_snapshot() - read the clock gate byte of the eDP transmitter (P01.C8) for the
 * status block
 *
 * Context: main context.
 * Return: the register byte as read.
 */
inline uint8_t edptx_clk_gate_snapshot(void)
{
	return reg_rd(CLK_DCLK_GATE2_REG);
}

/**
 * edp_sysclk_snapshot() - read the internal clock select byte (P00.22) for the status block
 *
 * Context: main context.
 * Return: the register byte as read.
 */
inline uint8_t edp_sysclk_snapshot(void)
{
	return reg_rd(CLK_SYS_SEL_REG);
}

/**
 * edptx_pin_lane_snapshot() - read the pin function byte of main-link lane pin 58 (P10.20) for the
 * status block
 *
 * Context: main context.
 * Return: the register byte as read.
 */
inline uint8_t edptx_pin_lane_snapshot(void)
{
	return reg_rd(SYS_PIN58_FN_REG);
}

/**
 * edptx_pin_aux_snapshot() - read the pin function byte of AUX P (P10.36) for the status block
 *
 * Context: main context.
 * Return: the register byte as read.
 */
inline uint8_t edptx_pin_aux_snapshot(void)
{
	return reg_rd(SYS_PIN83_FN_REG);
}

/* P9C_01 value of a running video stream: video pattern, changes at Vsync */
#define EDP_PATTERN_VIDEO_RUN (EDPTX_ML_PAT_PAT_VIDEO | EDPTX_ML_PAT_CHG_VSYNC)

/*
 * The bool tests below use `if (REG_VTEST(...)) return true;`: SDCC 4.6.5 keeps the caller's single
 * bit jump (jnb acc.N) only for this form; `return REG_VTEST(...) != 0u;` spills a bit local and
 * adds 4-6 bytes a caller (release asm diff of svc_panel.c, bench run m1b-debt booltest,
 * 2026-12-09).
 */
/**
 * edptx_cmu_ready() - test the ready bit of a CMU status byte (P38_D4 bit 7)
 * @st: the byte edptx_cmu_status() returned
 *
 * Context: any.
 * Return: true when the CMU reports ready (the bit is set).
 */
inline bool edptx_cmu_ready(uint8_t st)
{
	if (REG_VTEST(EDPTX_CMU_WDOG_RDY, st))
		return true;
	return false;
}

/**
 * edp_gdiclk_kept() - test the GDI clock select bit (P80_06 bit 4) of edp_gdiclk_xtal()
 * @v: the byte edp_gdiclk_xtal() returned
 *
 * Context: any.
 * Return: true when the bit is set.
 */
inline bool edp_gdiclk_kept(uint8_t v)
{
	if (REG_VTEST(CLK_GDI_SEL, v))
		return true;
	return false;
}

/**
 * edptx_fifo_error() - test the error bit of the FIFO flags (P9C_A4)
 * @v: the byte edptx_fifo_flags() returned
 *
 * Context: any.
 * Return: true when the bit is set.
 */
inline bool edptx_fifo_error(uint8_t v)
{
	if (REG_VTEST(EDPTX_PG_FIFO_ERR, v))
		return true;
	return false;
}

#endif /* SILMA_IP_EDP_H */
