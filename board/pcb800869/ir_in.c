// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
#include "board.h"
#include "chip_fields.h"
#include "hal/reg.h"

/**
 * board_ir_pin() - give pin 22 to the infrared decoder; an input like its reset function
 *
 * Rule PIN.IR (spec/never_write.tsv). Context: main, before the decoder starts.
 */
void board_ir_pin(void)
{
	reg_wr_byte(SYS_PINFN_IR, SYS_PINFN_IR_FN_IR);
}
