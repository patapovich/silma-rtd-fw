// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * LAB build only (design:lab-sweep, design:cdr-learning; spec/video/lab_write_cdr.tsv): the page-1D
 * writes of the CDR / EQ sweep (C5 35), the one page-02 row of the receiver MAC's decoder
 * error-correction level (C5 36; the receiver's only LAB writer, spec/video/owners.tsv) and their
 * restore. The receiver service calls these from the main loop only, while the sweep is armed;
 * INT1 has checked the row and the mask already, the row rule is checked here on a fresh read.
 * Code bank 1 (docs/banking.md): calls only the common area.
 */
#include "chip/chip.h"
#include "chip_fields.h"
#include "chip_rxphy.h"
#include "hal/reg.h"
#include "ip/hdmi_rx/phy.h"
#define SILMA_LAB_TAB_USER 1
#include "dbg_tables.h" /* generated: lab_cdr_tab (spec/video/lab_write_cdr.tsv) */

/*
 * LW.1D.49 rule errcnt_pairs: the four count enables and the three dynamic KP enables move as
 * groups (the PHY set writes the enables all on or all off; restore byte
 * the reference read at N30)
 */
#define ERRCNT_EN_ALL                                                            \
	(RXPHY_ERRCNT_KP_ERRCNT_EN_L0_MASK | RXPHY_ERRCNT_KP_ERRCNT_EN_L1_MASK | \
	 RXPHY_ERRCNT_KP_ERRCNT_EN_L2_MASK | RXPHY_ERRCNT_KP_ERRCNT_EN_L3_MASK)
#define DYN_KP_ALL                                                         \
	(RXPHY_ERRCNT_KP_DYN_KP_L0_MASK | RXPHY_ERRCNT_KP_DYN_KP_L1_MASK | \
	 RXPHY_ERRCNT_KP_DYN_KP_L2_MASK)

/* the rows of lab_cdr_tab a C5 35 wrote since the last restore */
static struct {
	bool touched[LAB_CDR_ENTRIES];
} phy_lab;

/*
 * The row rule of spec/video/lab_write_cdr.tsv on the value @v of a row with mask @m: one_only =
 * only the mask value (a trigger bit); band0_near = the VCO band the sweep was armed on, +-1;
 * errcnt_pairs = the count enables all on or all off and the dynamic KP enables all on or all off
 */
static bool lab_rule_ok(uint8_t rule, uint8_t m, uint8_t v, uint8_t band0)
{
	uint8_t en = (uint8_t)(v & ERRCNT_EN_ALL);
	uint8_t kp = (uint8_t)(v & DYN_KP_ALL);

	if (rule == LAB_CDR_RULE_ONE_ONLY)
		return v == m;
	if (rule == LAB_CDR_RULE_BAND0_NEAR)
		return (uint8_t)(v + 1u) >= band0 && v <= (uint8_t)(band0 + 1u);
	if (rule == LAB_CDR_RULE_ERRCNT_PAIRS)
		return (en == 0u || en == ERRCNT_EN_ALL) && (kp == 0u || kp == DYN_KP_ALL);
	return rule == LAB_CDR_RULE_MASK;
}

/**
 * hdmirx_phy_lab_write() - the C5 35 / 36 write of one register of the sweep table
 * @pg: register page: LAB_CDR_PAGE_PHY (C5 35) or LAB_CDR_PAGE_MAC (C5 36)
 * @lo: register address, low byte
 * @v: the value of the row's mask bits
 * @band0: the VCO band read when the sweep was armed (rule band0_near)
 * @rd: out: rd[0] = the register before, rd[1] = the read-back after the write
 *
 * Reads the register fresh, checks @v against the row mask and rule, writes the bits of the mask
 * and keeps the others, and marks the row for hdmirx_phy_lab_restore().
 * Context: main loop, LAB builds, sweep armed.
 * Return: E_OK, or E_ARG (no row, or @v outside the mask or the rule; nothing written).
 */
uint8_t hdmirx_phy_lab_write(uint8_t pg, uint8_t lo, uint8_t v, uint8_t band0,
			     uint8_t XDATA *rd) BANKED
{
	const uint8_t CODE *p = lab_cdr_tab;
	uint16_t a = U16(pg, lo);
	uint8_t m;
	uint8_t j;

	for (j = 0u; j < LAB_CDR_ENTRIES; j++) {
		if (p[LAB_CDR_ROW_PAGE] == pg && p[LAB_CDR_ROW_LO] == lo)
			break;
		p += LAB_CDR_ENTRY_SIZE;
	}
	if (j == LAB_CDR_ENTRIES)
		return E_ARG;
	m = p[LAB_CDR_ROW_MASK];
	/*
	 * XBYTE, not reg_*: the register is a run-time row of lab_cdr_tab, not a named field. The
	 * rows are checked at build time: gate dbgallow LC-PAGE / LC-NW / LC-REG / LC-ONLY /
	 * LC-BITS (page 1D or 02, no never-write target, a regs.tsv register row, on page 02 only
	 * the decoder error-correction level 7:5 of B7; of 1D14 only bits 1:0, of 1D17 only 7:4)
	 * and gate neverwrite rule M1B.LAB.CDR (nw_rules.json lab_cdr) allows this write site for
	 * those rows only
	 */
	rd[0] = XBYTE(a);
	if ((v & (uint8_t)(U8_MAX ^ m)) != 0u)
		return E_ARG_MASK;
	if (!lab_rule_ok((uint8_t)(p[LAB_CDR_ROW_RULE] & LAB_CDR_RULE_CODE_MASK), m, v, band0))
		return E_ARG_RULE;
	phy_lab.touched[j] = true;
	XBYTE(a) = (uint8_t)((uint8_t)(rd[0] & (uint8_t)(U8_MAX ^ m)) | v);
	rd[1] = XBYTE(a);
	return E_OK;
}

/**
 * hdmirx_phy_lab_band() - the VCO band the CDR runs on now
 *
 * Context: main loop, LAB builds.
 * Return: RXPHY_VCO_BAND_RD.BAND.
 */
uint8_t hdmirx_phy_lab_band(void) BANKED
{
	return reg_frd(RXPHY_VCO_BAND_RD_BAND);
}

/**
 * hdmirx_phy_lab_restore() - put back the registers the sweep wrote outside the band row
 *
 * Sweep safety rule (spec/video/lab_write_cdr.tsv): every touched row whose register the full PHY
 * set does not rewrite gets the mask bits of its restore byte back (the other bits stay, as the
 * write kept them: a termination level restore never touches the lane enables); the rows of the
 * band row are rewritten by the re-search the caller starts next. Clears the touched marks.
 * Context: main loop, LAB builds: disarm, arm expiry, C5 30, a lost link.
 */
void hdmirx_phy_lab_restore(void) BANKED
{
	const uint8_t CODE *p = lab_cdr_tab;
	uint16_t a;
	uint8_t m;
	uint8_t j;

	for (j = 0u; j < LAB_CDR_ENTRIES; j++) {
		if (phy_lab.touched[j] && (p[LAB_CDR_ROW_RULE] & LAB_CDR_RESTORE_SET) == 0u) {
			a = U16(p[LAB_CDR_ROW_PAGE], p[LAB_CDR_ROW_LO]);
			m = p[LAB_CDR_ROW_MASK];
			XBYTE(a) = (uint8_t)((uint8_t)(XBYTE(a) & (uint8_t)(U8_MAX ^ m)) |
					     (uint8_t)(p[LAB_CDR_ROW_RESTORE] & m));
		}
		phy_lab.touched[j] = false;
		p += LAB_CDR_ENTRY_SIZE;
	}
}
