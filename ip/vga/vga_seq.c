// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The step tables of the analog input (spec/seq/tables_vga.tsv), played for the blocks of ip/vga.
 * The tables and lib/seq.c are in HICODE, which code of a bank cannot reach by a plain call
 * (docs/banking.md), so this one entry is BANKED and in HICODE with them. None of the tables waits.
 */
#include "chip/chip.h"
#include "seq_tables_vga.h"
#include "ip/vga/vga.h"
#include "lib/seq.h"

static struct seq_ctx XDATA vga_seq_ctx;

void vga_seq(uint8_t n) BANKED
{
	switch (n) {
	case VGA_SEQ_SYNC_ON:
		(void)seq_play(seq_vga_sync_on, &vga_seq_ctx);
		break;
	case VGA_SEQ_SYNC_OFF:
		(void)seq_play(seq_vga_sync_off, &vga_seq_ctx);
		break;
	case VGA_SEQ_ADC_CLOCK:
		(void)seq_play(seq_vga_adc_clock, &vga_seq_ctx);
		break;
	case VGA_SEQ_ADC_SET:
		(void)seq_play(seq_vga_adc_set, &vga_seq_ctx);
		break;
	case VGA_SEQ_PLL_BASE:
		(void)seq_play(seq_vga_pll_base, &vga_seq_ctx);
		break;
	case VGA_SEQ_PLL_GO:
		(void)seq_play(seq_vga_pll_go, &vga_seq_ctx);
		break;
	case VGA_SEQ_PLL_OFF:
		(void)seq_play(seq_vga_pll_off, &vga_seq_ctx);
		break;
	default: /* VGA_SEQ_CAP_ON */
		(void)seq_play(seq_vga_cap_on, &vga_seq_ctx);
		break;
	}
}
