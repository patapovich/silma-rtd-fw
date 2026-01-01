// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
#include "ip/ir/ir.h"
#include "board.h"
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/ir/ir_nec.h"

/* every flag of the decoder, cleared by writing 1 */
#define IR_FLAGS_CLEAR                                                                   \
	(IR_STATUS_RC6_LEADER_BAD_CLEAR | IR_STATUS_TOGGLE_AFTER_CLEAR |                 \
	 IR_STATUS_TOO_LONG_CLEAR | IR_STATUS_RAW_OV_CLEAR | IR_STATUS_RAW_VALID_CLEAR | \
	 IR_STATUS_REPEAT_CLEAR | IR_STATUS_DATA_VALID_CLEAR)

/* times that are not of the protocol */
#define IR_DEBOUNCE_SAMPLES 6u
#define IR_IDLE_NO_LIMIT    0xFFu
#define IR_CMD_TIME_51MS    0x50u
#define IR_GAP_H_51MS       0x0Au
#define IR_GAP_L_51MS       0u
/* 32 bits; the register takes the number minus 1 */
#define IR_NEC_LAST_BIT 31u

/**
 * ir_windows() - the pulse windows of the NEC protocol (spec/ir/README.md "Windows")
 *
 * Context: main, unit off.
 */
static void ir_windows(void)
{
	reg_fwr(IR_BURST_MIN_LEN, IR_NEC_BURST_MIN);
	reg_fwr(IR_MARK_MIN_LEN, IR_NEC_MARK_MIN);
	reg_fwr(IR_SPACE0_MIN_LEN, IR_NEC_SPACE0_MIN);
	reg_fwr(IR_SPACE1_MIN_LEN, IR_NEC_SPACE1_MIN);
	reg_fwr(IR_REPEAT_MIN_LEN, IR_NEC_REPEAT_MIN);
	reg_fwr(IR_LEADER_MIN_LEN, IR_NEC_LEADER_MIN);
	reg_fwr(IR_BURST_MAX_LEN, IR_NEC_BURST_MAX);
	reg_fwr(IR_MARK_MAX_LEN, IR_NEC_MARK_MAX);
	reg_fwr(IR_SPACE0_MAX_LEN, IR_NEC_SPACE0_MAX);
	reg_fwr(IR_SPACE1_MAX_LEN, IR_NEC_SPACE1_MAX);
	reg_fwr(IR_REPEAT_MAX_LEN, IR_NEC_REPEAT_MAX);
	reg_fwr(IR_LEADER_MAX_LEN, IR_NEC_LEADER_MAX);
}

/**
 * ir_start() - set the decoder up and switch it on (spec/ir/README.md "Steps")
 *
 * Context: main.
 */
void ir_start(void)
{
	ir_stop();
	ir_windows();
	reg_fwr(IR_DEBOUNCE_LEN, IR_DEBOUNCE_SAMPLES);
	reg_fwr(IR_IDLE_TIME_LEN, IR_IDLE_NO_LIMIT);
	reg_fwr(IR_CMD_TIME_LEN, IR_CMD_TIME_51MS);
	reg_fwr(IR_GAP_H_LEN, IR_GAP_H_51MS);
	reg_fwr(IR_GAP_L_LEN, IR_GAP_L_51MS);
	reg_wr_byte(IR_EXT_LEN, IR_EXT_LEN_EN_OFF);
	reg_wr_byte(IR_FORMAT, IR_FORMAT_LENGTH_CODED_ON | IR_FORMAT_BURST_EN_ON |
				       reg_fval(IR_FORMAT_BITS, IR_NEC_LAST_BIT));
	reg_wr_byte(IR_VARIANT, IR_VARIANT_RC6_EN_OFF);
	reg_wr_byte(IR_RC6_TRAILER, IR_RC6_TRAILER_LEN_NONE);
	reg_fwr(IR_SAMPLE_DIV_H_DIV, IR_NEC_DIV_H);
	reg_fwr(IR_SAMPLE_DIV_L_DIV, IR_NEC_DIV_L);
	reg_wr_byte(IR_STATUS, IR_FLAGS_CLEAR);
	ir_pin();
	reg_wr_byte(IR_CTRL, IR_CTRL_BIT_ORDER_LSB_FIRST | IR_CTRL_UNIT_EN_ON);
}

/**
 * ir_stop() - switch the decoder off; pin 22 stays an input
 *
 * Context: main.
 */
void ir_stop(void)
{
	reg_wr_byte(IR_CTRL, IR_CTRL_UNIT_EN_OFF);
}

/**
 * ir_flush() - reset the decoder after a code that is none; its setup stays
 *
 * the factory firmware does it at the same place.
 *
 * Context: main.
 */
void ir_flush(void)
{
	reg_wr_byte(IR_RESET, IR_RESET_SW_RESET_RESET);
}

uint8_t ir_poll(struct ir_code XDATA *code, uint8_t XDATA *flags)
{
	uint8_t st = reg_rd(IR_STATUS_REG);

	*flags = st;
	if (st == 0u)
		return IR_GOT_NONE;
	/*
	 * the flags go before the code is read: the store holds two codes, and a read that brings
	 * the second one up may raise its flag, which a clear after the read would drop
	 */
	reg_wr_byte(IR_STATUS, IR_FLAGS_CLEAR);
	if (REG_VTEST(IR_STATUS_DATA_VALID, st) != 0u) {
		/* the factory firmware's order of the bytes; which read frees the
		 * store is not known, so all eight
		 */
		code->cmd_n = reg_rd(IR_DATA0_REG);
		code->cmd = reg_rd(IR_DATA1_REG);
		code->addr_n = reg_rd(IR_DATA2_REG);
		code->addr = reg_rd(IR_DATA3_REG);
		(void)reg_rd(IR_DATA_EXT0_REG);
		(void)reg_rd(IR_DATA_EXT1_REG);
		(void)reg_rd(IR_DATA_EXT2_REG);
		(void)reg_rd(IR_DATA_EXT3_REG);
	}
	if (REG_VTEST(IR_STATUS_DATA_VALID, st) == 0u)
		return IR_GOT_NONE;
	return REG_VTEST(IR_STATUS_REPEAT, st) != 0u ? IR_GOT_REPEAT : IR_GOT_CODE;
}
