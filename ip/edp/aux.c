// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * AUX transactions, native and I2C-over-AUX (spec/edp/aux.md). Steps of "One native transaction" in
 * the comments; an I2C request takes the same ones ("The panel's EDID").
 * P9D_A3 bit 0 is written 1 only as the start edge after a 0, with the request set (rule
 * M1A.AUXCTL); bits 7:6 are always written 0. P9D_A9 is read exactly once per reply and P9D_AA only
 * for the bytes P9D_AE reports.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/delay.h"
#include "ip/edp/aux.h"
#include "ip/edp/aux_int.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/dpcd.h"

/*
 * Timing of the wait and of the abort in spec/edp/aux.md. Polls are hal_delay_us() steps; windows
 * are kernel ticks, one more than the window over the tick period because the start falls anywhere
 * inside its tick (tick-window).
 */
/* spec/edp/aux.md step 5: first look >= 0.4 ms, below one reply timeout (417 us) */
#define FIRST_LOOK_US 400u
/* first-tick: the rest of the first tick is polled in the same call */
#define POLL_US (K_TICK_US - FIRST_LOOK_US)
/* first-tick: a timed attempt polls from the start for one tick */
#define TIMED_US K_TICK_US
/* spec/edp/aux.md step 5: window 12 ms >= 11 x 0.94 ms (crystal AUX clock, there) */
#define WINDOW_US    12000u
#define WINDOW_TICKS (WINDOW_US / K_TICK_US + 1u)   /* tick-window */
#define AUX_OFF_US   10u                            /* spec/edp/aux.md step 8: AUX off >= 10 us */
#define POLL_N       (POLL_US / HAL_DELAY_STEP_US)  /* poll-count */
#define TIMED_N      (TIMED_US / HAL_DELAY_STEP_US) /* poll-count */
/* aux_time when no done came in the timed attempt (status byte, spec/edp/aux.md) */
#define AUX_TIME_NONE 0xFFu
/* saturating abort counter of the status block */
#define ABORTS_MAX 0xFFu

/* the request commands are the codes of the engine */
STATIC_ASSERT(AUX_NATIVE_WR == EDPTX_AUX_CMD_CMD_NATIVE_WR, "DPCD write");
STATIC_ASSERT(AUX_NATIVE_RD == EDPTX_AUX_CMD_CMD_NATIVE_RD, "DPCD read");
STATIC_ASSERT(AUX_I2C_WR_MOT == EDPTX_AUX_CMD_CMD_I2C_WR_MOT, "I2C write, more to come");
STATIC_ASSERT(AUX_I2C_RD_MOT == EDPTX_AUX_CMD_CMD_I2C_RD_MOT, "I2C read, more to come");
STATIC_ASSERT(AUX_I2C_RD == EDPTX_AUX_CMD_CMD_I2C_RD, "the last I2C read");

uint8_t XDATA aux_wbuf[AUX_MAX];
uint8_t XDATA aux_rbuf[AUX_MAX];
uint8_t XDATA aux_attempts;
uint8_t XDATA aux_last_event;
uint8_t XDATA aux_last_reply;
uint8_t XDATA aux_time;
uint8_t XDATA aux_replied;

/* the transaction state shared with the LAB probe (aux_int.h) */
uint8_t XDATA aux_active;
struct aux_request PDATA aux_rq;
uint8_t XDATA aux_got;
uint8_t XDATA aux_issue_due;
uint16_t XDATA aux_attempt_t0;

static uint8_t XDATA attempt_fresh; /* 1: an attempt was just started in this call */
static uint8_t XDATA req_timed;
static uint8_t XDATA last_err;

/**
 * dp_aux_busy() - whether a transaction is running
 *
 * Return: 1 while a transaction is started and has no result yet, else 0.
 * Context: main.
 */
uint8_t dp_aux_busy(void)
{
	return aux_active;
}

