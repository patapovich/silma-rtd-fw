// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * LAB AUX probe (spec/edp/lab.md, C5 21 k): one native transaction from a fixed menu, raw evidence
 * in the LAB block. LAB builds only (Makefile LAB list); it drives the engine steps of aux.c
 * through ip/edp/aux_int.h. Probe state: M1a module globals (rule 7.3.4), main context only.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/delay.h"
#include "ip/edp/aux.h"
#include "ip/edp/aux_int.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/dpcd.h"

/* lab.md C5 21: busy reads every 10 us (also the LAB_AUX_TIME unit, lab.md 0x18) */
#define PROBE_STEP_US 10u
/* spec/edp/lab.md C5 21: up to 30 ms after the start */
#define PROBE_WINDOW_US 30000u

/* first-tick: busy reads for one tick, then once per pass (one pass per tick) */
#define PROBE_BUSY_US      K_TICK_US
#define PROBE_BUSY_N       (PROBE_BUSY_US / PROBE_STEP_US)    /* poll-count */
#define PROBE_WINDOW_TICKS (PROBE_WINDOW_US / K_TICK_US + 1u) /* tick-window */
/* tick-units: LAB_AUX_TIME after the busy phase, ticks in PROBE_STEP_US units */
#define PROBE_TICK_UNITS (K_TICK_US / PROBE_STEP_US)

/* spec/edp/lab.md C5 21 and the LAB block layout */
#define PROBE_DATA_MAX  8u    /* reply bytes kept (LAB_AUX_DATA size) */
#define PROBE_TIME_NONE 0xFFu /* LAB_AUX_TIME bytes: no ending bit */
/* LAB_AUX_END codes (spec/edp/lab.md 0x1A) */
#define PROBE_END_DONE    1u
#define PROBE_END_LIMIT   2u
#define PROBE_END_REPLYTO 3u
#define PROBE_END_WINDOW  4u
/* probe byte k (spec/edp/lab.md C5 21 k): bits 1:0 request, bit 7 no hardware retry */
#define PROBE_K_REQ_MASK 0x03u
#define PROBE_K_NORETRY  0x80u
/* lab.md C5 21 k: request codes of bits 1:0 and the read lengths (k 0 / 3 read one byte) */
#define PROBE_REQ_RD16  1u /* read DPCD 0x000, 16 bytes */
#define PROBE_REQ_WR600 2u /* write DPCD 0x600 */
#define PROBE_RD16_N    16u

/* the probe takes bits 19:16 and 7:0 of DPCD_SET_POWER for both addresses (0x000 and 0x600) */
STATIC_ASSERT(DPCD_ADDR_HI(DPCD_SET_POWER) == DPCD_ADDR_HI(DPCD_RX_CAP_BASE),
	      "probe address bits 19:16");
STATIC_ASSERT(DPCD_ADDR_LO(DPCD_SET_POWER) == DPCD_ADDR_LO(DPCD_RX_CAP_BASE),
	      "probe address bits 7:0");

static uint8_t XDATA probe_k;
static uint8_t XDATA probe_fresh;
/* probe k bit 7: EDPTX_AUX_RETRY = all off after the request set-up (no hardware retry) */
static uint8_t XDATA noretry;

/**
 * aux_lab_noretry() - hook of aux_issue() after the set-up: hardware retry off for a k bit 7 probe
 *
 * Context: main, LAB builds.
 */
void aux_lab_noretry(void) BANKED
{
	if (noretry)
		AUX_RETRY_OFF();
}

/*
 * The end of the probe; end = what ended it (1 done, 2 retry limit, 3 reply timeout, 4
 * window over)
 */
