/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * What the bit engine of the CEC line (hal/cec_isr.h, in the Timer2 handler) and its main side
 * (ip/cec/cec_soft.c) share. Everything here is written by the handler alone but the bytes of
 * "main -> handler".
 */
#ifndef SILMA_HAL_CEC_BIT_H
#define SILMA_HAL_CEC_BIT_H

#include "hal/cec_timing.h"
#include "kernel/kshared.h"
#include "port/compiler.h"

#ifndef SILMA_DEBUG
#define SILMA_DEBUG 0 /* DEBUG build: set by the Makefile */
#endif
#ifndef SILMA_LAB
#define SILMA_LAB 0 /* LAB build: set by the Makefile */
#endif
#ifndef SILMA_DP
#define SILMA_DP 0 /* DP build: set by the Makefile */
#endif

/* the images with the engine: DEBUG, not LAB (main area), not DP (XDATA) */
#define CEC_SOFT_IMAGE (SILMA_DEBUG && !SILMA_LAB && !SILMA_DP)

#if CEC_SOFT_IMAGE

#include "cec_pin.h" /* only here: a board without the engine has no such file */

/* result of one try (cec_b_res), as in enum cec_result */
#define CEC_B_RUN  0u /* main writes it with the request; no request and not sending: line lost */
#define CEC_B_OK   1u
#define CEC_B_NACK 2u
#define CEC_B_LINE 3u

/* state of the engine (cec_b_st) */
#define CEC_ST_IDLE 0u /* one look per kernel tick */
#define CEC_ST_LOW  1u /* start bit, low part */
#define CEC_ST_CELL 2u /* the high part, then the bits */

/* the bits of a block: data 0-7, then */
#define CEC_BIT_EOM   8u /* end of message */
#define CEC_BIT_ACK   9u
#define CEC_BIT_START 10u /* the start bit before the first block */
/* an initiator address is the high half of the header: bits 0-3 decide the arbitration */
#define CEC_BITS_INITIATOR 4u
#define CEC_ADDR_MASK      0x0Fu
#define CEC_BIT_TOP        0x80u /* data bits go highest first */

/* cec_b_sh after a whole block: its last two bits */
#define CEC_SEEN_EOM 0x02u
#define CEC_SEEN_ACK 0x01u

/* places in cec_b_buf: CEC_RX_FRAMES received frames, then the one to send */
#define CEC_AT_MASK  0x0Fu /* byte of the frame */
#define CEC_AT_RX(n) ((uint8_t)(((n) % CEC_RX_FRAMES) * CEC_FRAME_MAX))
#define CEC_AT_TX    ((uint8_t)(CEC_RX_FRAMES * CEC_FRAME_MAX))
#define CEC_BUF_SIZE ((CEC_RX_FRAMES + 1u) * CEC_FRAME_MAX)

/*
 * not volatile: a place belongs to one side at a time (cec_b_req / cec_b_head / cec_b_tail say to
 * which) and main copies it with a call
 */
extern uint8_t XDATA __at(X_CEC_BUF) cec_b_buf[CEC_BUF_SIZE];

/* ---- main -> handler */
extern volatile uint8_t PDATA cec_b_on;  /* 1 = the engine listens */
extern volatile uint8_t PDATA cec_b_own; /* own address, CEC_BROADCAST = none */
extern volatile uint8_t PDATA cec_b_req; /* 1 = send the frame at CEC_AT_TX; the handler takes it */
extern volatile uint8_t PDATA cec_b_need; /* free time before it, ms */
extern volatile uint8_t PDATA cec_b_end;  /* place behind its last byte */
extern volatile uint8_t PDATA cec_b_tail; /* frames main took (wraps) */

/* ---- handler -> main, one byte each (a byte read never tears) */
extern volatile uint8_t PDATA cec_b_res;                  /* CEC_B_* of the newest try */
extern volatile uint8_t PDATA cec_b_sending;              /* 1 = a try is on the line */
extern volatile uint8_t PDATA cec_b_head;                 /* frames received (wraps) */
extern volatile uint8_t XDATA cec_b_rxend[CEC_RX_FRAMES]; /* place behind the last byte */
extern volatile uint8_t PDATA cec_b_bad;  /* frames cut short or out of the limits (wraps) */
extern volatile uint8_t PDATA cec_b_full; /* frames without room in the ring (wraps) */
extern volatile uint8_t PDATA cec_b_late; /* longest wait of a step for its handler, 0.55 us */

/* ---- main and the INT1 handler -> handler */
extern volatile uint8_t XDATA cec_b_slip; /* 1 = the frame on the line is given up */

/* ---- handler only (main looks at the first two) */
extern volatile uint8_t XDATA cec_b_fast; /* steps left in this kernel tick, 0 = 1 ms ticks */
extern volatile uint8_t PDATA cec_b_st;
extern uint8_t PDATA cec_b_free; /* ms the line has been high; 0 = not seen high yet */
extern uint8_t PDATA cec_b_t;    /* steps since the falling edge */
extern uint8_t PDATA cec_b_lo;   /* step that lets the line go, 0 = this device does not pull */
extern uint8_t PDATA cec_b_bit;  /* bit of the block */
extern uint8_t PDATA cec_b_sh;   /* bits seen enter below, bits to send leave above */
extern uint8_t PDATA cec_b_one;  /* not 0 = this bit is an own 1 */
extern uint8_t PDATA cec_b_hdr;  /* 1 = the first byte */
extern uint8_t PDATA cec_b_all;  /* CEC_SEEN_ACK = to everybody, else 0 */
extern uint8_t PDATA cec_b_keep; /* 1 = the bytes go to cec_b_at */
extern uint8_t PDATA cec_b_at;
extern uint8_t PDATA cec_b_ack; /* cec_b_lo of the acknowledge bit */

/*
 * at the end of a handler that Timer2 cannot interrupt: a step waits already, so more than one may
 * have passed. A bit read late could be a wrong one and a frame has no check sum, so the frame ends
 * here: its sender sends it again
 */
#define CEC_ISR_SLIP()                       \
	do {                                 \
		if (cec_b_fast != 0u && TF2) \
			cec_b_slip = 1u;     \
	} while (0)
#else
#define CEC_ISR_SLIP() ((void)0)
#endif /* CEC_SOFT_IMAGE */

#endif /* SILMA_HAL_CEC_BIT_H */