/**
 * dp_aux_start() - start the transaction of aux_rq (spec/edp/aux.md "One native transaction")
 * @timed: 1 measures the done time of the first attempt into aux_time (DEBUG, OF-AUXCLK)
 *
 * The caller fills aux_rq first. Only records the request; dp_aux_poll() issues it.
 * Context: main, TX_UP.
 */
void dp_aux_start(uint8_t timed)
{
	aux_rq.addr_hi &= EDPTX_AUX_CMD_ADDR_H_MASK;
	if (aux_rq.n == 0u || aux_rq.n > AUX_MAX)
		aux_rq.n = 1u;
	aux_got = 0u;
	aux_issue_due = 1u;
	req_timed = timed;
	last_err = AUX_REPLY_TIMEOUT;
	aux_attempts = 0u;
	aux_last_event = 0u;
	aux_last_reply = 0u;
	aux_time = AUX_TIME_NONE;
	aux_replied = 0u;
	aux_active = 1u;
}

/**
 * aux_engine_abort() - AUX off and on, flags and FIFO cleared
 *
 * See spec/edp/aux.md step 8 (window over).
 *
 * The state left behind is recorded (status M1a 0x4B, 0x4C, 0x57).
 * Return: 1 when the engine still shows a running transaction (AUX_STUCK), else 0.
 * Context: main, TX_UP.
 */
uint8_t aux_engine_abort(void)
{
	uint8_t a3;

	reg_upd(EDPTX_AUX_EN_REG, EDPTX_AUX_EN_EN_MASK, EDPTX_AUX_EN_EN_OFF);
	hal_delay_us(AUX_OFF_US);
	reg_upd(EDPTX_AUX_EN_REG, EDPTX_AUX_EN_EN_MASK, EDPTX_AUX_EN_EN_ON);
	AUX_EVENTS_CLEAR();
	AUX_FIFO_RESET();
	a3 = reg_rd(EDPTX_AUX_TRAN_REG);
	st_m1a[PL_ABORT_TRAN] = a3;
	st_m1a[PL_ABORT_FSM] = reg_rd(EDPTX_AUX_FSM_REG);
	if (st_m1a[PL_ABORTS] != ABORTS_MAX)
		st_m1a[PL_ABORTS]++;
	return ((a3 & EDPTX_AUX_TRAN_START_MASK) != 0u) ? 1u : 0u;
}

/**
 * aux_issue() - start one attempt for the bytes of the transfer still missing
 *
 * See spec/edp/aux.md steps 1-4.
 *
 * Return: AUX_OK when started, AUX_STUCK when the engine did not become idle.
 * Context: main, TX_UP.
 */
