// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The step tables of the frame memory (seq/tables_mem.tsv). The tables and lib/seq.c are in HICODE,
 * which code of a bank cannot reach by a plain call (docs/banking.md), so this one entry is BANKED
 * and in HICODE with them.
 */
#include "chip/chip.h"
#include "ip/mem/frame_mem.h"
#include "lib/seq.h"
#include "seq_tables_mem.h"

static struct seq_ctx XDATA mem_seq_ctx;

uint8_t frame_mem_seq(uint8_t n, uint8_t first) BANKED
{
	uint8_t r;

	if (first)
		seq_start(&mem_seq_ctx);
	switch (n) {
	case FRAME_MEM_SEQ_CLOCK:
		r = seq_run(seq_mem_clock, (const uint8_t XDATA *)0, &mem_seq_ctx);
		break;
	case FRAME_MEM_SEQ_CTRL:
		r = seq_run(seq_mem_ctrl, (const uint8_t XDATA *)0, &mem_seq_ctx);
		break;
	case FRAME_MEM_SEQ_RESET:
		r = seq_run(seq_mem_reset, (const uint8_t XDATA *)0, &mem_seq_ctx);
		break;
	default: /* FRAME_MEM_SEQ_OFF */
		r = seq_run(seq_mem_off, (const uint8_t XDATA *)0, &mem_seq_ctx);
		break;
	}
	/* no table has a step that can fail, and no wait is longer than a byte holds */
	return r == SEQ_WAIT ? (uint8_t)mem_seq_ctx.wait_ms : 0u;
}
