// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * CEC on a plain pin: the main side of the bit engine (hal/cec_isr.h; spec/cec/README.md). The
 * engine makes one try per request; the tries and the time limit are counted here, so the handler
 * stays short.
 */
#include "hal/cec_bit.h"
#include "ip/cec/cec.h"
#include "kernel/k.h"
#include "lib/xcopy.h"

STATIC_ASSERT(CEC_OK == CEC_B_OK && CEC_NACK == CEC_B_NACK && CEC_LINE == CEC_B_LINE,
	      "a last try's result is the frame's");

#ifdef BOARD_CEC_RAM
volatile uint8_t XDATA cec_wire;
#endif

uint8_t XDATA cec_b_buf[CEC_BUF_SIZE];
volatile uint8_t XDATA cec_b_rxend[CEC_RX_FRAMES];
volatile uint8_t PDATA cec_b_on;
volatile uint8_t PDATA cec_b_own;
volatile uint8_t PDATA cec_b_req;
volatile uint8_t PDATA cec_b_need;
volatile uint8_t PDATA cec_b_end;
volatile uint8_t PDATA cec_b_tail;
volatile uint8_t PDATA cec_b_res;
volatile uint8_t PDATA cec_b_sending;
volatile uint8_t PDATA cec_b_head;
volatile uint8_t PDATA cec_b_bad;
volatile uint8_t PDATA cec_b_full;
volatile uint8_t PDATA cec_b_late;
volatile uint8_t XDATA cec_b_slip;
volatile uint8_t XDATA cec_b_fast;
volatile uint8_t PDATA cec_b_st;
uint8_t PDATA cec_b_free;
uint8_t PDATA cec_b_t;
uint8_t PDATA cec_b_lo;
uint8_t PDATA cec_b_bit;
uint8_t PDATA cec_b_sh;
uint8_t PDATA cec_b_one;
uint8_t PDATA cec_b_short;
uint8_t PDATA cec_b_hdr;
uint8_t PDATA cec_b_all;
uint8_t PDATA cec_b_keep;
uint8_t PDATA cec_b_at;
uint8_t PDATA cec_b_ack;

static uint8_t XDATA tries_left; /* 0 = no frame under way */
static uint16_t XDATA since;     /* k_now16() of its cec_send() */

/**
 * ask() - one more try after a free time
 * @free_ms: how long the line must have been high
 *
 * Context: main; no request waits and none is on the line.
 */
static void ask(uint8_t free_ms)
{
	cec_b_need = free_ms;
	cec_b_res = CEC_B_RUN;
	cec_b_req = 1u; /* last: the handler may take it at once */
}

void cec_start(uint8_t own)
{
	cec_stop();
	cec_b_own = own;
	cec_b_tail = cec_b_head;
	cec_b_bad = 0u;
	cec_b_full = 0u;
	cec_b_late = 0u;
	cec_b_free = 0u; /* the handler writes it only while cec_b_on != 0 */
	if (cec_b_st == CEC_ST_IDLE)
		BOARD_CEC_FREE();
	cec_b_on = 1u;
}

void cec_stop(void)
{
	cec_b_on = 0u;
	cec_b_slip = 1u; /* the handler lets the line go */
	cec_b_req = 0u;
	tries_left = 0u;
}

bool cec_quiet(void)
{
	if (cec_b_on == 0u)
		return true;
	if (tries_left != 0u || cec_b_st != CEC_ST_IDLE)
		return false;
	return true;
}

void cec_address(uint8_t own)
{
	cec_b_own = own;
}

bool cec_send(const uint8_t XDATA *f, uint8_t len, uint8_t tries)
{
	if (tries_left != 0u || cec_b_sending != 0u || cec_b_on == 0u || len == 0u ||
	    len > CEC_FRAME_MAX || tries == 0u || tries > CEC_TRIES_MAX)
		return false;
	xdata_copy(&cec_b_buf[CEC_AT_TX], f, len);
	cec_b_end = (uint8_t)(CEC_AT_TX + len);
	tries_left = tries;
	since = k_now16();
	ask(CEC_FREE_NEW_MS);
	return true;
}

uint8_t cec_poll(void)
{
	uint8_t r;

	if (tries_left == 0u)
		return CEC_NONE;
	if (cec_b_req != 0u) {
		if ((uint16_t)(k_now16() - since) < CEC_SEND_MAX_MS)
			return CEC_NONE;
		cec_b_req = 0u;
		if (cec_b_sending != 0u)
			return CEC_NONE; /* taken in the last moment */
		tries_left = 0u;
		return CEC_BUSY;
	}
	if (cec_b_sending != 0u)
		return CEC_NONE;
	r = cec_b_res; /* after the two above */
	if (r == CEC_B_RUN) {
		ask(CEC_FREE_LOST_MS); /* the line lost: no try */
		return CEC_NONE;
	}
	if (r != CEC_B_OK && --tries_left != 0u) {
		ask(CEC_FREE_RETRY_MS);
		return CEC_NONE;
	}
	tries_left = 0u;
	return r;
}

uint8_t cec_take(uint8_t XDATA *f)
{
	uint8_t at = cec_b_tail;
	uint8_t n;

	if (at == cec_b_head)
		return 0u;
	/* the place behind the last byte of a full frame is the next one: 16, not 0 */
	n = (uint8_t)((uint8_t)(cec_b_rxend[at % CEC_RX_FRAMES] - 1u) & CEC_AT_MASK) + 1u;
	xdata_copy(f, &cec_b_buf[CEC_AT_RX(at)], n);
	cec_b_tail++; /* last: the handler may fill the place at once */
	return n;
}