uint8_t aux_issue(void)
{
	uint8_t al;
	uint8_t am;
	uint8_t ah;
	uint8_t n;
	uint8_t k;

	/* the previous transaction has not ended */
	if ((reg_rd(EDPTX_AUX_TRAN_REG) & EDPTX_AUX_TRAN_START_MASK) != 0u) {
		if (aux_engine_abort())
			return AUX_STUCK;
	}
	/*
	 * address of the bytes still missing (a partial read asks for the rest), carry over 20
	 * bits; an I2C address stays, the device behind it counts on by itself
	 */
	al = aux_rq.addr_lo;
	if ((aux_rq.cmd & AUX_CMD_NATIVE) != 0u)
		al = (uint8_t)(al + aux_got);
	am = aux_rq.addr_mid;
	ah = aux_rq.addr_hi;
	if (al < aux_rq.addr_lo) {
		am++;
		/* cppcheck-suppress knownConditionTrueFalse ; aux_rq.addr_mid may be 0xFF */
		if (am == 0u)
			ah = (uint8_t)((uint8_t)(ah + 1u) & EDPTX_AUX_CMD_ADDR_H_MASK);
	}
	n = (uint8_t)(aux_rq.n - aux_got);
	/* hardware retry off, then on timeout only */
	reg_upd(EDPTX_AUX_RETRY_REG, EDPTX_AUX_RETRY_EN_MASK, EDPTX_AUX_RETRY_EN_OFF);
	reg_upd(EDPTX_AUX_RETRY_REG,
		EDPTX_AUX_RETRY_EN_MASK | EDPTX_AUX_RETRY_ON_DEFER_MASK |
			EDPTX_AUX_RETRY_ON_TIMEOUT_MASK | EDPTX_AUX_RETRY_ON_NACK_MASK |
			EDPTX_AUX_RETRY_ON_RXERR_MASK,
		EDPTX_AUX_RETRY_EN_ON | EDPTX_AUX_RETRY_ON_DEFER_OFF |
			EDPTX_AUX_RETRY_ON_TIMEOUT_ON | EDPTX_AUX_RETRY_ON_NACK_OFF |
			EDPTX_AUX_RETRY_ON_RXERR_OFF);
	aux_lab_noretry();
	AUX_FIFO_RESET();
	AUX_EVENTS_CLEAR();
	reg_upd(EDPTX_AUX_TRAN_REG,
		EDPTX_AUX_TRAN_ADDRONLY_MASK | EDPTX_AUX_TRAN_ALPM_MASK |
			EDPTX_AUX_TRAN_FWMODE_MASK,
		EDPTX_AUX_TRAN_ADDRONLY_OFF | EDPTX_AUX_TRAN_ALPM_OFF | EDPTX_AUX_TRAN_FWMODE_ON);
	/* request */
	reg_wr(EDPTX_AUX_CMD_REG, (uint8_t)(aux_rq.cmd | ah));
	reg_wr(EDPTX_AUX_ADDR_M_REG, am);
	reg_wr(EDPTX_AUX_ADDR_L_REG, al);
	reg_wr(EDPTX_AUX_LEN_REG, AUX_LEN_CODE(n));
	if ((aux_rq.cmd & AUX_CMD_READ) == 0u)
		for (k = 0u; k < n; k++)
			reg_wr(EDPTX_AUX_WDATA_REG, aux_wbuf[k]);
	/* edge 0 -> 1 */
	reg_upd(EDPTX_AUX_TRAN_REG, EDPTX_AUX_TRAN_START_MASK, EDPTX_AUX_TRAN_START_OFF);
	reg_upd(EDPTX_AUX_TRAN_REG, EDPTX_AUX_TRAN_START_MASK, EDPTX_AUX_TRAN_START_ON);
	aux_attempt_t0 = k_now16();
	aux_attempts++;
	return AUX_OK;
}

/* end of the transaction */
static uint8_t aux_finish(uint8_t r)
{
	AUX_RETRY_OFF();
	AUX_EVENTS_CLEAR();
	AUX_FIFO_RESET();
	if (r != AUX_OK) {
		st_m1a[PL_AUX_EVENT] = aux_last_event;
		st_m1a[PL_AUX_REPLY] = aux_last_reply;
	}
	aux_active = 0u;
	return r;
}

/* one more attempt, or the transaction fails with this error */
static uint8_t aux_attempt_failed(uint8_t err)
{
	last_err = err;
	if (aux_attempts >= AUX_ATTEMPTS)
		return aux_finish(err);
	aux_issue_due = 1u;
	return AUX_BUSY;
}

/* done: the reply */
static uint8_t aux_reply(uint8_t event)
{
	uint8_t reply = reg_rd(EDPTX_AUX_REPLY_REG); /* once per reply */
	uint8_t got;
	uint8_t k;

	aux_last_event = event;
	aux_last_reply = reply;
	aux_replied = 1u; /* round 3: a reply of any kind (R3.AUXWIN) */
	if ((event & EDPTX_AUX_EVENT_NACK_MASK) != 0u ||
	    (reply & (EDPTX_AUX_REPLY_NATIVE_MASK | EDPTX_AUX_REPLY_I2C_MASK)) != 0u)
		return aux_attempt_failed(REPLY_IS_DEFER(reply) ? AUX_DEFER : AUX_NACK);
	if ((aux_rq.cmd & AUX_CMD_READ) == 0u)
		return aux_finish(AUX_OK);
	got = (uint8_t)(reg_rd(EDPTX_AUX_RX_COUNT_REG) & EDPTX_AUX_RX_COUNT_PTR_MASK);
	if (got > (uint8_t)(aux_rq.n - aux_got))
		got = (uint8_t)(aux_rq.n - aux_got);
	for (k = 0u; k < got; k++) {
		aux_rbuf[aux_got] = reg_rd(EDPTX_AUX_RDATA_REG);
		aux_got++;
	}
	if (aux_got < aux_rq.n)
		return aux_attempt_failed(AUX_SHORT); /* the next attempt asks for the rest */
	return aux_finish(AUX_OK);
}

