/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * AUX channel, internal to ip/edp/aux.c and the LAB probe ip/edp/aux_lab.c: the transaction state
 * (M1a module globals, rule 7.3.4), the engine steps and register idioms the probe reuses. Main
 * context only.
 */
#ifndef SILMA_IP_EDP_AUX_INT_H
#define SILMA_IP_EDP_AUX_INT_H

#include "port/compiler.h"
#include "chip_fields.h"
#include "hal/reg.h"

/* register idioms (upper case: each is a register write) */
/*
 * end of a transaction and of the probe: every AUX event flag but the unused ALPM fail cleared
 * (W1C)
 */
#define AUX_EVENTS_CLEAR()                                                        \
	reg_wr(EDPTX_AUX_EVENT_REG,                                               \
	       EDPTX_AUX_EVENT_DONE_CLEAR | EDPTX_AUX_EVENT_RX_ERR_CLEAR |        \
		       EDPTX_AUX_EVENT_SHORT_CLEAR | EDPTX_AUX_EVENT_NACK_CLEAR | \
		       EDPTX_AUX_EVENT_RETRY_LIMIT_CLEAR | EDPTX_AUX_EVENT_TIMEOUT_CLEAR)
/* hardware retry off (whole byte) */
#define AUX_RETRY_OFF()                                                                     \
	reg_wr(EDPTX_AUX_RETRY_REG, EDPTX_AUX_RETRY_EN_OFF | EDPTX_AUX_RETRY_ON_DEFER_OFF | \
					    EDPTX_AUX_RETRY_ON_TIMEOUT_OFF |                \
					    EDPTX_AUX_RETRY_ON_NACK_OFF |                   \
					    EDPTX_AUX_RETRY_ON_RXERR_OFF)
/* native reply DEFER (spec/edp/aux.md step 6) */
#define REPLY_IS_DEFER(reply) \
	(((reply) & EDPTX_AUX_REPLY_NATIVE_MASK) == EDPTX_AUX_REPLY_NATIVE_DEFER)
/* EDPTX_AUX_LEN holds the length - 1 (spec/edp/aux.md, request length) */
#define AUX_LEN_CODE(n) ((uint8_t)((n) - 1u))
#define AUX_FIFO_RESET() \
	reg_upd(EDPTX_AUX_FIFO_REG, EDPTX_AUX_FIFO_RST_MASK, EDPTX_AUX_FIFO_RST_RESET)

extern uint8_t XDATA aux_active;      /* 1: a transaction is started and has no result yet */
extern uint8_t XDATA aux_got;         /* bytes of a read received so far */
extern uint8_t XDATA aux_issue_due;   /* 1: the next dp_aux_poll call starts an attempt */
extern uint16_t XDATA aux_attempt_t0; /* k_now16() at the start of the attempt */

uint8_t aux_engine_abort(void);
uint8_t aux_issue(void);

/**
 * aux_lab_noretry() - hook of aux_issue() after the set-up (LAB probe C5 21 k bit 7)
 *
 * LAB builds (ip/edp/aux_lab.c) turn the hardware retry off again for a k bit 7 probe: one
 * request, one timeout. Release keeps the hardware retry on (typed no-op, no code).
 * Context: main.
 */
#if defined(SILMA_LAB) && SILMA_LAB
void aux_lab_noretry(void) BANKED;
#else
/*
 * C99 inline definition: SDCC 4.6.5 emits no body and no call (release links with no external
 * definition, space/tree11); static inline emits a 1-byte ret in aux.c (+1 B, space/tree13)
 */
inline void aux_lab_noretry(void)
{
}
#endif

#endif /* SILMA_IP_EDP_AUX_INT_H */
