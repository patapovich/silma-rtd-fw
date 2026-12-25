// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The panel look (spec/first.md "The panel look"). Everything it asks the panel is a read: the DPCD
 * by native AUX reads, the EDID by I2C over AUX, whose one written byte is the EDID's own address
 * pointer. The transactions are those of spec/edp/aux.md, one at a time and waited for here: the
 * image has no panel service.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/delay.h"
#include "hal/gpio.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "loader/first_core.h"
#include "loader/first_look.h"
#include "loader/first_link.h"

/* record numbers after those of loader/first_core.c */
#define FL_T_READY 0x31u /* the display side as found, and as set up */
#define FL_T_ON    0x32u /* the supply switched on */
#define FL_T_DPCD  0x33u /* 16 bytes of the DPCD, a = 0: from 000, 1: from 200 */
#define FL_T_EDID  0x34u /* 16 bytes of the EDID, a = part */
#define FL_T_OFF   0x35u /* the supply switched off */
#define FL_T_PINS  0x36u /* levels of P4.0-P9.7, a = 0: found, 1: group A on, 2: supply on */
#define FL_T_FN    0x37u /* functions of P5.1-P7.0, a = 0: as group A came up, 1: supply on */

/*
 * The panel's limits. The panel is not identified yet: these are the times of the data sheet of a
 * 9.7 inch 2048x1536 panel (spec/panel/lp097qx1.md), none shorter than what the factory firmware of
 * the board keeps
 */
#define T_GROUP_MS     10u   /* supply of power group A on, until it can be used */
#define T_OFF_MIN_MS   600u  /* T6 >= 500 ms: off this long before the supply comes on */
#define T_SETTLE_MS    10u   /* T1 <= 10 ms: the supply has risen */
#define T_HPD_MS       500u  /* T2 <= 200 ms, and more: hot plug after the supply */
#define T_ANSWER_MS    1500u /* asked this long; spec/first.md has the whole supply time */
#define T_FALL_MS      600u  /* how long the hot plug pin is watched after the supply */
#define T_ASK_AGAIN_MS 5u    /* spec/edp/aux.md "HPD and panel readiness" */

#define FL_EDID_ADDR 0x50u /* the EDID's I2C address */
#define FL_EDID_PART 8u    /* 128 bytes, one block */
#define FL_TRIES     7u    /* spec/edp/aux.md step 9 */
#define FL_WINDOW_MS 13u   /* spec/edp/aux.md step 5: 12 ms and the tick it began in */
#define FL_AUX_US    10u   /* spec/edp/aux.md step 8 */
#define FL_PROBES    30u   /* tries of the ready probe, 1 ms apart */

/*
 * the AUX PHY as the factory firmware sets it for this panel: differential, no large
 * termination; the retry count and the reply timeout of spec/edp/aux.md
 */
#define AUX_61_V 0xC8u
#define AUX_62_V 0xC8u
#define AUX_66_V 0x08u
#define AUX_67_V 0x88u
#define AUX_A1_V 0x95u /* spec/seq/dptx_init.tsv step 9 */
#define AUX_AF_V 0x0Au /* spec/seq/dptx_init.tsv step 10 */

/*
 * the five requests this image can send, each with its constants in look_request, so that
 * the write gate sees every byte of them (spec/first/writes_look.tsv)
 */
#define RQ_CAPS      0u /* DPCD 000-00F */
#define RQ_STATUS    1u /* DPCD 200-20F */
#define RQ_EDID_PTR  2u /* the EDID's address pointer to 00 */
#define RQ_EDID_MORE 3u /* the next 16 bytes of the EDID, more to come */
#define RQ_EDID_LAST 4u /* the last 16 bytes of the block */

/* the pins a record 36 or 37 holds: FE00-FE2F one bit each, 1019-1028 */
#define FL_PINS  48u
#define FL_PIN_B 6u
#define FL_FNS   16u

