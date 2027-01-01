// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/* The learner: its start and the requests of the host (spec/learn/README.md) */
#include "chip_fields.h"
#include "hal/clk.h"
#include "hal/delay.h"
#include "hal/reg.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "loader/learn.h"

volatile uint8_t XDATA learn_rq[LN_ARGS_MAX];
volatile uint8_t XDATA learn_rq_n;

static uint16_t XDATA heard; /* the tick of the last request */

void learn_start(void)
{
	learn_side_start();
	/* the read mode every full image runs with, before the MCU gets faster than the reset's */
	reg_wr_byte(MCU_FLASH_READ, MCU_FLASH_READ_READ_MODE_FAST);
	reg_wr_byte(MCU_FLASH_READ,
		    MCU_FLASH_READ_READ_MODE_FAST | MCU_FLASH_READ_LATCH_SO_FALLING);
	if (clk_pll_resume()) {
		st_blk[ST_CLOCK] = CLK_PROFILE_RUN;
		st_put16(ST_RELOAD, T2_RELOAD_RUN);
		hal_delay_cal(T2_PERIOD(T2_RELOAD_RUN));
		learn_blk[LB_CLOCK] = 1u;
	}
	learn_blk[LB_VERSION] = LB_VERSION_V;
	learn_blk[LB_MAGIC + 1u] = LB_MAGIC1_V;
	learn_blk[LB_MAGIC] = LB_MAGIC0_V; /* last: from here on requests are served */
}

/* bytes of a request: with an argument, and with one or two bytes behind it */
#define RQ_ARG  2u
#define RQ_BYTE 3u
#define RQ_WORD 4u

static uint8_t serve(uint8_t n)
{
	uint8_t a = learn_rq[1];
	uint16_t ms = (uint16_t)learn_rq[2] * LN_TIME_MS;

	switch (learn_rq[0]) {
	case LO_PUT:
		return n < RQ_BYTE ? LE_ARG : learn_put(a, (uint8_t)(n - LN_RQ_DATA));
	case LO_TAKE:
		return n != RQ_WORD ? LE_ARG : learn_take(a, U16(learn_rq[2], learn_rq[3]));
	case LO_HOLD:
		return n != 1u ? LE_ARG : learn_hold();
	case LO_LET:
		if (n != RQ_BYTE || learn_rq[2] == 0u || learn_rq[2] > LN_LET_MAX)
			return LE_ARG;
		return learn_let(a, ms);
	case LO_SHOW:
		if (n != RQ_BYTE || learn_rq[2] == 0u || learn_rq[2] > LN_SHOW_MAX)
			return LE_ARG;
		return learn_show(a, ms);
	case LO_ON:
		return n != RQ_ARG ? LE_ARG : learn_on(a);
	case LO_OFF:
		if (n != RQ_ARG)
			return LE_ARG;
		if (learn_blk[LB_LINK] == LK_ON && a == learn_blk[LB_LINKPIN])
			return LE_STATE; /* LO_DARK takes the link down first */
		return learn_off(a);
	case LO_FREE:
		return n != 1u ? LE_ARG : learn_free();
	case LO_ALIVE:
		return n != 1u ? LE_ARG : LE_OK;
	case LO_ASK:
		return n != RQ_ARG ? LE_ARG : learn_ask(a);
	case LO_DATA:
		return n < RQ_BYTE ? LE_ARG : learn_data(a, (uint8_t)(n - LN_RQ_DATA));
	case LO_SETUP:
		return n != RQ_WORD ? LE_ARG : learn_setup(a, U16(learn_rq[2], learn_rq[3]));
	case LO_LINK:
		return n != RQ_ARG ? LE_ARG : learn_link(a);
	case LO_COLOUR:
		return n != RQ_WORD ? LE_ARG : learn_colour(a, learn_rq[2], learn_rq[3]);
	case LO_DARK:
		if (n != 1u)
			return LE_ARG;
		learn_all_off();
		return LE_OK;
	case LO_KEYS:
		return n != RQ_ARG ? LE_ARG : learn_keys(a);
	default:
		return LE_ARG;
	}
}

void learn_pass(uint16_t now)
{
	uint8_t n = learn_rq_n;

	learn_rest_pass(now);
	if (n != 0u && learn_blk[LB_MAGIC] != 0u) {
		learn_blk[LB_PIN] = LN_NO_PIN;
		learn_blk[LB_OP] = learn_rq[0];
		learn_blk[LB_BUSY] = 1u;
		learn_blk[LB_ERR] = serve(n);
		learn_blk[LB_BUSY] = 0u;
		heard = k_now16();
		learn_rq_n = 0u;
		learn_blk[LB_SEQ]++; /* last: the host waits for it */
		return;
	}
	if ((learn_blk[LB_ON] != 0u || learn_blk[LB_LINK] == LK_ON) &&
	    (uint16_t)(now - heard) >= LN_HEARD_MS) {
		learn_all_off();
		learn_blk[LB_LOST]++;
	}
}
