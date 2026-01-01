// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
#include "lib/ir_key.h"
#include "ir_cfg.h"

/* L12: the one state of the module; the bench reads it by symbol (DEBUG images) */
struct ir_keys XDATA ir_keys;

/**
 * count() - one more, stops at U8_MAX
 * @n: counter
 *
 * Context: main.
 */
static void count(uint8_t XDATA *n)
{
	if (*n != U8_MAX)
		(*n)++;
}

bool ir_key_code_ok(void)
{
	return (uint8_t)(ir_keys.code.addr ^ ir_keys.code.addr_n) == U8_MAX &&
	       (uint8_t)(ir_keys.code.cmd ^ ir_keys.code.cmd_n) == U8_MAX;
}

/**
 * command() - check the code and look its key up; it starts a new hold
 *
 * Context: main.
 */
static void command(void)
{
	uint8_t i;

	ir_keys.held = KEV_NONE;
	ir_keys.n = 0u;
	if (!ir_key_code_ok()) {
		count(&ir_keys.bad);
		return;
	}
	if (ir_keys.code.addr == BOARD_IR_ADDRESS) {
		for (i = 0u; i < board_ir_key_count; i++) {
			if (board_ir_keys[i].cmd == ir_keys.code.cmd) {
				ir_keys.held = board_ir_keys[i].ev;
				count(&ir_keys.good);
				return;
			}
		}
	}
	count(&ir_keys.foreign);
}

uint8_t ir_key_step(uint8_t got, uint16_t now)
{
	uint16_t gap = (uint16_t)(now - ir_keys.t_seen);

	if (got == IR_GOT_NONE)
		return KEV_NONE;
	ir_keys.t_seen = now;
	if (got == IR_GOT_CODE) {
		command();
		return (uint8_t)(ir_keys.held & KEV_EVENT_MASK);
	}
	count(&ir_keys.repeats);
	if (gap > IR_HOLD_MS)
		ir_keys.held = KEV_NONE;
	if ((ir_keys.held & KEV_REPEAT) == 0u)
		return KEV_NONE;
	if (ir_keys.n < IR_HOLD_CODES)
		ir_keys.n++;
	return ir_keys.n < IR_HOLD_CODES ? KEV_NONE : ir_keys.held;
}
