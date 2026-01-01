/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Receiver PHY of the HDMI input (spec/seq/rx_phy_init.tsv,
 * spec/seq/rx_phy_lock.tsv):
 * terminations, bias, CMU and the clock and data recovery of the four TMDS lanes. Writer of the
 * RXPHY_* registers (spec/video/owners.tsv); one variant per chip (phy_rl6492.c). Main context
 * only. The lock runs as a step function (INTERFACES L6): hdmirx_phy_lock_begin() once, then
 * hdmirx_phy_lock_step() until it returns STEP_DONE or STEP_FAIL.
 */
#ifndef SILMA_IP_HDMI_RX_PHY_H
#define SILMA_IP_HDMI_RX_PHY_H

#include <stddef.h> /* NULL: hdmirx_phy_retrig_begin() callers without knobs */

#include "port/compiler.h"
#include "lib/records.h" /* bool, STEP_*, E_* */

#ifndef SILMA_LAB
#define SILMA_LAB 0 /* the Makefile passes -DSILMA_LAB; a host build without it is not LAB */
#endif

/* hdmirx_phy_errors words: lanes 0-3, then the BER-timer read-back (interface layout) */
#define HDMIRX_PHY_ERR_LANES 4u
#define HDMIRX_PHY_ERR_BER   HDMIRX_PHY_ERR_LANES
#define HDMIRX_PHY_ERR_WORDS (HDMIRX_PHY_ERR_BER + 1u)

/* hdmirx_phy_retrig_begin flags (design:lab-sweep: the LAB C5 34 k bits, E13 / K1) */
#define HDMIRX_RETRIG_KEEP_ADAPT 0x01u /* leave the adaptation window open */
#define HDMIRX_RETRIG_SKIP_KOFS  0x02u /* skip the K-offset restart */
#define HDMIRX_RETRIG_FLAGS      (HDMIRX_RETRIG_KEEP_ADAPT | HDMIRX_RETRIG_SKIP_KOFS)

/**
 * struct rxphy_knobs - the knob whole bytes of a CDR re-trigger (spec/seq/rx_phy_retrig.tsv
 * step 3)
 * @kp: digital CDR gain of lanes 0-2 (CMU path)
 * @icp: charge pump code of the CDR loop (analog-CDR path; the field, the other bits stay)
 * @le_start: equaliser start value of the three data lanes
 */
struct rxphy_knobs {
	uint8_t kp;
	uint8_t icp;
	uint8_t le_start;
};

void hdmirx_phy_init(void);
void hdmirx_phy_term(bool on);
void hdmirx_phy_lock_begin(uint8_t band, uint16_t tmds_count);
uint8_t hdmirx_phy_lock_step(void);
uint8_t hdmirx_phy_readapt_step(void);
void hdmirx_phy_retrig_begin(const struct rxphy_knobs XDATA *k, uint8_t flags) BANKED;
uint8_t hdmirx_phy_retrig_step(void) BANKED;
uint8_t hdmirx_phy_retrig_cell(uint8_t cell, uint8_t flags) BANKED;
uint8_t hdmirx_phy_error(void);
bool hdmirx_phy_on_analog(void);
/* hdmirx_phy_cdr_path: 0 = CMU path, else HDMIRX_PHY_PATH_ANALOG | VCO band (HR 1F) */
#define HDMIRX_PHY_PATH_ANALOG 0x80u
uint8_t hdmirx_phy_cdr_path(void);
void hdmirx_phy_errors_on(bool on);
void hdmirx_phy_errors(uint16_t XDATA *lane);

/* LAB builds: the CDR sweep writes of C5 35 / 36 (ip/hdmi_rx/phy_rl6492_lab.c, code bank 1) */
#if SILMA_LAB
uint8_t hdmirx_phy_lab_write(uint8_t pg, uint8_t lo, uint8_t v, uint8_t band0,
			     uint8_t XDATA *rd) BANKED;
uint8_t hdmirx_phy_lab_band(void) BANKED;
void hdmirx_phy_lab_restore(void) BANKED;
#else
/*
 * SILMA_LAB = 0: typed no-ops, C99 inline like aux_lab_noretry() (docs/code_style_examples.md 33,
 * 35): no sweep writes, every register is "not a row" (E_ARG), band 0, nothing to restore
 */
inline uint8_t hdmirx_phy_lab_write(uint8_t pg, uint8_t lo, uint8_t v, uint8_t band0,
				    uint8_t XDATA *rd)
{
	(void)pg;
	(void)lo;
	(void)v;
	(void)band0;
	(void)rd;
	return E_ARG;
}

inline uint8_t hdmirx_phy_lab_band(void)
{
	return 0u;
}

inline void hdmirx_phy_lab_restore(void)
{
}
#endif

#endif /* SILMA_IP_HDMI_RX_PHY_H */
