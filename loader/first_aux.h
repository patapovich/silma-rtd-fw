/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 The Silma authors */
/*
 * AUX requests to the panel for images without a panel service (loader/first_aux.c): the panel look
 * and the learner
 */
#ifndef SILMA_FIRST_AUX_H
#define SILMA_FIRST_AUX_H

#include <stdint.h>

#include "port/compiler.h"

/*
 * the five requests to ask a panel who it is, each with its constants in look_request, so
 * that the write gate sees every byte of them (spec/first/writes_look.tsv)
 */
#define RQ_CAPS      0u /* DPCD 000-00F */
#define RQ_STATUS    1u /* DPCD 200-20F */
#define RQ_EDID_PTR  2u /* the EDID's address pointer to 00 */
#define RQ_EDID_MORE 3u /* the next 16 bytes of the EDID, more to come */
#define RQ_EDID_LAST 4u /* the last 16 bytes of the block */

/* results of first_look_aux, the detail of a record */
#define FL_OK     0u
#define FL_NACK   1u
#define FL_DEFER  2u /* still after the last try */
#define FL_SILENT 3u /* no reply */
#define FL_SHORT  4u /* fewer bytes than asked for */

#define FIRST_LOOK_LEN 16u /* most bytes of one AUX transaction */
/* what the length register of the AUX engine wants for @n bytes (0 = one byte) */
#define FL_AUX_LEN(n) ((uint8_t)((n) - 1u))
#define DPCD_ERRORS   0x0210u /* symbol error counts, two bytes a lane */
#define DPCD_ERRORS_N 8u      /* 210-217, four lanes */

/* the panel's answer or the bytes of a record, their number, EDPTX_AUX_REPLY of the last one */
extern uint8_t XDATA first_look_buf[FIRST_LOOK_LEN];
extern uint8_t XDATA first_look_n;
extern uint8_t XDATA first_look_reply;
extern uint8_t XDATA first_look_tries; /* requests the last transaction took */

/**
 * first_look_aux() - one AUX transaction with the panel, repeated on DEFER
 * @rq: which one: RQ_* above, or from FIRST_LINK_RQ on of loader/first_link.c
 *
 * Return: FL_*; the bytes of a read are in first_look_buf, their number in first_look_n.
 * Context: boot, main context, the panel's supply on.
 */
uint8_t first_look_aux(uint8_t rq);

/**
 * first_look_wait() - wait on the tick, with the watchdog fed
 * @ms: at least this long, at most 1 ms more
 *
 * Context: boot, main context.
 */
void first_look_wait(uint16_t ms);

#endif /* SILMA_FIRST_AUX_H */
