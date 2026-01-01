// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of REG_VFROM (hal/reg.h): a value cut over fields of the widths of chip_fields.h and
 * put together again gives the value back, for the 14-bit font base, the 12-bit map base and
 * position H and the 11-bit position V of the OSD block (ip/osd/osd.c).
 */
#include "hal/reg.h"
#include "chip_fields.h"
#include "tests/host/expect.h"

#define WMASK(w) ((1u << (w)) - 1u)

/* three fields lo : mid : top of widths wl, wm, wt */
static unsigned int join3(unsigned int v, unsigned int wl, unsigned int wm, unsigned int wt)
{
	unsigned int lo = (uint8_t)v & WMASK(wl);
	unsigned int mid = REG_VFROM(v, wl) & WMASK(wm);
	unsigned int top = REG_VFROM(v, wl + wm) & WMASK(wt);

	return lo | mid << wl | top << (wl + wm);
}

/* two fields lo : hi */
static unsigned int join2(unsigned int v, unsigned int wl, unsigned int wh)
{
	return ((uint8_t)v & WMASK(wl)) | (REG_VFROM(v, wl) & WMASK(wh)) << wl;
}

int main(void)
{
	static const unsigned int v14[] = { 0u, 0x129u, 0x2ABCu, 0x3FFFu };
	static const unsigned int v12[] = { 0u, 0x009u, 0x5A5u, 0xFFFu };
	static const unsigned int v11[] = { 0u, 0x057u, 0x2C3u, 0x7FFu };
	unsigned int i;

	EXPECT(OSD_BASES_FONT_BASE_LO_WIDTH + OSD_FONT_BASE_FONT_BASE_MID_WIDTH +
			       OSD_FONT_LOAD_FONT_BASE_TOP_WIDTH ==
		       14,
	       "font base is 14 bits");
	EXPECT(OSD_MAP_BASE_LO_MAP_BASE_LO_WIDTH + OSD_BASES_MAP_BASE_HI_WIDTH == 12,
	       "map base is 12 bits");
	EXPECT(OSD_POS_EN_HPOS_LO_WIDTH + OSD_POS_H_HPOS_MID_WIDTH + OSD_POS_STEP_HPOS_TOP_WIDTH ==
		       12,
	       "position H is 12 bits");
	EXPECT(OSD_POS_EN_VPOS_LO_WIDTH + OSD_POS_V_VPOS_HI_WIDTH == 11, "position V is 11 bits");
	for (i = 0u; i < 4u; i++) {
		EXPECT(join3(v14[i], OSD_BASES_FONT_BASE_LO_WIDTH,
			     OSD_FONT_BASE_FONT_BASE_MID_WIDTH,
			     OSD_FONT_LOAD_FONT_BASE_TOP_WIDTH) == v14[i],
		       "font base 0x%X", v14[i]);
		EXPECT(join2(v12[i], OSD_MAP_BASE_LO_MAP_BASE_LO_WIDTH,
			     OSD_BASES_MAP_BASE_HI_WIDTH) == v12[i],
		       "map base 0x%X", v12[i]);
		EXPECT(join3(v12[i], OSD_POS_EN_HPOS_LO_WIDTH, OSD_POS_H_HPOS_MID_WIDTH,
			     OSD_POS_STEP_HPOS_TOP_WIDTH) == v12[i],
		       "position H 0x%X", v12[i]);
		EXPECT(join2(v11[i], OSD_POS_EN_VPOS_LO_WIDTH, OSD_POS_V_VPOS_HI_WIDTH) == v11[i],
		       "position V 0x%X", v11[i]);
	}
	/* the bits above the lowest field, as the upper field write gets them */
	EXPECT(REG_VFROM(0x2ABCu, 12u) == 0x02u, "top of 0x2ABC");
	EXPECT(REG_VFROM(0x2ABCu, 4u) == 0xABu, "mid of 0x2ABC (byte, the field write masks)");
	return expect_summary("test_reg_split");
}
