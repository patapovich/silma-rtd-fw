// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
#include "svc/svc_ir.h"
#include "ip/ir/ir.h"
#include "ir_cfg.h"
#include "kernel/dbg_cmd.h"
#include "kernel/k.h"
#include "lib/ir_key.h"
#include "svc/svc.h"

/* L12: the one state of the service; the bench reads it by symbol (DEBUG images) */
struct ir_svc XDATA ir_svc;

/**
 * ir_look() - what the remote gave since the last key sample: a fed code first
 *
 * Context: main.
 * Return: IR_GOT_*
 */
static uint8_t ir_look(void)
{
	uint8_t got = ir_svc.fed;

	ir_svc.fed = IR_GOT_NONE;
	if (got != IR_GOT_NONE || ir_svc.on == 0u)
		return got;
	ir_svc.polls++;
	got = ir_poll(&ir_keys.code, &ir_svc.seen);
	ir_svc.flags |= ir_svc.seen;
	if (got == IR_GOT_NONE && ir_svc.seen != 0u && ir_svc.noise != U16_MAX)
		ir_svc.noise++;
	if (got == IR_GOT_CODE && !ir_key_code_ok())
		ir_flush();
	return got;
}

uint8_t svc_ir_tick(void) BANKED
{
	uint8_t ev = ir_key_step(ir_look(), k_now16());

	if (ev == KEV_NONE)
		return KEV_NONE;
	if (!svc_panel_bl_lit()) {
		/* the press wakes the panel; its repeat codes give nothing after the light */
		ir_keys.held = KEV_NONE;
		k_post(SVC_HDMI, EV_KEY);
		return KEV_NONE;
	}
	ir_svc.last_ev = ev;
	return ev;
}

void svc_ir_dbg(uint8_t op, uint8_t v) BANKED
{
	if (op == DBG_IR_POWER) {
		if (v > DBG_IR_ON)
			return;
		ir_svc.on = v;
		ir_svc.flags = 0u;
		ir_svc.noise = 0u;
		if (v == DBG_IR_ON)
			ir_start();
		else
			ir_stop();
		return;
	}
	ir_svc.fed = op == DBG_IR_REPEAT ? IR_GOT_REPEAT : IR_GOT_CODE;
	if (op == DBG_IR_REPEAT)
		return;
	ir_keys.code.addr = op == DBG_IR_FOREIGN ? (uint8_t)~BOARD_IR_ADDRESS : BOARD_IR_ADDRESS;
	ir_keys.code.addr_n = (uint8_t)~ir_keys.code.addr;
	ir_keys.code.cmd = v;
	ir_keys.code.cmd_n = op == DBG_IR_BAD ? v : (uint8_t)~v;
}
