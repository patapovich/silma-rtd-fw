// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * DEBUG core test (spec/core_test.md test 7, BL-145): the counting handlers of Timer0 (vector 0x0B)
 * and INT3 (vector 0x4B, kernel/vec_core_test.s). Each logs its entry code in core_test_ilog in
 * entry order and clears its own flag: TF0 after reading it (whether the core cleared it on the
 * vectoring), EXIF.5 always (software only clears it; without the clear INT3 would enter again
 * after every RETI). A flood guard clears EIE.EX3 after CORE_TEST_PR_FLOOD INT3 entries, as INT3
 * also has a hardware source (spec/irq.tsv). Test 7 enables both sources only inside its window;
 * no other code enables them. Common area (handlers), no calls, no runtime helpers; the scaler
 * indirect address (MCU_SCA_IND_ADDR) saved and restored as in every handler.
 */
#include "chip_sfr.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "kernel/kshared.h"
#include "ip/core/core_test.h"
#include "ip/core/core_test_blk.h"

volatile uint8_t XDATA core_test_ilog[CORE_TEST_PR_ILOG_LEN];

/* one entry: its code in the next log byte, the count + 1 (both stop at their end) */
#define CT_ILOG_PUT(code)                                                    \
	do {                                                                 \
		uint8_t n_ = core_test_ilog[CORE_TEST_PR_N];                 \
		if (n_ < CORE_TEST_PR_LOG_MAX)                               \
			core_test_ilog[CORE_TEST_PR_LOG + n_] = (code);      \
		if (n_ != U8_MAX)                                            \
			core_test_ilog[CORE_TEST_PR_N] = (uint8_t)(n_ + 1u); \
	} while (0)

void isr_ct_timer0(void) __interrupt(VEC_TIMER0)
{
	uint8_t fff4 = reg_rd(MCU_SCA_IND_ADDR_REG);

	core_test_ilog[CORE_TEST_PR_TF0_IN] = (uint8_t)REG_VTEST(SFR_TCON_TF0, TCON);
	TCON &= SFR_TCON_TF0_KEEP;
	CT_ILOG_PUT(CORE_TEST_PR_SRC_T0);
	reg_wr(MCU_SCA_IND_ADDR_REG, fff4);
}

void isr_ct_int3(void) __interrupt(VEC_INT3)
{
	uint8_t fff4 = reg_rd(MCU_SCA_IND_ADDR_REG);
	uint8_t k;

	core_test_ilog[CORE_TEST_PR_EXIF_IN] = EXIF;
	EXIF &= (uint8_t)(U8_MAX ^ SFR_EXIF_IE3_MASK);
	CT_ILOG_PUT(CORE_TEST_PR_SRC_INT3);
	k = core_test_ilog[CORE_TEST_PR_INT3_N];
	if (k != U8_MAX)
		k++;
	core_test_ilog[CORE_TEST_PR_INT3_N] = k;
	if (k >= CORE_TEST_PR_FLOOD) {
		EIE &= (uint8_t)(U8_MAX ^ SFR_EIE_EX3_MASK);
		core_test_ilog[CORE_TEST_PR_GUARD] = 1u;
	}
	reg_wr(MCU_SCA_IND_ADDR_REG, fff4);
}
