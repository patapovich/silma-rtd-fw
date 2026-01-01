// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of lib/panel_facts: a made-up EDID base block (present: maker, product code, name,
 * preferred timing; bad header; bad checksum; no name descriptor), DPCD revisions and the trained
 * link (rates of the four standard codes), and the profile check (unread, match, mismatch).
 * The EDID bytes are built here from the standard's field layout, not copied
 * from a panel.
 */
#include <stdio.h>
#include <string.h>

#include "lib/panel_facts.h"
#include "tests/host/expect.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define EXPECT_EQ(a, b)                                                            \
	EXPECT((unsigned long)(a) == (unsigned long)(b), "%s = %lu, want %lu", #a, \
	       (unsigned long)(a), (unsigned long)(b))

/* made-up panel: maker "SLM", product 0x1234, name "SILMA TEST", 2048 x 1536 preferred */
static void fake_edid(uint8_t *e, int with_name)
{
	static const uint8_t head[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
	const char *name = "SILMA TEST";
	uint8_t sum = 0;
	unsigned int i;
	uint16_t m = (uint16_t)(('S' - 'A' + 1) << 10 | ('L' - 'A' + 1) << 5 | ('M' - 'A' + 1));

	memset(e, 0, PANEL_EDID_LEN);
	memcpy(e, head, sizeof(head));
	e[8] = (uint8_t)(m >> 8);
	e[9] = (uint8_t)m;
	e[10] = 0x34;
	e[11] = 0x12;
	/* first descriptor: a detailed timing, 2048 x 1536 active */
	e[54] = 0x10;
	e[55] = 0x27;
	e[56] = 2048 & 0xFF;
	e[58] = (uint8_t)((2048 >> 8) << 4);
	e[59] = 1536 & 0xFF;
	e[61] = (uint8_t)((1536 >> 8) << 4);
	if (with_name) {
		/* second descriptor: display product name, 0x0A end, space padding */
		e[72 + 3] = 0xFC;
		memset(&e[72 + 5], ' ', 13);
		memcpy(&e[72 + 5], name, strlen(name));
		e[72 + 5 + strlen(name)] = 0x0A;
	}
	for (i = 0; i < PANEL_EDID_LEN - 1u; i++)
		sum = (uint8_t)(sum + e[i]);
	e[PANEL_EDID_LEN - 1u] = (uint8_t)(0u - sum);
}

int main(void)
{
	static const uint8_t oui[3] = { 0x00, 0x22, 0xB9 };
	static const struct {
		uint8_t code;
		unsigned int x100;
	} rates[] = { { 0x06, 162 }, { 0x0A, 270 }, { 0x14, 540 }, { 0x1E, 810 } };
	struct panel_facts f;
	uint8_t e[PANEL_EDID_LEN];
	unsigned int i;

	/* absent: nothing read, the rows show the profile */
	panel_facts_clear(&f);
	EXPECT_EQ(f.have, 0);
	EXPECT_EQ(panel_facts_check(&f, 2048, 1536), PANEL_CHECK_UNREAD);
	EXPECT_EQ(panel_facts_rate_x100(&f), 0);
	EXPECT_EQ(panel_facts_edp_x10(&f), 0);

	/* present */
	fake_edid(e, 1);
	EXPECT_EQ(panel_facts_edid(&f, e), E_OK);
	EXPECT_EQ(f.have, PANEL_HAVE_EDID);
	EXPECT(strcmp(f.maker, "SLM") == 0, "maker %s", f.maker);
	EXPECT_EQ(f.prod_code, 0x1234);
	EXPECT(strcmp(f.name, "SILMA TEST") == 0, "name '%s'", f.name);
	EXPECT_EQ(f.native_w, 2048);
	EXPECT_EQ(f.native_h, 1536);
	EXPECT_EQ(panel_facts_check(&f, 2048, 1536), PANEL_CHECK_MATCH);
	/* mismatch: the board profile says another panel */
	EXPECT_EQ(panel_facts_check(&f, 1920, 1080), PANEL_CHECK_MISMATCH);
	EXPECT_EQ(panel_facts_check(&f, 2048, 1080), PANEL_CHECK_MISMATCH);

	/* no name descriptor */
	panel_facts_clear(&f);
	fake_edid(e, 0);
	EXPECT_EQ(panel_facts_edid(&f, e), E_OK);
	EXPECT_EQ(f.name[0], '\0');

	/* bad checksum, bad header: no EDID, the facts stay as they were */
	panel_facts_clear(&f);
	fake_edid(e, 1);
	e[100] ^= 0x01;
	EXPECT_EQ(panel_facts_edid(&f, e), E_ARG);
	fake_edid(e, 1);
	e[0] = 0x01;
	EXPECT_EQ(panel_facts_edid(&f, e), E_ARG);
	EXPECT_EQ(f.have, 0);
	EXPECT_EQ(panel_facts_check(&f, 2048, 1536), PANEL_CHECK_UNREAD);

	/* DPCD: eDP revision codes 0..5 = 1.1 .. 1.4b */
	for (i = 0; i <= 5; i++) {
		panel_facts_dpcd(&f, 0x12, (uint8_t)i, oui);
		EXPECT_EQ(panel_facts_edp_x10(&f), i < 3 ? 11 + i : 14);
	}
	EXPECT_EQ(f.have, PANEL_HAVE_DPCD);
	EXPECT_EQ(f.oui[2], 0xB9);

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