static uint8_t probe_end(uint8_t event, uint8_t end)
{
	uint8_t err = AUX_REPLY_TIMEOUT;
	uint8_t reply;
	uint8_t ae;
	uint8_t k;

	lab_blk[LAB_AUX_END] = end;
	if (end == PROBE_END_DONE) {                 /* done */
		reply = reg_rd(EDPTX_AUX_REPLY_REG); /* once */
		ae = reg_rd(EDPTX_AUX_RX_COUNT_REG);
		lab_blk[LAB_AUX_REPLY] = reply;
		lab_blk[LAB_AUX_RX_COUNT] = ae;
		if (ae > PROBE_DATA_MAX)
			ae = PROBE_DATA_MAX;
		for (k = 0u; k < ae; k++)
			lab_blk[(uint8_t)(LAB_AUX_DATA + k)] = reg_rd(EDPTX_AUX_RDATA_REG);
		if ((event & EDPTX_AUX_EVENT_NACK_MASK) != 0u ||
		    (reply & EDPTX_AUX_REPLY_NATIVE_MASK) != 0u)
			err = REPLY_IS_DEFER(reply) ? AUX_DEFER : AUX_NACK;
		else if ((aux_rq.cmd & AUX_CMD_READ) != 0u &&
			 (uint8_t)(lab_blk[LAB_AUX_RX_COUNT] & EDPTX_AUX_RX_COUNT_PTR_MASK) <
				 aux_rq.n)
			err = AUX_SHORT;
		else
			err = AUX_OK;
	} else if (end == PROBE_END_WINDOW) { /* window over: the abort */
		if (aux_engine_abort())
			err = AUX_STUCK;
	}
	lab_blk[LAB_AUX_EVENT] = reg_rd(EDPTX_AUX_EVENT_REG);
	lab_blk[LAB_AUX_RETRY_N] = reg_rd(EDPTX_AUX_RETRY_N_REG);
	lab_blk[LAB_AUX_FSM] = reg_rd(EDPTX_AUX_FSM_REG);
	lab_blk[LAB_AUX_PHYINT] = reg_rd(EDPTX_AUX_PHYINT_REG);
	lab_blk[LAB_AUX_RXERR] = reg_rd(EDPTX_AUX_RXERR_REG);
	lab_blk[LAB_AUX_HPD_CTRL] = reg_rd(EDPTX_HPD_CTRL_REG);
	lab_blk[LAB_AUX_HPD_EVENT] = reg_rd(EDPTX_HPD_EVENT_REG);
	AUX_RETRY_OFF(); /* the end of the transaction */
	AUX_EVENTS_CLEAR();
	AUX_FIFO_RESET();
	lab_blk[LAB_AUX_ERR] = err;
	aux_active = 0u;
	return (err == AUX_OK) ? LABS_DONE : LABS_FAILED;
}

/**
 * lab_aux_probe_start() - start the LAB AUX probe (spec/edp/lab.md C5 21)
 * @k: bits 1:0 the request: 0 read DPCD 0x000 (1 byte), 1 read 0x000 (16 bytes, 8 kept),
 *     2 write 0x600 = 01 (rule M1A.DPCDW), 3 read 0x600 (1 byte); bit 7 no hardware retry
 *
 * First part of the probe: set-up and start of the request.
 * Return: AUX_BUSY, or the LAB state when the engine did not become idle (AUX_STUCK).
 * Context: main, LAB builds.
 */
