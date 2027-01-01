// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * AUX requests to the panel for images without a panel service: the panel look (spec/first.md "The
 * panel look") and the learner (spec/learn/README.md). The transactions are those of
 * spec/edp/aux.md, one at a time and waited for here.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/delay.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/dpcd.h"
#include "loader/first_aux.h"
#include "loader/first_int1.h"
#include "loader/first_link.h"
#include "loader/learn.h"

#define FL_EDID_ADDR  0x50u /* the EDID's I2C address */
#define FL_EDID_START 0x00u /* read from its first byte on */
#define FL_TRIES      7u    /* spec/edp/aux.md step 9 */
#define FL_WINDOW_MS  13u   /* spec/edp/aux.md step 5: 12 ms and the tick it began in */
#define FL_AUX_US     10u   /* spec/edp/aux.md step 8 */

uint8_t XDATA first_look_buf[FIRST_LOOK_LEN];
uint8_t XDATA first_look_n;
uint8_t XDATA first_look_reply;
uint8_t XDATA first_look_tries;

void first_look_wait(uint16_t ms)
{
	uint16_t t = k_now16();
#if LEARN_IMAGE
	uint16_t last = t;
	uint16_t now;
#endif

	while ((uint16_t)(k_now16() - t) <= ms) {
		k_checkin = 1;
#if LEARN_IMAGE
		/*
		 * a request lasts many ticks: the host goes on asking, so INT1 gets here what the
		 * main loop gives it once a tick (loader/first_int1.c counts its interrupts)
		 */
		first_int1_serve();
		now = k_now16();
		if (now != last) {
			last = now;
			first_int1_pass();
		}
#endif
	}
}

/* ---- AUX (spec/edp/aux.md "One native transaction") */
static void look_aux_clear(void)
{
	reg_wr(EDPTX_AUX_EVENT_REG,
	       EDPTX_AUX_EVENT_DONE_CLEAR | EDPTX_AUX_EVENT_RX_ERR_CLEAR |
		       EDPTX_AUX_EVENT_SHORT_CLEAR | EDPTX_AUX_EVENT_NACK_CLEAR |
		       EDPTX_AUX_EVENT_RETRY_LIMIT_CLEAR | EDPTX_AUX_EVENT_TIMEOUT_CLEAR);
	reg_upd(EDPTX_AUX_FIFO_REG, EDPTX_AUX_FIFO_RST_MASK, EDPTX_AUX_FIFO_RST_RESET);
}

static void look_aux_restart(void)
{
	reg_upd(EDPTX_AUX_EN_REG, EDPTX_AUX_EN_EN_MASK, EDPTX_AUX_EN_EN_OFF);
	hal_delay_us(FL_AUX_US);
	reg_upd(EDPTX_AUX_EN_REG, EDPTX_AUX_EN_EN_MASK, EDPTX_AUX_EN_EN_ON);
}

/*
 * command, address, length and data of a request; address bits 19:16 are 0 in all of them. The link
 * look has requests of its own, the native writes among them (loader/first_link.c)
 */
static void look_request(uint8_t rq)
{
#if FIRST_LINK_IMAGE
	if (rq >= FIRST_LINK_RQ) {
		first_link_request(rq);
		return;
	}
#endif
	if (rq == RQ_CAPS || rq == RQ_STATUS) {
		reg_wr(EDPTX_AUX_CMD_REG, EDPTX_AUX_CMD_CMD_NATIVE_RD);
		if (rq == RQ_CAPS)
			reg_wr(EDPTX_AUX_ADDR_M_REG, DPCD_ADDR_MID(DPCD_RX_CAP_BASE));
		else
			reg_wr(EDPTX_AUX_ADDR_M_REG, DPCD_ADDR_MID(DPCD_SINK_COUNT));
		reg_wr(EDPTX_AUX_ADDR_L_REG, DPCD_ADDR_LO(DPCD_SINK_COUNT)); /* 00 as well */
	} else {
		if (rq == RQ_EDID_PTR)
			reg_wr(EDPTX_AUX_CMD_REG, EDPTX_AUX_CMD_CMD_I2C_WR_MOT);
		else if (rq == RQ_EDID_MORE)
			reg_wr(EDPTX_AUX_CMD_REG, EDPTX_AUX_CMD_CMD_I2C_RD_MOT);
		else
			reg_wr(EDPTX_AUX_CMD_REG, EDPTX_AUX_CMD_CMD_I2C_RD);
		reg_wr(EDPTX_AUX_ADDR_M_REG, HI8(FL_EDID_ADDR));
		reg_wr(EDPTX_AUX_ADDR_L_REG, LO8(FL_EDID_ADDR));
	}
	if (rq == RQ_EDID_PTR) {
		reg_wr(EDPTX_AUX_LEN_REG, FL_AUX_LEN(1u));
		/* the only byte ever written here */
		reg_wr(EDPTX_AUX_WDATA_REG, LO8(FL_EDID_START));
	} else {
		reg_wr(EDPTX_AUX_LEN_REG, FL_AUX_LEN(FIRST_LOOK_LEN));
	}
}