#define FL_NONE 0xFFFFu /* the pin did not change in time */

uint8_t XDATA first_look_buf[FIRST_LOOK_LEN];
uint8_t XDATA first_look_n;
static uint8_t XDATA look_snap[FL_FNS]; /* a record 36 or 37 */
uint8_t XDATA first_look_reply;
static uint8_t XDATA look_tries;

void first_look_wait(uint16_t ms)
{
	uint16_t t = k_now16();

	while ((uint16_t)(k_now16() - t) <= ms)
		k_checkin = 1;
}

/* the panel's hot plug pin: FE0B shows the pin since look_prepare() */
static uint8_t look_hpd(void)
{
	return (uint8_t)(reg_rd(MCU_FE0B_REG) & MCU_FE0B_LEVEL_MASK);
}

/* ms until the hot plug pin has the level @want, FL_NONE when it does not get it within @ms */
static uint16_t look_hpd_wait(uint8_t want, uint16_t ms)
{
	uint16_t t = k_now16();
	uint16_t dt;

	do {
		k_checkin = 1;
		dt = k_now16() - t;
		if (look_hpd() == want)
			return dt;
	} while (dt < ms);
	return FL_NONE;
}

void first_look_off(void)
{
	/* the level before the function, so that the pin starts at it */
	gpio_panel_bl_off();
	first_link_off(); /* nothing drives a panel without its supply */
	gpio_panel_vcc_off();
}

/* the levels at the pins of the ports 4 to 9, bit 0 of the first byte = P4.0 */
static void look_pins(uint8_t a)
{
	uint8_t i;
	uint8_t v = 0u;

	for (i = FL_PINS; i != 0u;) {
		i--;
		v = (uint8_t)(v << 1) | (uint8_t)(reg_rd(MCU_FE00_REG + i) & MCU_FE00_LEVEL_MASK);
		if ((i & 7u) == 0u)
			look_snap[i >> 3] = v;
	}
	first_core_rec(FL_T_PINS, a, FL_OK, look_snap, FL_PIN_B);
}

