/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel facts of the OSD info page (spec/osd/info_fields.tsv panel rows, the panel
 * rows come from the panel over eDP): the eDP revision the panel reports, the link the service
 * trained, and whether it is the panel of this image (svc/svc_panel_id.c reads and judges the
 * panel's EDID). Pure: the service owns the reads and keeps one struct panel_facts per panel
 * power-up; this file never starts AUX traffic.
 */
#ifndef SILMA_LIB_PANEL_FACTS_H
#define SILMA_LIB_PANEL_FACTS_H

#include <stdint.h>

#include "port/compiler.h"

/* struct panel_facts.have bits: which source has been parsed */
#define PANEL_HAVE_DPCD 0x02u
#define PANEL_HAVE_LINK 0x04u

/* struct panel_facts.check: the panel against the panel file (spec/edp/panel_id.md) */
#define PANEL_CHECK_UNREAD   0u /* not read yet, or the panel gave nothing to compare */
#define PANEL_CHECK_MATCH    1u /* the panel the image was made for */
#define PANEL_CHECK_MISMATCH 2u /* another panel */

/**
 * struct panel_facts - what the panel reported, cached per panel power-up
 * @have: PANEL_HAVE_* bits
 * @check: PANEL_CHECK_*
 * @edp_rev: eDP revision code of the DPCD eDP block (0 = 1.1 or lower ... 3 = 1.4)
 * @link_code: trained link rate code (LINK_BW_SET: rate = code x 0.27 Gb/s per lane)
 * @lanes: trained lane count
 */
struct panel_facts {
	uint8_t have;
	uint8_t check;
	uint8_t edp_rev;
	uint8_t link_code;
	uint8_t lanes;
};

/**
 * panel_facts_dpcd() - take the DPCD facts into @f
 * @f: the facts (PANEL_HAVE_DPCD set)
 * @edp_rev: DPCD byte 0x700 (eDP revision code)
 */
void panel_facts_dpcd(struct panel_facts XDATA *f, uint8_t edp_rev) BANKED;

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

#endif /* SILMA_LIB_PANEL_FACTS_H */
