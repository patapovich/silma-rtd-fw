// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DEBUG spread spectrum sampler (C5 4E s, spec/edp/edp_phy.md "Spread spectrum", BL-178): one live
 * N.F byte of a clock generator read again and again, each read stamped with Timer2, so the bench
 * can fit the modulation frequency to the reads. One byte per sample:
 * the live N.F bytes are not latched, a longer read is torn. Reads registers
 * only, writes none. DEBUG builds link it in code bank 5 (spec/build/modules.tsv); release, LAB and
 * DP builds do not. Main context only; calls nothing.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/edp/edp.h"
#include "kernel/dbg_cmd.h"
#include "kernel/kshared.h"

STATIC_ASSERT(EDPTX_SSC_WIN_LEN == SSC_WIN_LEN, "kernel/kshared.h keeps the room");

/* read register @reg into every pair of the window: the byte, then Timer2's low byte */
#define SSC_FILL(reg)                                     \
	do {                                              \
		i = 0u;                                   \
		while (i < EDPTX_SSC_DATA_LEN) {          \
			edptx_ssc_win[i++] = reg_rd(reg); \
			edptx_ssc_win[i++] = TL2;         \
		}                                         \
	} while (0)

/**
 * edptx_ssc_sample() - sample one live N.F byte into edptx_ssc_win
 * @src: DBG_SSC_TX = the transmitter link clock (P38_D8, F code bits 11:8), DBG_SSC_DPLL = the
 * display PLL (P01_DC, F code bits 19:16)
 *
 * The register address is a constant in each loop, so a sample takes a few machine cycles and the
 * time between samples is even. Interrupts are off for one run (well under one Timer2 period: the
 * tick comes late, none is lost). A Timer2 reload inside the run shows as one odd step of the
 * stamps; the window carries the reload low byte for it. Without the display clock no register is
 * read (its power domain may be off): the status is E_ORDER. The sequence byte steps last, so a
 * host that sees it step reads a whole result.
 *
 * Context: main only (the debug service), DEBUG builds (not LAB, not DP); BANKED (code bank 5).
 */
void edptx_ssc_sample(uint8_t src) BANKED
{
	uint8_t i;

	edptx_ssc_win[EDPTX_SSC_WIN_ST] = E_ORDER;
	if (k_dclk_up) {
		__critical {
			if (src == DBG_SSC_TX)
				SSC_FILL(EDPTX_CMU_LIVE_REG);
			else
				SSC_FILL(DTG_DPLL_LIVE_NF_REG);
		}
		edptx_ssc_win[EDPTX_SSC_WIN_ST] = E_OK;
	}
	edptx_ssc_win[EDPTX_SSC_WIN_SRC] = src;
	edptx_ssc_win[EDPTX_SSC_WIN_RCAP] = RCAP2L;
	edptx_ssc_win[EDPTX_SSC_WIN_SEQ]++;
}
