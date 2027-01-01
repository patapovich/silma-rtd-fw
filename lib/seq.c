// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
#include "hal/delay.h"
#include "hal/reg.h"
#include "lib/seq.h"

/* operand bytes of SEQ_OP_W (the format above seq_nops) */
#define SEQ_W_OPERANDS 3u

/* plain writes by their own short path: DP builds only (the other images stay as tested) */
#if SILMA_DP
#define FAST_W 1u
#else
#define FAST_W 0u
#endif

/* operand bytes of the longer steps (lib/seq.h) */
#define SEQ_WP_OPERANDS   3u
#define SEQ_RMW_OPERANDS  4u /* RMWP too */
#define SEQ_POLL_OPERANDS 7u
#define SEQ_MS_OPERANDS   2u

/* operand bytes after each opcode, END to WAIT_MSP (lib/seq.h) */
static const uint8_t SEQ_CODE seq_nops[SEQ_OP_WAIT_MSP + 1u] = {
	0u,
	SEQ_W_OPERANDS,
	SEQ_WP_OPERANDS,
	SEQ_RMW_OPERANDS,
	SEQ_RMW_OPERANDS,
	SEQ_POLL_OPERANDS,
	1u,
	SEQ_MS_OPERANDS,
	1u,
};

/*
 * Stores the run state and returns r. Kept out of seq_run() so that the register write there is
 * that function's only store through a computed address (tools/gates/neverwrite.allow).
 */
static uint8_t seq_stop(struct seq_ctx XDATA *ctx, uint16_t pos, uint16_t val, uint8_t r)
{
	ctx->pos = pos;
	if (r == SEQ_ERR)
		ctx->err = (uint8_t)val;
	else
		ctx->wait_ms = val;
	return r;
}

/**
 * seq_run() - play a step table until it ends, waits or fails
 * @table: the generated step table (spec/chip/seq.md, "Step tables")
 * @params: the run's parameter slots (WP, RMWP, WAIT_MSP read params[slot]); may be NULL for a
 *          table without slots
 * @ctx: the run state; seq_start() before the first call, unchanged between the calls of one run
 *
 * Writes go to XDATA in table order, one byte each; RMW and RMWP are one read and one write. POLL
 * reads at once and then after every 5 us until (reg & mask) == value; it gives up after at least
 * the step's timeout in us (ceil(tmo / 5) waits of hal_delay_5us(1)). WAIT_US busy-waits at
 * least the given us (at most 50 by the table rules). WAIT_MS and WAIT_MSP never wait here: they
 * hand the wait to the service.
 *
 * Main context only: the function keeps its locals in fixed XDATA (large model, not reentrant),
 * and the gates check every table row as a write of its caller.
 *
 * Return: SEQ_DONE at END, SEQ_WAIT with ctx->wait_ms, or SEQ_ERR with ctx->err (the POLL step's
 * error code, or SEQ_E_OP for an unknown opcode).
 */
uint8_t seq_run(const uint8_t SEQ_CODE *table, const uint8_t XDATA *params,
		struct seq_ctx XDATA *ctx)
{
	const uint8_t SEQ_CODE *p;
	uint8_t o[SEQ_POLL_OPERANDS];
	uint16_t a, n;
	uint8_t op, i, v;

	p = table + ctx->pos;
	for (;;) {
		op = *p++;
		if (op == SEQ_OP_END)
			return SEQ_DONE;
		if (op > SEQ_OP_WAIT_MSP) {
			n = SEQ_E_OP;
			goto fail;
		}
		/*
		 * a plain write without the operand loop: the lane tables of a link training are
		 * played while the source waits for its reply (ip/dp_rx/dp_lane.c)
		 */
		if (FAST_W != 0u && op == SEQ_OP_W) {
			a = U16(p[0], p[1]);
			v = p[2];
			p += SEQ_W_OPERANDS;
			goto store;
		}
		/* the operands into o[] first: one code read loop instead of one per operand */
		for (i = 0u; i < seq_nops[op]; i++)
			o[i] = *p++;
		a = U16(o[0], o[1]);
		switch (op) {
		case SEQ_OP_W:
			v = o[2];
			break;
		case SEQ_OP_WP:
			v = params[o[2]];
			break;
		case SEQ_OP_RMW:
			v = (uint8_t)((uint8_t)(XBYTE(a) & (uint8_t)(U8_MAX ^ o[2])) | o[3]);
			break;
		case SEQ_OP_RMWP:
			v = (uint8_t)((uint8_t)(XBYTE(a) & (uint8_t)(U8_MAX ^ o[2])) |
				      (uint8_t)(params[o[3]] & o[2]));
			break;
		case SEQ_OP_POLL:
			n = U16(o[5], o[4]);
			while ((uint8_t)(XBYTE(a) & o[2]) != o[3]) {
				if (n == 0u) {
					n = o[6];
					goto fail;
				}
				n = (n > HAL_DELAY_STEP_US) ? (uint16_t)(n - HAL_DELAY_STEP_US) :
							      0u;
				hal_delay_us(HAL_DELAY_STEP_US);
			}
			continue;
		case SEQ_OP_WAIT_US:
			hal_delay_us_rt(o[0]);
			continue;
		case SEQ_OP_WAIT_MSP:
			o[0] = params[o[0]];
			o[1] = 0u;
			/* fall through */
		default: /* SEQ_OP_WAIT_MS */
			return seq_stop(ctx, (uint16_t)(p - table), U16(o[1], o[0]), SEQ_WAIT);
		}
store:
		XBYTE(a) = v;
	}
fail:
	return seq_stop(ctx, (uint16_t)(p - table), n, SEQ_ERR);
}
