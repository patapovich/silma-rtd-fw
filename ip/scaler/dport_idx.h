/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * The display format indexes that the values panel.dport go to, in the order of
 * the writes (seq/display_freerun.tsv). They are code, not data of the panel: the block of the
 * panel holds no register address (design:panel-block). For the two files that set the free run up.
 */
#ifndef SILMA_IP_SCALER_DPORT_IDX_H
#define SILMA_IP_SCALER_DPORT_IDX_H

#include "chip_fields.h"
#include "lib/panel.h"

static const uint8_t CODE dport_idx[PANEL_DPORT_LEN] = {
	/* before P0_28 */
	DTG_DH_SYNC_END_INDEX,     /* H sync end */
	DTG_DH_BG_START_HI_INDEX,  /* H background start high */
	DTG_DH_BG_START_INDEX,     /* H background start low */
	DTG_DH_BG_END_HI_INDEX,    /* H background end high */
	DTG_DH_BG_END_INDEX,       /* H background end low */
	DTG_DH_ACT_START_HI_INDEX, /* H active start high */
	DTG_DH_ACT_START_INDEX,    /* H active start low */
	DTG_DH_ACT_END_HI_INDEX,   /* H active end high */
	DTG_DH_ACT_END_INDEX,      /* H active end low */
	DTG_DV_SYNC_END_INDEX,     /* V sync end */
	DTG_DV_BG_START_HI_INDEX,  /* V background start high */
	DTG_DV_BG_START_INDEX,     /* V background start low */
	DTG_DV_BG_END_HI_INDEX,    /* V background end high */
	DTG_DV_BG_END_INDEX,       /* V background end low */
	DTG_DV_ACT_START_HI_INDEX, /* V active start high */
	DTG_DV_ACT_START_INDEX,    /* V active start low */
	DTG_DV_ACT_END_HI_INDEX,   /* V active end high */
	DTG_DV_ACT_END_INDEX,      /* V active end low */
	/* after P0_28 */
	DTG_FRAME_RATE_CTRL_INDEX,      /* M:N frame rate */
	DTG_DH_TOTAL_HI_INDEX,          /* H total high */
	DTG_DH_TOTAL_INDEX,             /* H total low */
	DTG_FIXED_LAST_LINE_HI_INDEX,   /* fixed last line high */
	DTG_FIXED_LAST_LINE_INDEX,      /* fixed last line low */
	DTG_DV_TOTAL_HI_INDEX,          /* watchdog V total high */
	DTG_DV_TOTAL_INDEX,             /* watchdog V total low */
	DTG_FREE_RUN_DV_TOTAL_HI_INDEX, /* free-run V total high */
	DTG_FREE_RUN_DV_TOTAL_INDEX,    /* free-run V total low */
};

#endif /* SILMA_IP_SCALER_DPORT_IDX_H */
