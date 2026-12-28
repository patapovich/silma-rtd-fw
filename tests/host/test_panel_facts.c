// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/panel_facts: DPCD revisions and the trained link (rates of the four standard
 * codes). The panel's EDID: tests/host/test_svc_panel_id.c.
 */
#include <stdio.h>
#include <string.h>

#include "lib/panel_facts.h"
#include "tests/host/expect.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define EXPECT_EQ(a, b)                                                            \
	EXPECT((unsigned long)(a) == (unsigned long)(b), "%s = %lu, want %lu", #a, \
	       (unsigned long)(a), (unsigned long)(b))

int main(void)
{
	static const struct {
		uint8_t code;
		unsigned int x100;
	} rates[] = { { 0x06, 162 }, { 0x0A, 270 }, { 0x14, 540 }, { 0x1E, 810 } };
	struct panel_facts f;
	unsigned int i;

	/* absent: nothing read */
	memset(&f, 0, sizeof(f));
	EXPECT_EQ(panel_facts_rate_x100(&f), 0);
	EXPECT_EQ(panel_facts_edp_x10(&f), 0);

	/* DPCD: eDP revision codes 0..5 = 1.1 .. 1.4b */
	for (i = 0; i <= 5; i++) {
		panel_facts_dpcd(&f, (uint8_t)i);
		EXPECT_EQ(panel_facts_edp_x10(&f), i < 3 ? 11 + i : 14);
	}
	EXPECT_EQ(f.have, PANEL_HAVE_DPCD);

	/* trained link */
	for (i = 0; i < ARRAY_SIZE(rates); i++) {
		panel_facts_link(&f, rates[i].code, 4);
		EXPECT_EQ(panel_facts_rate_x100(&f), rates[i].x100);
	}
	EXPECT_EQ(f.lanes, 4);
	panel_facts_link(&f, 0, 0);
	EXPECT_EQ(f.have & PANEL_HAVE_LINK, 0);
	EXPECT_EQ(panel_facts_rate_x100(&f), 0);

	return expect_summary("test_panel_facts");
}
