/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Codes of an infrared remote to the key events of lib/key_event.h (spec/ir/README.md "Keys"): pure
 * logic, no register, the caller's clock. Code bank 7 with its only caller svc/svc_ir.c.
 */
#ifndef SILMA_LIB_IR_KEY_H
#define SILMA_LIB_IR_KEY_H

#include "lib/key_event.h"
#include "port/compiler.h"

/* what the decoder gave at one key sample */
#define IR_GOT_NONE   0u
#define IR_GOT_CODE   1u /* a command, not checked yet */
#define IR_GOT_REPEAT 2u /* a repeat code: the last command goes on */

/* a repeat code this long after the last one still belongs to it: one may be lost */
#define IR_HOLD_MS 250u
/* a held key steps on from this repeat code: 5 x 108 ms, near KEY_REPEAT_DELAY_MS */
#define IR_HOLD_CODES 5u

/**
 * struct ir_code - the four bytes of one code
 * @addr:   address
 * @addr_n: address inverted
 * @cmd:    command
 * @cmd_n:  command inverted
 */
struct ir_code {
	uint8_t addr;
	uint8_t addr_n;
	uint8_t cmd;
	uint8_t cmd_n;
};

/**
 * struct ir_key_def - one key of a remote
 * @cmd: command byte
 * @ev:  KEV_*, with KEV_REPEAT when a held key steps on
 */
struct ir_key_def {
	uint8_t cmd;
	uint8_t ev;
};

/**
 * struct ir_keys - the held key and the counters (they stop at 255), read by the bench
 * @code:    the last code
 * @held:    ev of the held key's row, KEV_NONE = none
 * @n:       repeat codes of this hold, up to IR_HOLD_CODES
 * @t_seen:  time of the last command or repeat code of this hold, ms
 * @good:    commands of the board's remote
 * @repeats: repeat codes
 * @foreign: good codes with another address or an unknown command
 * @bad:     codes whose inverse bytes do not fit
 */
struct ir_keys {
	struct ir_code code;
	uint8_t held;
	uint8_t n;
	uint16_t t_seen;
	uint8_t good;
	uint8_t repeats;
	uint8_t foreign;
	uint8_t bad;
};

extern struct ir_keys XDATA ir_keys;

/**
 * ir_key_step() - the key event of what the decoder gave
 * @got: IR_GOT_*; IR_GOT_CODE: the code is in ir_keys.code
 * @now: ms clock, wraps
 *
 * Return: KEV_* (with KEV_REPEAT while the key is held) or KEV_NONE.
 */
uint8_t ir_key_step(uint8_t got, uint16_t now);

/**
 * ir_key_code_ok() - do both inverse bytes of ir_keys.code fit?
 */
bool ir_key_code_ok(void);

#endif /* SILMA_LIB_IR_KEY_H */
