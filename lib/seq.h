/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * Step-table sequencer: plays a generated step table (chip/<chip>/seq_tables.c, from its seq/ by
 * tools/gen_seq.py; format in spec/chip/seq.md, "Step tables") from the main context. Chip
 * independent: the tables carry every address and value.
 *
 * A table is a byte stream: one opcode, then its operands, END last. A service starts a run with
 * seq_start() and calls seq_run() until it returns SEQ_DONE or SEQ_ERR; SEQ_WAIT asks the service
 * to arm its own kernel timer for ctx->wait_ms and to call seq_run() again (same table, params and
 * ctx) when it expires. The sequencer keeps no state of its own besides ctx.
 *
 * Main context only (threads.py: no interrupt handler may reach seq_run). The never-write and
 * access gates check every table row as a write of the function that passes the table to
 * seq_run (tools/gates/seqsites.py).
 */
#ifndef SILMA_LIB_SEQ_H
#define SILMA_LIB_SEQ_H

#include "port/compiler.h"
#include "hal/reg.h"

/* tables live in code memory */
#define SEQ_CODE CODE

/*
 * opcodes of the step stream; tools/gen_seq.py uses the same numbers (checked in
 * seq_tables.c)
 */
#define SEQ_OP_END      0u /* end of the table */
#define SEQ_OP_W        1u /* addr_hi addr_lo value: write the byte */
#define SEQ_OP_WP       2u /* addr_hi addr_lo slot: write params[slot] */
#define SEQ_OP_RMW      3u /* addr_hi addr_lo mask value: (reg & ~mask) | value */
#define SEQ_OP_RMWP     4u /* addr_hi addr_lo mask slot: (reg & ~mask) | (params[slot] & mask) */
#define SEQ_OP_POLL     5u /* addr_hi addr_lo mask value tmo_lo tmo_hi err: poll, tmo in us */
#define SEQ_OP_WAIT_US  6u /* us: busy wait, at most 50 us */
#define SEQ_OP_WAIT_MS  7u /* ms_lo ms_hi: return SEQ_WAIT(ms) to the calling service */
#define SEQ_OP_WAIT_MSP 8u /* slot: return SEQ_WAIT(params[slot]) to the calling service */

/*
 * Step macros of the generated tables (tools/gen_seq.py): one step per macro, expanding to exactly
 * the bytes of its opcode above. R is a register name of fields.h (the address comes from R_REG, so
 * an unknown register does not compile), F a field name, n a named value <FIELD>_<NAME> of fields.h
 * (already in its place in the byte), v a field value. A written field must be writable (F_WR_OK),
 * a value must fit its field and an RMW or POLL value must lie inside its mask (compile-time checks
 * of hal/reg.h); POLL and WAIT steps keep their time in real units (us, ms).
 */
#define SEQ_ADDR_HI(R)    ((uint8_t)(R##_REG >> 8))
#define SEQ_ADDR_LO(R)    ((uint8_t)(R##_REG & U8_MAX))
#define SEQ_IN_MASK(m, v) ((uint8_t)((uint8_t)(v) + (uint8_t)REG_CONST_CHECK(((v) & ~(m)) != 0u)))
/* a written field value: field writable, value inside the field */
#define SEQ_FV(F, v) ((uint8_t)(reg_fval(F, v) + (uint8_t)REG_CONST_CHECK(!F##_WR_OK)))
/* a written named value: field writable, the name inside the field */
#define SEQ_FN(F, n) ((uint8_t)(SEQ_FN_RD(F, n) + (uint8_t)REG_CONST_CHECK(!F##_WR_OK)))
/* a named value compared by a POLL step (no write): the name inside the field */
#define SEQ_FN_RD(F, n) \
	((uint8_t)((uint8_t)(n) + (uint8_t)REG_CONST_CHECK(((n) & (uint8_t)~F##_MASK) != 0u)))

#define SEQ_END          SEQ_OP_END
#define SEQ_W(R, v)      SEQ_OP_W, SEQ_ADDR_HI(R), SEQ_ADDR_LO(R), (uint8_t)(v)
#define SEQ_WP(R, slot)  SEQ_OP_WP, SEQ_ADDR_HI(R), SEQ_ADDR_LO(R), (uint8_t)(slot)
#define SEQ_RMW(R, m, v) SEQ_OP_RMW, SEQ_ADDR_HI(R), SEQ_ADDR_LO(R), (uint8_t)(m), SEQ_IN_MASK(m, v)
#define SEQ_RMWP(R, m, slot) \
	SEQ_OP_RMWP, SEQ_ADDR_HI(R), SEQ_ADDR_LO(R), (uint8_t)(m), (uint8_t)(slot)
#define SEQ_POLL(R, m, v, us, err)                                                    \
	SEQ_OP_POLL, SEQ_ADDR_HI(R), SEQ_ADDR_LO(R), (uint8_t)(m), SEQ_IN_MASK(m, v), \
		(uint8_t)((us) & U8_MAX), (uint8_t)((uint16_t)(us) >> 8), (uint8_t)(err)
#define SEQ_WAIT_US(us)    SEQ_OP_WAIT_US, (uint8_t)(us)
#define SEQ_WAIT_MS(ms)    SEQ_OP_WAIT_MS, (uint8_t)((ms) & U8_MAX), (uint8_t)((uint16_t)(ms) >> 8)
#define SEQ_WAIT_MSP(slot) SEQ_OP_WAIT_MSP, (uint8_t)(slot)

/* results of seq_run */
#define SEQ_DONE 0u /* END reached */
#define SEQ_WAIT 1u /* arm a timer for ctx->wait_ms, then call seq_run() again */
#define SEQ_ERR  2u /* a POLL timed out or an unknown opcode (ctx->err); the run stops */

/* ctx->err of an unknown opcode (no sequence gives a table step this code) */
#define SEQ_E_OP 0xFFu

/**
 * struct seq_ctx - state of one table run between seq_run() calls
 * @pos: offset of the next step in the table (0 = start; seq_start())
 * @wait_ms: after SEQ_WAIT: the wait in ms the service arms before the next call
 * @err: after SEQ_ERR: the error code of the step that failed
 */
struct seq_ctx {
	uint16_t pos;
	uint16_t wait_ms;
	uint8_t err;
};

/* start a run from the first step */
#define seq_start(ctx) ((void)((ctx)->pos = 0u))

/*
 * start a run without parameters and play it: for a table without WAIT steps this one call runs it
 * to the end (SEQ_DONE) or to a POLL timeout (SEQ_ERR); it expands to seq_run(), whose first
 * argument the gates read to give the table's rows to the calling function
 * (tools/gates/seqsites.py)
 */
#define seq_play(table, ctx) (seq_start(ctx), seq_run((table), (const uint8_t XDATA *)0, (ctx)))

uint8_t seq_run(const uint8_t SEQ_CODE *table, const uint8_t XDATA *params,
		struct seq_ctx XDATA *ctx);

#endif /* SILMA_LIB_SEQ_H */