/* one request on the wire; the event flags at its end, 0 when none came in time */
static uint8_t look_aux_once(uint8_t rq)
{
	uint16_t t;
	uint8_t ev;

	if ((reg_rd(EDPTX_AUX_TRAN_REG) & EDPTX_AUX_TRAN_START_MASK) != 0u)
		look_aux_restart();
	/* the hardware repeats a request without a reply; everything else is decided here */
	reg_wr(EDPTX_AUX_RETRY_REG, EDPTX_AUX_RETRY_EN_ON | EDPTX_AUX_RETRY_ON_DEFER_OFF |
					    EDPTX_AUX_RETRY_ON_TIMEOUT_ON |
					    EDPTX_AUX_RETRY_ON_NACK_OFF |
					    EDPTX_AUX_RETRY_ON_RXERR_OFF);
	look_aux_clear();
	reg_upd(EDPTX_AUX_TRAN_REG,
		EDPTX_AUX_TRAN_ADDRONLY_MASK | EDPTX_AUX_TRAN_ALPM_MASK |
			EDPTX_AUX_TRAN_FWMODE_MASK,
		EDPTX_AUX_TRAN_ADDRONLY_OFF | EDPTX_AUX_TRAN_ALPM_OFF | EDPTX_AUX_TRAN_FWMODE_ON);
	look_request(rq);
	reg_upd(EDPTX_AUX_TRAN_REG, EDPTX_AUX_TRAN_START_MASK, EDPTX_AUX_TRAN_START_OFF);
	reg_upd(EDPTX_AUX_TRAN_REG, EDPTX_AUX_TRAN_START_MASK, EDPTX_AUX_TRAN_START_ON);
	t = k_now16();
	do {
		k_checkin = 1;
		ev = (uint8_t)(reg_rd(EDPTX_AUX_EVENT_REG) &
			       (EDPTX_AUX_EVENT_DONE_MASK | EDPTX_AUX_EVENT_RETRY_LIMIT_MASK));
		if (ev != 0u)
			return ev;
	} while ((uint16_t)(k_now16() - t) <= FL_WINDOW_MS);
	look_aux_restart();
	return 0u;
}

uint8_t first_look_aux(uint8_t rq)
{
	uint8_t i;
	uint8_t r = FL_SILENT;

	first_look_n = 0u;
	first_look_reply = 0u;
	for (first_look_tries = 1u; first_look_tries <= FL_TRIES; first_look_tries++) {
		if ((look_aux_once(rq) & EDPTX_AUX_EVENT_DONE_MASK) == 0u) {
			r = FL_SILENT;
			break;
		}
		first_look_reply = reg_rd(EDPTX_AUX_REPLY_REG); /* once per reply */
		if ((first_look_reply & (EDPTX_AUX_REPLY_NATIVE_MASK | EDPTX_AUX_REPLY_I2C_MASK)) ==
		    0u) {
			r = FL_OK;
			break;
		}
		r = FL_NACK;
		if ((first_look_reply & EDPTX_AUX_REPLY_NATIVE_MASK) !=
			    EDPTX_AUX_REPLY_NATIVE_DEFER &&
		    (first_look_reply & EDPTX_AUX_REPLY_I2C_MASK) != EDPTX_AUX_REPLY_I2C_DEFER)
			break;
		r = FL_DEFER;
		first_look_wait(1u);
	}
	if (r == FL_OK && rq != RQ_EDID_PTR && !first_link_is_write(rq)) {
		first_look_n =
			(uint8_t)(reg_rd(EDPTX_AUX_RX_COUNT_REG) & EDPTX_AUX_RX_COUNT_PTR_MASK);
		if (first_look_n > FIRST_LOOK_LEN)
			first_look_n = FIRST_LOOK_LEN;
		for (i = 0u; i < first_look_n; i++)
			first_look_buf[i] = reg_rd(EDPTX_AUX_RDATA_REG);
		if (first_look_n != FIRST_LOOK_LEN)
			r = FL_SHORT;
	}
	reg_wr(EDPTX_AUX_RETRY_REG, EDPTX_AUX_RETRY_EN_OFF | EDPTX_AUX_RETRY_ON_DEFER_OFF |
					    EDPTX_AUX_RETRY_ON_TIMEOUT_OFF |
					    EDPTX_AUX_RETRY_ON_NACK_OFF |
					    EDPTX_AUX_RETRY_ON_RXERR_OFF);
	look_aux_clear();
	return r;
}
