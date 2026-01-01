// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel facts reader of the panel service (USER Amendment 14, BOARD_SPEC 13.5.1 panel
 * identification, BL-098): one struct panel_facts per panel power-up for the info page "Panel &
 * system". This stage starts no AUX traffic: the EDID and DPCD facts stay "not read yet" (their
 * have bits clear, the page shows the board profile) until BL-098 adds the reads to the panel
 * step machine and fills them through lib/panel_facts. The trained link comes from the panel
 * service's own state. Code bank 2 (BANK2_SRCS), main context. No host test runs this reader
 * yet: its one decision reads the panel service's state (pnl_video_running, panel.link_rate /
 * lanes), which the host build does not link; the host tests use fake_panel_facts and
 * test_panel_facts covers lib/panel_facts. A host case comes with BL-098 and its reads.
 */
#include "lib/panel_facts.h"
#include "panel/panel.h"
#include "svc/svc.h"
#include "svc/svc_panel_int.h"

/* L12: the one state of the reader (crt0 clears it: nothing read) */
static struct panel_facts XDATA pf_state;

const struct panel_facts XDATA *svc_panel_facts(void) BANKED
{
	/*
	 * the training set-up writes the profile's rate code and lane count and has no lower-rate
	 * retry (svc_panel_lt.c): while the video runs they are the trained link
	 */
	if (pnl_video_running())
		panel_facts_link(&pf_state, panel.link_rate, panel.lanes);
	else
		pf_state.have &= (uint8_t)~PANEL_HAVE_LINK;
	return &pf_state;
}
