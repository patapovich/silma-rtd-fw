// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel facts of the OSD info page: EDID base block and DPCD bytes -> struct panel_facts
 * (lib/panel_facts.h). Byte offsets of the public standards.
 */
#include "lib/panel_facts.h"

/* EDID base block */
#define EDID_AT_MAKER    8u  /* big-endian, three 5-bit letters, 1 = 'A' */
#define EDID_AT_PROD     10u /* little-endian product code */
#define EDID_AT_DESC     54u /* four 18-byte descriptors; the first = the preferred timing */
#define EDID_DESC_LEN    18u
#define EDID_DESC_N      4u
#define EDID_HEAD_LEN    8u    /* 00 FF FF FF FF FF FF 00 */
#define EDID_HEAD_EDGE   0x00u /* first and last header byte */
#define EDID_HEAD_FILL   0xFFu /* the six bytes between */
#define EDID_LETTER_BITS 5u    /* bits per maker letter */
#define EDID_LETTER_M    0x1Fu
#define EDID_TAG_NAME    0xFCu /* display descriptor: display product name */
#define EDID_DESC_TAG    3u    /* display descriptor tag byte (bytes 0-1 = 0: not a timing) */
#define EDID_DESC_TEXT   5u    /* display descriptor text: 13 bytes, 0x0A ends, spaces pad */
#define EDID_TEXT_END    0x0Au
#define DTD_AT_HA_LO     2u /* detailed timing: active width low byte */
#define DTD_AT_HA_HI     4u /* bits 7:4 = active width bits 11:8 */
#define DTD_AT_VA_LO     5u
#define DTD_AT_VA_HI     7u /* bits 7:4 = active height bits 11:8 */
#define DTD_HI_SHIFT     4u

/*
 * DPCD: rate = LINK_BW_SET code x 0.27 Gb/s per lane; eDP revision codes
 * 0..5 = 1.1, 1.2, 1.3, 1.4, 1.4a, 1.4b
 */
#define LINK_X100_PER_CODE 27u
#define EDP_REV_X10_BASE   11u
#define EDP_REV_X10_TOP    14u

void panel_facts_clear(struct panel_facts XDATA *f) BANKED
{
	uint8_t XDATA *p = (uint8_t XDATA *)f;
	uint8_t i;

	for (i = 0u; i < (uint8_t)sizeof(*f); i++)
		p[i] = 0u;
}

static void edid_name(struct panel_facts XDATA *f, const uint8_t XDATA *d)
{
	uint8_t i;

	for (i = 0u; i < PANEL_NAME_LEN && d[EDID_DESC_TEXT + i] != EDID_TEXT_END; i++)
		f->name[i] = (char)d[EDID_DESC_TEXT + i];
	for (; i > 0u && d[EDID_DESC_TEXT + i - 1u] == (uint8_t)' '; i--)
		;
	f->name[i] = '\0';
}

/*
 * the maker id: three 5-bit letters, 1 = 'A', big-endian; small steps through the struct so the
 * 8051 build needs no spill bytes in internal RAM
 */
static void edid_maker(struct panel_facts XDATA *f, const uint8_t XDATA *edid)
{
	uint8_t i;

	f->prod_code = (uint16_t)((uint16_t)edid[EDID_AT_MAKER] << 8 | edid[EDID_AT_MAKER + 1u]);
	for (i = PANEL_MAKER_LEN; i > 0u; i--) {
		f->maker[i - 1u] = (char)('A' - 1 + (char)(f->prod_code & EDID_LETTER_M));
		f->prod_code >>= EDID_LETTER_BITS;
	}
	f->maker[PANEL_MAKER_LEN] = '\0';
	f->prod_code = (uint16_t)((uint16_t)edid[EDID_AT_PROD + 1u] << 8 | edid[EDID_AT_PROD]);
}

/* the preferred timing's active size (the first detailed timing descriptor) */
static void edid_dtd(struct panel_facts XDATA *f, const uint8_t XDATA *d)
{
	f->native_w = (uint8_t)(d[DTD_AT_HA_HI] >> DTD_HI_SHIFT);
	f->native_w = (uint16_t)(f->native_w << 8 | d[DTD_AT_HA_LO]);
	f->native_h = (uint8_t)(d[DTD_AT_VA_HI] >> DTD_HI_SHIFT);
	f->native_h = (uint16_t)(f->native_h << 8 | d[DTD_AT_VA_LO]);
}

uint8_t panel_facts_edid(struct panel_facts XDATA *f, const uint8_t XDATA *edid) BANKED
{
	const uint8_t XDATA *d;
	uint8_t sum = 0u;
	uint8_t i;

	for (i = 0u; i < EDID_HEAD_LEN; i++)
		if (edid[i] !=
		    (i == 0u || i == EDID_HEAD_LEN - 1u ? EDID_HEAD_EDGE : EDID_HEAD_FILL))
			return E_ARG;
	for (i = 0u; i < PANEL_EDID_LEN; i++)
		sum = (uint8_t)(sum + edid[i]);
	if (sum != 0u)
		return E_ARG;
	edid_maker(f, edid);
	f->name[0] = '\0';
	f->native_w = 0u;
	f->native_h = 0u;
	d = &edid[EDID_AT_DESC];
	for (i = 0u; i < EDID_DESC_N; i++) {
		if (d[0] != 0u || d[1] != 0u) {
			if (i == 0u)
				edid_dtd(f, d);
		} else if (d[EDID_DESC_TAG] == EDID_TAG_NAME) {
			edid_name(f, d);
		}
		d += EDID_DESC_LEN;
	}
	f->have |= PANEL_HAVE_EDID;
	return E_OK;
}

void panel_facts_dpcd(struct panel_facts XDATA *f, uint8_t dpcd_rev, uint8_t edp_rev,
		      const uint8_t XDATA *oui) BANKED
{
	f->dpcd_rev = dpcd_rev;
	f->edp_rev = edp_rev;
	f->oui[0] = oui[0];
	f->oui[1] = oui[1];
	f->oui[2] = oui[2];
	f->have |= PANEL_HAVE_DPCD;
}

void panel_facts_link(struct panel_facts XDATA *f, uint8_t code, uint8_t lanes) BANKED
{
	f->link_code = code;
	f->lanes = lanes;
	if (code != 0u && lanes != 0u)
		f->have |= PANEL_HAVE_LINK;
	else
		f->have &= (uint8_t)~PANEL_HAVE_LINK;
}

uint16_t panel_facts_rate_x100(const struct panel_facts XDATA *f) BANKED
{
	if (!(f->have & PANEL_HAVE_LINK))
		return 0u;
	return (uint16_t)f->link_code * LINK_X100_PER_CODE;
}

uint8_t panel_facts_edp_x10(const struct panel_facts XDATA *f) BANKED
{
	uint8_t v;

	if (!(f->have & PANEL_HAVE_DPCD))
		return 0u;
	v = (uint8_t)(EDP_REV_X10_BASE + f->edp_rev);
	return v > EDP_REV_X10_TOP ? EDP_REV_X10_TOP : v;
}

uint8_t panel_facts_check(const struct panel_facts XDATA *f, uint16_t prof_w,
			  uint16_t prof_h) BANKED
{
	if (!(f->have & PANEL_HAVE_EDID) || f->native_w == 0u)
		return PANEL_CHECK_UNREAD;
	return f->native_w == prof_w && f->native_h == prof_h ? PANEL_CHECK_MATCH :
								PANEL_CHECK_MISMATCH;
}
