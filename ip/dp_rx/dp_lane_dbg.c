// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DEBUG DP builds: the symbol error counter of the DP input's lanes (spec/dp/README.md "Lane
 * errors"). Apart from ip/dp_rx/dp_lane.c so that it links in a code bank (spec/build/modules.tsv).
 */
#include "ip/dp_rx/dp_lane.h"
#include "chip_fields.h"
#include "hal/reg.h"

#define LANE_M 3u /* belief, OF-M4-09: the physical lane of logical lane 0 in DPRX_LANE_MUX */

uint16_t dp_lane_errors(void) BANKED
{
	uint16_t n = U16(reg_rd(DPRX_ERR_COUNT_HI_REG), reg_rd(DPRX_ERR_COUNT_LO_REG));

	/* cleared, then on again for the physical lane of logical lane 0 */
	reg_fwr_name(DPRX_ERR_CTRL_METHOD, DPRX_ERR_CTRL_METHOD_CLEAR);
	reg_fwr_rt(DPRX_ERR_CTRL_LANE_SEL, (uint8_t)(reg_rd(DPRX_LANE_MUX_REG) & LANE_M));
	reg_fwr_name(DPRX_ERR_CTRL_METHOD, DPRX_ERR_CTRL_METHOD_SYMBOL);
	return n;
}
