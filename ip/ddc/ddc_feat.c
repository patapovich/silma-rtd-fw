// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The served EDID with or without its optional features (design:audio, design:hdr): writes DDC RAM
 * 1 again, with ip/ddc/ddc.c its only writers. The source sees a new EDID only when it reads again:
 * the caller holds the hot-plug line low around this.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/ddc/ddc.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/edid_feat.h"
#include "board.h"

#define DDC1_EDID_RAM ((volatile uint8_t XDATA *)DDC_RAM1_REG)

#if defined(SILMA_FRAMEMEM) && SILMA_FRAMEMEM
#define FEAT_BLOCKS(feat)  ((uint8_t)((feat) & (uint8_t)~EDID_FEAT_NO_FAST))
#define FEAT_NO_FAST(feat) (((feat) & EDID_FEAT_NO_FAST) != 0u)
#else
#define FEAT_BLOCKS(feat)  (feat)
#define FEAT_NO_FAST(feat) 0
#endif

/**
 * ddc_edid_features() - serve the EDID with a set of optional features
 * @feat: EDID_FEAT_* bits; EDID_FEAT_NO_FAST only in an image that uses a frame memory
 *
 * EDID reads are answered with a NACK while the bytes change (never_write.tsv EDID.NACK). When
 * a block read back does not sum to 0, the NACK stays on and the EDID error bit is set, as at boot.
 *
 * Context: main.
 * Return: 1 when the EDID is served, 0 when the read-back failed or the boot copy had
 */
uint8_t ddc_edid_features(uint8_t feat) BANKED
{
	uint8_t i = 0u;
	uint8_t sum = 0u;
	uint8_t v;

	/* a boot copy that failed twice left the EDID not served (ip/ddc/ddc.c): it stays so */
	if ((reg_rd(DDC_CH1_EDID_EN_REG) & DDC_CH1_EDID_EN_DDC_EN_MASK) == 0u)
		return 0u;
	reg_wr_byte(DDC_CH1_EDID_IRQ, DDC_CH1_EDID_IRQ_FORCE_NACK_ON);
	do {
		if (i == EDID_CTA_AT)
			sum = 0u;
		if (i == EDID_CTA_SUM_AT)
			v = (uint8_t)(0u - sum);
		else
			v = edid_feat_byte(board_edid, board_edid_feat, FEAT_BLOCKS(feat), i);
		sum += v;
		DDC1_EDID_RAM[i] = v;
		i++;
	} while (i != 0u);
	if (FEAT_NO_FAST(feat)) {
		/* the bytes of the base block that change, its checksum last */
		do {
			v = board_edid_no_fast[i].at;
			DDC1_EDID_RAM[v] = board_edid_no_fast[i].v;
			i++;
		} while (v != EDID_BASE_SUM_AT);
		i = 0u;
	}
	/*
	 * the read-back in a loop of its own: right after the write SDCC compares the written value
	 * with itself, also through a volatile pointer
	 */
	sum = 0u;
	do {
		sum += DDC1_EDID_RAM[i];
		i++;
		if ((i == EDID_CTA_AT || i == 0u) && sum != 0u) {
			st_set_error(ERR_EDID);
			return 0u;
		}
	} while (i != 0u);
	reg_wr_byte(DDC_CH1_EDID_IRQ, REG_FIELDS_OFF);
	return 1u;
}