/**
 * dp_aux_cancel() - power-off bound (spec/edp/aux.md step 11): abort and drop a running transaction
 *
 * The result is AUX_STUCK, not counted; the AUX registers are touched only while TX_UP.
 * Context: main.
 */
void dp_aux_cancel(void)
{
	if (!aux_active)
		return;
	if (k_tx_up) {
		(void)aux_engine_abort();    /* window over: abort */
		(void)aux_finish(AUX_STUCK); /* end of the transaction */
	} else {
		aux_active = 0u;
	}
	aux_issue_due = 0u;
	last_err = AUX_STUCK;
}

/**
 * dp_aux_poll() - advance the running transaction by one panel-service pass
 *
 * See spec/edp/aux.md steps 1-10.
 *
 * Return: AUX_BUSY while it runs, else its result (AUX_OK, AUX_NACK, AUX_DEFER, AUX_REPLY_TIMEOUT,
 * AUX_SHORT, AUX_STUCK); a read's bytes are in aux_rbuf after AUX_OK.
 * Context: main, once per pass, TX_UP.
 */
uint8_t dp_aux_poll(void)
{
	uint8_t event;
	uint8_t i;
	uint8_t r;

	if (!aux_active)
		return last_err;
	attempt_fresh = 0u;
	if (aux_issue_due) {
		aux_issue_due = 0u;
		r = aux_issue();
		if (r != 0u)
			return aux_finish(r);
		attempt_fresh = 1u;
	}
	event = reg_rd(EDPTX_AUX_EVENT_REG);
	if (attempt_fresh) {
		/*
		 * the first look comes >= 0.4 ms after the start; a timed attempt polls every 5
		 * us from the start
		 */
		if (req_timed) {
			for (i = 0u; i < TIMED_N; i++) {
				event = reg_rd(EDPTX_AUX_EVENT_REG);
				if ((event & EDPTX_AUX_EVENT_DONE_MASK) != 0u)
					break;
				hal_delay_us(HAL_DELAY_STEP_US);
			}
			aux_time = (i < TIMED_N) ? i : AUX_TIME_NONE;
			req_timed = 0u;
		} else {
			hal_delay_us(FIRST_LOOK_US);
			for (i = 0u; i < POLL_N; i++) {
				event = reg_rd(EDPTX_AUX_EVENT_REG);
				if ((event & (EDPTX_AUX_EVENT_DONE_MASK |
					      EDPTX_AUX_EVENT_RETRY_LIMIT_MASK)) != 0u)
					break;
				hal_delay_us(HAL_DELAY_STEP_US);
			}
		}
	}
	if ((event & EDPTX_AUX_EVENT_DONE_MASK) != 0u) /* done */
		return aux_reply(event);
	/* retry limit, no reply: no further attempt */
	if ((event & EDPTX_AUX_EVENT_RETRY_LIMIT_MASK) != 0u) {
		aux_last_event = event;
		return aux_finish(AUX_REPLY_TIMEOUT);
	}
	if ((uint16_t)(k_now16() - aux_attempt_t0) >= WINDOW_TICKS) { /* window over */
		aux_last_event = event;
		if (aux_engine_abort())
			return aux_finish(AUX_STUCK);
		return aux_attempt_failed(AUX_REPLY_TIMEOUT);
	}
	return AUX_BUSY;
}
