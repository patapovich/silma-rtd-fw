/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * AUX channel: one transaction at a time as a step machine (spec/edp/aux.md, "One native
 * transaction" and "The panel's EDID"). dp_aux_start() sets the transaction up; dp_aux_poll() is
 * called until it returns a result (not AUX_BUSY). One call busy-waits at most 1 ms (after an
 * attempt's start: 0.4 ms, then polls every 5 us); between calls the caller waits on its kernel
 * timer or the next pass. Main context only; the panel service is the only user.
 */
#ifndef SILMA_IP_EDP_AUX_H
#define SILMA_IP_EDP_AUX_H

#include "port/compiler.h"

/* dp_aux_poll results (status codes of spec/edp/aux.md) */
#define AUX_OK            0u
#define AUX_NACK          1u
#define AUX_DEFER         2u
#define AUX_REPLY_TIMEOUT 3u
#define AUX_SHORT         4u
#define AUX_STUCK         5u
#define AUX_BUSY          0xFFu
/*
 * limits of spec/edp/aux.md (16 = the public AUX payload maximum, the attempt limit of a
 * transaction)
 */
#define AUX_MAX      16u
#define AUX_ATTEMPTS 7u

/*
 * the request commands Silma sends, as the upper half of the first byte of a request
 * (the codes of EDPTX_AUX_CMD_CMD, checked in ip/edp/aux.c). The I2C ones carry an I2C address;
 * MOT: the I2C transfer goes on with the next request
 */
#define AUX_NATIVE_WR  0x80u
#define AUX_NATIVE_RD  0x90u
#define AUX_I2C_WR_MOT 0x40u
#define AUX_I2C_RD_MOT 0x50u
#define AUX_I2C_RD     0x10u
#define AUX_CMD_NATIVE 0x80u /* set in the native commands */
#define AUX_CMD_READ   0x10u /* set in the commands that read */

/**
 * struct aux_request - one AUX transaction, filled by the caller before dp_aux_start()
 * @cmd: AUX_NATIVE_* or AUX_I2C_*; a write sends @n bytes of aux_wbuf
 * @addr_hi: DPCD address of the first byte, bits 19:16 (0 in an I2C request)
 * @addr_mid: bits 15:8 (0 in an I2C request)
 * @addr_lo: bits 7:0, or the I2C address
 * @n: bytes, 1..AUX_MAX (dp_aux_start() takes 0 or more than AUX_MAX as 1)
 */
struct aux_request {
	uint8_t cmd;
	uint8_t addr_hi;
	uint8_t addr_mid;
	uint8_t addr_lo;
	uint8_t n;
};

extern struct aux_request PDATA aux_rq; /* the request dp_aux_start() issues */

/* timed = 1: measure the done time of the first attempt (DEBUG, OF-AUXCLK) */
void dp_aux_start(uint8_t timed);
uint8_t dp_aux_poll(void);
uint8_t dp_aux_busy(void); /* 1 while a transaction is started and has no result yet */
/*
 * power-off bound (spec/edp/aux.md step 11): a running transaction is aborted and dropped
 * (AUX_STUCK, not counted); the AUX registers are touched only while TX_UP (pages 9C/9D need the
 * eDP clock)
 */
void dp_aux_cancel(void);

extern uint8_t XDATA aux_wbuf[AUX_MAX]; /* data of a write (set before dp_aux_start) */
extern uint8_t XDATA aux_rbuf[AUX_MAX]; /* data of a read (valid after AUX_OK) */
extern uint8_t XDATA aux_got;           /* its bytes, also after AUX_SHORT and AUX_DEFER */
extern uint8_t XDATA aux_attempts;      /* attempts of the last transaction */
extern uint8_t XDATA aux_last_event;    /* EDPTX_AUX_EVENT at the end of the last transaction */
extern uint8_t XDATA aux_last_reply;    /* EDPTX_AUX_REPLY of its last reply (0 if none) */
extern uint8_t XDATA aux_time; /* done time of a timed attempt, units of 5 us (0xFF = over 1 ms) */
/* 1: an attempt of the last transaction got a reply (ACK, NACK, DEFER) */
extern uint8_t XDATA aux_replied;

#if defined(SILMA_LAB) && SILMA_LAB
/*
 * LAB AUX probe (spec/edp/lab.md, C5 21 k): one native transaction from the fixed menu of k, raw
 * evidence in the LAB block. Start only while dp_aux_busy() is 0; then call lab_aux_probe_run()
 * once per pass until it returns the LAB state (3 ACK, 4 anything else) instead of AUX_BUSY. Main
 * context only (the panel service).
 */
uint8_t lab_aux_probe_start(uint8_t k) BANKED;
uint8_t lab_aux_probe_run(void) BANKED;
#endif

#endif /* SILMA_IP_EDP_AUX_H */