/* the function registers of the pins that power group A feeds */
static void look_fns(uint8_t a)
{
	uint8_t i;

	for (i = 0u; i < FL_FNS; i++)
		look_snap[i] = reg_rd(P10_19_REG + i);
	first_core_rec(FL_T_FN, a, FL_OK, look_snap, FL_FNS);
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
			reg_wr(EDPTX_AUX_ADDR_M_REG, 0x00u); /* 0x000 capabilities */
		else
			reg_wr(EDPTX_AUX_ADDR_M_REG, 0x02u); /* 0x200 link status */
		reg_wr(EDPTX_AUX_ADDR_L_REG, 0x00u);
	} else {
		if (rq == RQ_EDID_PTR)
			reg_wr(EDPTX_AUX_CMD_REG, EDPTX_AUX_CMD_CMD_I2C_WR_MOT);
		else if (rq == RQ_EDID_MORE)
			reg_wr(EDPTX_AUX_CMD_REG, EDPTX_AUX_CMD_CMD_I2C_RD_MOT);
		else
			reg_wr(EDPTX_AUX_CMD_REG, EDPTX_AUX_CMD_CMD_I2C_RD);
		reg_wr(EDPTX_AUX_ADDR_M_REG, 0x00u);
		reg_wr(EDPTX_AUX_ADDR_L_REG, FL_EDID_ADDR);
	}
	if (rq == RQ_EDID_PTR) {
		reg_wr(EDPTX_AUX_LEN_REG, 0u);   /* one byte */
		reg_wr(EDPTX_AUX_WDATA_REG, 0u); /* the only byte ever written: EDID address 00 */
	} else {
		reg_wr(EDPTX_AUX_LEN_REG, FIRST_LOOK_LEN - 1u);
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
	for (look_tries = 1u; look_tries <= FL_TRIES; look_tries++) {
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

/* ---- the steps */
/* the display side: is its power group there, AUX clock, AUX PHY; the pins of AUX and hot plug */
static void look_prepare(void)
{
	uint8_t i;

	reg_wr(SYS_PORT_READ_SRC_REG, SYS_PORT_READ_SRC_PORT_READ_CONTROL_PIN_LEVEL_ALL);
	look_pins(0u);
	first_look_buf[0] = reg_rd(P00_F0_REG);
	first_look_buf[1] = reg_rd(CLK_DCLK_GATE2_REG);
	first_look_buf[2] = reg_rd(CLK_GDI_REG);
	gpio_group_a_on();
	first_look_wait(T_GROUP_MS);
	/* ready probe (spec/chip/rl6432/power.md): keeps no value while the group has no power */
	for (i = 0u; i < FL_PROBES; i++) {
		reg_upd(EDPTX_OUT_TYPE_REG, EDPTX_OUT_TYPE_TYPE_MASK, EDPTX_OUT_TYPE_TYPE_LVDS);
		first_look_wait(1u);
		if ((reg_rd(EDPTX_OUT_TYPE_REG) & EDPTX_OUT_TYPE_TYPE_MASK) ==
		    EDPTX_OUT_TYPE_TYPE_LVDS)
			break;
	}
	first_look_buf[3] = i;
	look_pins(1u);
	look_fns(0u);
	/* again: without its supply the group kept neither function */
	first_look_off();
	reg_upd(EDPTX_OUT_TYPE_REG, EDPTX_OUT_TYPE_TYPE_MASK, EDPTX_OUT_TYPE_TYPE_EDP);
	reg_upd(CLK_DCLK_GATE2_REG, CLK_DCLK_GATE2_EDPCLK_MASK | CLK_DCLK_GATE2_EDPCLK2_MASK,
		CLK_DCLK_GATE2_EDPCLK_ON | CLK_DCLK_GATE2_EDPCLK2_ON);
	reg_upd(CLK_GDI_REG, CLK_GDI_SEL_MASK | CLK_GDI_DIV_MASK,
		CLK_GDI_SEL_M2PLL | CLK_GDI_DIV_DIV_13);
	first_look_buf[4] = reg_rd(CLK_DCLK_GATE2_REG);
	first_look_buf[5] = reg_rd(CLK_GDI_REG);
	/* the AUX PHY as the reset left it */
	first_look_buf[6] = reg_rd(P9D_60_REG);
	first_look_buf[7] = reg_rd(P9D_61_REG);
	first_look_buf[8] = reg_rd(P9D_62_REG);
	first_look_buf[9] = reg_rd(P9D_64_REG);
	first_look_buf[10] = reg_rd(P9D_66_REG);
	first_look_buf[11] = reg_rd(P9D_67_REG);
	reg_upd(EDPTX_AUX_EN_REG, EDPTX_AUX_EN_EN_MASK, EDPTX_AUX_EN_EN_OFF);
	reg_wr(P9D_61_REG, AUX_61_V);
	reg_wr(P9D_62_REG, AUX_62_V);
	reg_wr(P9D_66_REG, AUX_66_V);
	reg_wr(P9D_67_REG, AUX_67_V);
	reg_wr(P9D_A1_REG, AUX_A1_V);
	reg_upd(EDPTX_AUX_RETRY_N_REG, EDPTX_AUX_RETRY_N_NUM_MASK, AUX_AF_V);
	reg_upd(P9D_F6_REG, P9D_F6_SYNCEND_MASK, P9D_F6_SYNCEND_MASK);
	reg_wr(P9D_B2_REG, 0u); /* no AUX interrupt */
	reg_upd(EDPTX_AUX_EN_REG, EDPTX_AUX_EN_EN_MASK, EDPTX_AUX_EN_EN_ON);
	first_look_buf[12] = reg_rd(P9D_61_REG);
	first_look_buf[13] = reg_rd(EDPTX_AUX_EN_REG);
	reg_wr(P10_19_REG, P10_19_FN_EDP_AUX_P);
	reg_wr(P10_1A_REG, P10_1A_FN_EDP_AUX_N);
	reg_wr(P10_1B_REG, P10_1B_FN_EDP_HPD);
	first_look_buf[14] = look_hpd();
	first_look_buf[15] = reg_rd(MCU_FE20_REG);
	first_core_rec(FL_T_READY, 0u, i < FL_PROBES ? FL_OK : FL_SILENT, first_look_buf, 16u);
}

static void look_ms(uint8_t at, uint16_t ms)
{
	first_look_buf[at] = HI8(ms);
	first_look_buf[(uint8_t)(at + 1u)] = LO8(ms);
}

/* the panel's own data, asked for until it answers: FL_* of the first read */
static uint8_t look_ask(uint16_t on)
{
	uint8_t r;
	uint8_t i;

	for (;;) {
		r = first_look_aux(RQ_CAPS);
		if (r != FL_SILENT || (uint16_t)(k_now16() - on) >= T_ANSWER_MS)
			break;
		first_look_wait(T_ASK_AGAIN_MS);
	}
	first_core_rec(FL_T_DPCD, 0u, r, first_look_buf, first_look_n);
	if (r == FL_SILENT)
		return r;
	/* link status (sink count, lanes, alignment): 0x200 */
	i = first_look_aux(RQ_STATUS);
	first_core_rec(FL_T_DPCD, 1u, i, first_look_buf, first_look_n);
	r = first_look_aux(RQ_EDID_PTR);
	for (i = 0u; r == FL_OK && i < FL_EDID_PART; i++) {
		/* the last part ends the I2C transaction */
		r = first_look_aux(i + 1u < FL_EDID_PART ? RQ_EDID_MORE : RQ_EDID_LAST);
		first_core_rec(FL_T_EDID, i, r, first_look_buf, first_look_n);
	}
	if (i == 0u) /* the address pointer was refused */
		first_core_rec(FL_T_EDID, 0u, r, first_look_buf, 0u);
	return FL_OK;
}

bool first_look(void)
{
	uint16_t on;
	uint16_t rise;
	uint8_t r;

	first_look_off();
	look_prepare();
	first_look_wait(T_OFF_MIN_MS);
	r = look_hpd();
	gpio_panel_vcc_on();
	on = k_now16();
	rise = look_hpd_wait(MCU_FE0B_LEVEL_HIGH, T_HPD_MS);
	first_look_buf[0] = r;
	first_look_buf[1] = look_hpd();
	look_ms(2u, rise);
	/* the levels at the pins, not the latches (SYS_PORT_READ_SRC) */
	first_look_buf[4] = reg_rd(MCU_FE12_REG);
	first_look_buf[5] = reg_rd(MCU_FE14_REG);
	first_core_rec(FL_T_ON, 0u, FL_OK, first_look_buf, 6u);
	look_pins(2u);
	look_fns(1u);
	first_look_wait(T_SETTLE_MS);
	r = look_ask(on);
	/*
	 * the link look: training, then the transmitter is off again. Its earliest time counts from
	 * the hot plug, so not without a rise that was seen
	 */
	if (r == FL_OK && rise != 0u && rise != FL_NONE && first_link((uint16_t)(on + rise)))
		return true;
	/* the time the panel had its supply, then off */
	look_ms(0u, k_now16() - on);
	gpio_panel_vcc_off();
	look_ms(2u, look_hpd_wait(MCU_FE0B_LEVEL_LOW, T_FALL_MS));
	first_look_buf[4] = look_hpd();
	first_look_buf[5] = first_look_reply;
	first_look_buf[6] = look_tries;
	first_look_buf[7] = reg_rd(EDPTX_AUX_RETRY_N_REG);
	first_core_rec(FL_T_OFF, 0u, r, first_look_buf, 8u);
	return false;
}
