// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel facts of the OSD info page: DPCD bytes and the trained link -> struct panel_facts
 * (lib/panel_facts.h).
 */
#include "lib/panel_facts.h"

/*
 * DPCD: rate = LINK_BW_SET code x 0.27 Gb/s per lane; eDP revision codes
 * 0..5 = 1.1, 1.2, 1.3, 1.4, 1.4a, 1.4b
 */
#define LINK_X100_PER_CODE 27u
#define EDP_REV_X10_BASE   11u
#define EDP_REV_X10_TOP    14u

void panel_facts_dpcd(struct panel_facts XDATA *f, uint8_t edp_rev) BANKED
{
	f->edp_rev = edp_rev;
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
