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
	P00_2B_I02_INDEX, /* H sync end */
	P00_2B_I03_INDEX, /* H background start high */
	P00_2B_I04_INDEX, /* H background start low */
	P00_2B_I09_INDEX, /* H background end high */
	P00_2B_I0A_INDEX, /* H background end low */
	P00_2B_I05_INDEX, /* H active start high */
	P00_2B_I06_INDEX, /* H active start low */
	P00_2B_I07_INDEX, /* H active end high */
	P00_2B_I08_INDEX, /* H active end low */
	P00_2B_I0D_INDEX, /* V sync end */
	P00_2B_I0E_INDEX, /* V background start high */
	P00_2B_I0F_INDEX, /* V background start low */
	P00_2B_I14_INDEX, /* V background end high */
	P00_2B_I15_INDEX, /* V background end low */
	P00_2B_I10_INDEX, /* V active start high */
	P00_2B_I11_INDEX, /* V active start low */
	P00_2B_I12_INDEX, /* V active end high */
	P00_2B_I13_INDEX, /* V active end low */
	/* after P0_28 */
	P00_2B_I25_INDEX, /* M:N frame rate */
	P00_2B_I00_INDEX, /* H total high */
	P00_2B_I01_INDEX, /* H total low */
	P00_2B_I32_INDEX, /* fixed last line high */
	P00_2B_I33_INDEX, /* fixed last line low */
	P00_2B_I0B_INDEX, /* watchdog V total high */
	P00_2B_I0C_INDEX, /* watchdog V total low */
	P00_2B_I30_INDEX, /* free-run V total high */
	P00_2B_I31_INDEX, /* free-run V total low */
};

#endif /* SILMA_IP_SCALER_DPORT_IDX_H */