uint8_t lab_aux_probe_start(uint8_t k) BANKED
{
	uint8_t i;
	uint8_t c = (uint8_t)(k & PROBE_K_REQ_MASK);

	probe_k = k;
	lab_blk[LAB_AUX_K] = k;
	for (i = LAB_AUX_EVENT; i < (uint8_t)(LAB_AUX_DATA + PROBE_DATA_MAX); i++)
		lab_blk[i] = 0u;
	lab_blk[LAB_AUX_TIME] = PROBE_TIME_NONE;
	lab_blk[(uint8_t)(LAB_AUX_TIME + 1u)] = PROBE_TIME_NONE;
	lab_blk[LAB_AUX_PHYINT_PRE] = reg_rd(EDPTX_AUX_PHYINT_REG);
	lab_blk[LAB_AUX_RXERR_PRE] = reg_rd(EDPTX_AUX_RXERR_REG);
	reg_wr(EDPTX_AUX_PHYINT_REG, EDPTX_AUX_PHYINT_EN_OFF | EDPTX_AUX_PHYINT_TOGGLE_CLEAR);
	reg_wr(EDPTX_AUX_RXERR_REG, EDPTX_AUX_RXERR_SE_OFF | EDPTX_AUX_RXERR_FLAGS_CLEAR_ALL);
	aux_rq.cmd = (c == PROBE_REQ_WR600) ? AUX_NATIVE_WR : AUX_NATIVE_RD;
	/* both probe addresses share bits 19:16 and 7:0 (STATIC_ASSERT above) */
	aux_rq.addr_hi = DPCD_ADDR_HI(DPCD_SET_POWER);
	aux_rq.addr_mid = (c >= PROBE_REQ_WR600) ? DPCD_ADDR_MID(DPCD_SET_POWER) :
						   DPCD_ADDR_MID(DPCD_RX_CAP_BASE);
	aux_rq.addr_lo = DPCD_ADDR_LO(DPCD_SET_POWER);
	aux_rq.n = (c == PROBE_REQ_RD16) ? PROBE_RD16_N : 1u;
	aux_got = 0u;
	aux_wbuf[0] = DPCD_POWER_D0;
	aux_attempts = 0u;
	aux_last_event = 0u;
	aux_last_reply = 0u;
	aux_replied = 0u;
	aux_issue_due = 0u;
	aux_active = 1u;
	noretry = ((k & PROBE_K_NORETRY) != 0u) ? 1u : 0u;
	i = aux_issue(); /* start the request */
	noretry = 0u;
	if (i != 0u) {
		lab_blk[LAB_AUX_END] = PROBE_END_WINDOW;
		lab_blk[LAB_AUX_EVENT] = reg_rd(EDPTX_AUX_EVENT_REG);
		lab_blk[LAB_AUX_ERR] = AUX_STUCK;
		aux_active = 0u;
		return LABS_FAILED;
	}
	probe_fresh = 1u;
	return AUX_BUSY;
}

/**
 * lab_aux_probe_run() - poll the LAB AUX probe (spec/edp/lab.md C5 21)
 *
 * Busy reads every 10 us for 1 ms after the start, then once per pass up to 30 ms.
 * Return: AUX_BUSY while it runs, else the LAB state (LABS_DONE, LABS_FAILED).
 * Context: main, LAB builds.
 */
uint8_t lab_aux_probe_run(void) BANKED
{
	uint8_t event;
	uint8_t i;
	uint8_t stop = EDPTX_AUX_EVENT_DONE_MASK | EDPTX_AUX_EVENT_RETRY_LIMIT_MASK;
	uint16_t t;

	if ((probe_k & PROBE_K_NORETRY) != 0u)
		stop = EDPTX_AUX_EVENT_DONE_MASK | EDPTX_AUX_EVENT_RETRY_LIMIT_MASK |
		       EDPTX_AUX_EVENT_TIMEOUT_MASK;
	if (probe_fresh) {
		probe_fresh = 0u;
		for (i = 0u; i < PROBE_BUSY_N; i++) {
			event = reg_rd(EDPTX_AUX_EVENT_REG);
			if ((event & stop) != 0u)
				break;
			hal_delay_us(PROBE_STEP_US);
		}
		t = i;
	} else {
		event = reg_rd(EDPTX_AUX_EVENT_REG);
		/* the pass resolution */
		t = (uint16_t)((uint16_t)(k_now16() - aux_attempt_t0) * PROBE_TICK_UNITS);
	}
	if ((event & stop) != 0u) {
		lab_blk[LAB_AUX_TIME] = HI8(t);
		lab_blk[(uint8_t)(LAB_AUX_TIME + 1u)] = LO8(t);
		if ((event & EDPTX_AUX_EVENT_DONE_MASK) != 0u)
			return probe_end(event, PROBE_END_DONE);
		return probe_end(event, ((event & EDPTX_AUX_EVENT_RETRY_LIMIT_MASK) != 0u) ?
						PROBE_END_LIMIT :
						PROBE_END_REPLYTO);
	}
	if ((uint16_t)(k_now16() - aux_attempt_t0) >= PROBE_WINDOW_TICKS)
		return probe_end(event, PROBE_END_WINDOW);
	return AUX_BUSY;
}
