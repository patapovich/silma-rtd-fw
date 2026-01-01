// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
#include "ip/ir/ir.h"
#include "chip_fields.h"
#include "hal/reg.h"

/**
 * ir_pin() - give the infrared pin (RL6492: 22) to the decoder; an input like its reset function
 *
 * The chip has no other pin for it: a board only says that a receiver is fitted. Rule PIN.IR
 * (never_write.tsv). Context: main, before the decoder starts.
 */
void ir_pin(void)
{
	reg_wr_byte(SYS_PINFN_IR, SYS_PINFN_IR_FN_IR);
}
