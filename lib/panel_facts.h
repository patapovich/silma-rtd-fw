/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel facts of the OSD info page (spec/osd/info_fields.tsv panel rows, the panel
 * rows come from the panel over eDP): what the panel reports about itself, parsed from the bytes
 * the panel service reads (its EDID over I2C-over-AUX, its DPCD) and the link the service trained.
 * Pure: the service owns the reads and keeps one struct panel_facts per panel power-up; this file
 * never starts AUX traffic. Field offsets are the public standards [
 *].
 */
#ifndef SILMA_LIB_PANEL_FACTS_H
#define SILMA_LIB_PANEL_FACTS_H

#include <stdint.h>

#include "port/compiler.h"
#include "lib/records.h" /* E_* */

#define PANEL_EDID_LEN  128u /* the base block; extension blocks carry nothing the rows show */
#define PANEL_MAKER_LEN 3u   /* EDID manufacturer id: three letters */
#define PANEL_NAME_LEN  13u  /* EDID display product name descriptor text */

/* struct panel_facts.have bits: which source has been parsed */
#define PANEL_HAVE_EDID 0x01u
#define PANEL_HAVE_DPCD 0x02u
#define PANEL_HAVE_LINK 0x04u

/* panel_facts_check() results */
#define PANEL_CHECK_UNREAD \
	0u /* nothing read yet: the rows show the board profile, marked "(profile)" */
#define PANEL_CHECK_MATCH 1u /* the panel reports the board profile's native size */
#define PANEL_CHECK_MISMATCH                                                \
	2u /* the panel reports another native size: shown on the info page \
	    */

/**
 * struct panel_facts - what the panel reported, cached per panel power-up
 * @have: PANEL_HAVE_* bits
 * @maker: EDID manufacturer id, three capital letters + NUL ("LGD")
 * @prod_code: EDID product code
 * @name: EDID display product name, trailing newline and spaces removed + NUL ("" = none)
 * @native_w: EDID preferred timing active width (0 = no detailed timing)
 * @native_h: EDID preferred timing active height
 * @dpcd_rev: DPCD revision byte (0x12 = 1.2)
 * @edp_rev: eDP revision code of the DPCD eDP block (0 = 1.1 or lower ... 3 = 1.4)
 * @oui: DPCD sink IEEE OUI, three bytes
 * @link_code: trained link rate code (LINK_BW_SET: rate = code x 0.27 Gb/s per lane)
 * @lanes: trained lane count
 */
struct panel_facts {
	uint8_t have;
	char maker[PANEL_MAKER_LEN + 1u];
	uint16_t prod_code;
	char name[PANEL_NAME_LEN + 1u];
	uint16_t native_w;
	uint16_t native_h;
	uint8_t dpcd_rev;
	uint8_t edp_rev;
	uint8_t oui[3];
	uint8_t link_code;
	uint8_t lanes;
};

/**
 * panel_facts_clear() - forget every fact (panel power-down; the rows go back to the profile)
 * @f: the facts
 */
void panel_facts_clear(struct panel_facts XDATA *f) BANKED;

/**
 * panel_facts_edid() - parse an EDID base block into @f
 * @f: the facts (EDID fields and PANEL_HAVE_EDID set on success, untouched otherwise)
 * @edid: PANEL_EDID_LEN bytes as read from the panel
 *
 * Return: E_OK, E_ARG when the header or the checksum is wrong (the panel has no readable EDID)
 */
uint8_t panel_facts_edid(struct panel_facts XDATA *f, const uint8_t XDATA *edid) BANKED;

/**
 * panel_facts_dpcd() - take the DPCD facts into @f
 * @f: the facts (PANEL_HAVE_DPCD set)
 * @dpcd_rev: DPCD byte 0x000
 * @edp_rev: DPCD byte 0x700 (eDP revision code)
 * @oui: DPCD bytes 0x400-0x402 (sink IEEE OUI)
 */
void panel_facts_dpcd(struct panel_facts XDATA *f, uint8_t dpcd_rev, uint8_t edp_rev,
		      const uint8_t XDATA *oui) BANKED;

/**
 * panel_facts_link() - take the trained link into @f (published by the panel service)
 * @f: the facts (PANEL_HAVE_LINK set when @code and @lanes are both nonzero)
 * @code: LINK_BW_SET code the link trained at
 * @lanes: lane count the link trained at
 */
void panel_facts_link(struct panel_facts XDATA *f, uint8_t code, uint8_t lanes) BANKED;

/**
 * panel_facts_rate_x100() - trained rate per lane in hundredths of a Gb/s ("2.70 Gb/s" = 270)
 * @f: the facts
 *
 * Return: the rate, 0 without PANEL_HAVE_LINK
 */
uint16_t panel_facts_rate_x100(const struct panel_facts XDATA *f) BANKED;

/**
 * panel_facts_edp_x10() - eDP revision in tenths ("1.4" = 14) of the DPCD eDP revision code
 * @f: the facts
 *
 * Return: 11..14, 0 without PANEL_HAVE_DPCD (1.4a / 1.4b show as 1.4)
 */
uint8_t panel_facts_edp_x10(const struct panel_facts XDATA *f) BANKED;

/**
 * panel_facts_check() - the panel against the board profile's native size
 * @f: the facts
 * @prof_w: profile active width
 * @prof_h: profile active height
 *
 * Return: PANEL_CHECK_UNREAD without an EDID preferred timing, else PANEL_CHECK_MATCH or
 * PANEL_CHECK_MISMATCH (the safety action of a mismatch belongs to the panel service)
 */
uint8_t panel_facts_check(const struct panel_facts XDATA *f, uint16_t prof_w,
			  uint16_t prof_h) BANKED;

#endif /* SILMA_LIB_PANEL_FACTS_H */
