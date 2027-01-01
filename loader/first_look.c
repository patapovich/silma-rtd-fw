// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The panel look (spec/first.md "The panel look"). Everything it asks the panel is a read: the DPCD
 * by native AUX reads, the EDID by I2C over AUX, whose one written byte is the EDID's own address
 * pointer (loader/first_aux.c).
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "hal/gpio.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "loader/first_aux.h"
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

#define FL_EDID_PART 8u  /* 128 bytes, one block */
#define FL_PROBES    30u /* tries of the ready probe, 1 ms each; 21 */

/* the pins a record 36 or 37 holds: FE00-FE2F one bit each, 1019-1028 */
#define FL_PINS  48u
#define FL_PIN_B 6u
#define FL_FNS   16u
/* a level a bit: place of the byte in the number of a pin, and of its bit */
#define FL_BYTE_SHIFT 3u
#define FL_BIT_M      7u

#define FL_NONE 0xFFFFu /* the pin did not change in time */

/* the places of two times in the records 32 and 35, the bytes of both, a part a of 36 */
#define FL_ON_RISE  2u /* ms until the hot plug rose */
#define FL_ON_N     6u
#define FL_OFF_FALL 2u /* ms until it fell */
#define FL_OFF_N    8u
#define FL_PINS_ON  2u /* the levels with the supply on */

static uint8_t XDATA look_snap[FL_FNS]; /* a record 36 or 37 */

/* the panel's hot plug pin: FE0B shows the pin since look_prepare() */
static uint8_t look_hpd(void)
{
	return (uint8_t)(reg_rd(SYS_PIN_PORT53_REG) & SYS_PIN_PORT53_LEVEL_MASK);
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
		v = (uint8_t)(v << 1) |
		    (uint8_t)(reg_rd(SYS_PIN_PORT40_REG + i) & SYS_PIN_PORT40_LEVEL_MASK);
		if ((i & FL_BIT_M) == 0u)
			look_snap[i >> FL_BYTE_SHIFT] = v;
	}
	first_core_rec(FL_T_PINS, a, FL_OK, look_snap, FL_PIN_B);
}

/* the function registers of the pins that power group A feeds */
static void look_fns(uint8_t a)
{
	uint8_t i;

	for (i = 0u; i < FL_FNS; i++)
		look_snap[i] = reg_rd(SYS_PIN83_FN_REG + i);
	first_core_rec(FL_T_FN, a, FL_OK, look_snap, FL_FNS);
}

/* ---- the steps */
/* the display side: is its power group there, AUX clock, AUX PHY; the pins of AUX and hot plug */
static void look_prepare(void)
{
	uint8_t i;

	reg_wr(SYS_PORT_READ_SRC_REG, SYS_PORT_READ_SRC_PORT_READ_CONTROL_PIN_LEVEL_ALL);
	look_pins(0u);
	first_look_buf[0] = reg_rd(PWR_ISO_CTRL0_REG);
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
	first_look_buf[6] = reg_rd(EDPTX_AUX_SE_CMP_REG);
	first_look_buf[7] = reg_rd(EDPTX_AUX_SWING_REG);
	first_look_buf[8] = reg_rd(EDPTX_AUX_RX_MODE_REG);
	first_look_buf[9] = reg_rd(EDPTX_AUX_BIAS_REG);
	first_look_buf[10] = reg_rd(EDPTX_AUX_RX_TERM_N_REG);
	first_look_buf[11] = reg_rd(EDPTX_AUX_TX_TERM_REG);
	reg_upd(EDPTX_AUX_EN_REG, EDPTX_AUX_EN_EN_MASK, EDPTX_AUX_EN_EN_OFF);
	/*
	 * the AUX PHY as the factory firmware sets it for this panel:
	 * differential, no large termination; the retry count and the reply timeout of
	 * spec/edp/aux.md
	 */
	reg_wr(EDPTX_AUX_SWING_REG, EDPTX_AUX_SWING_BYTE_BOARD);
	reg_wr(EDPTX_AUX_RX_MODE_REG, EDPTX_AUX_RX_MODE_BYTE_BOARD);
	reg_wr(EDPTX_AUX_RX_TERM_N_REG, EDPTX_AUX_RX_TERM_N_BYTE_BOARD);
	reg_wr(EDPTX_AUX_TX_TERM_REG, EDPTX_AUX_TX_TERM_BYTE_BOARD);
	reg_wr(EDPTX_AUX_TIMEOUT_REG, EDPTX_AUX_TIMEOUT_TO_REPLY);
	reg_upd(EDPTX_AUX_RETRY_N_REG, EDPTX_AUX_RETRY_N_NUM_MASK, EDPTX_AUX_RETRY_N_NUM_RETRY_10);
	reg_upd(EDPTX_AUX_RX_ERR_CTRL_REG, EDPTX_AUX_RX_ERR_CTRL_SYNCEND_MASK,
		EDPTX_AUX_RX_ERR_CTRL_SYNCEND_MASK);
	reg_wr(EDPTX_AUX_IRQ_REG, REG_FIELDS_OFF); /* no AUX interrupt */
	reg_upd(EDPTX_AUX_EN_REG, EDPTX_AUX_EN_EN_MASK, EDPTX_AUX_EN_EN_ON);
	first_look_buf[12] = reg_rd(EDPTX_AUX_SWING_REG);
	first_look_buf[13] = reg_rd(EDPTX_AUX_EN_REG);
	reg_wr(SYS_PIN83_FN_REG, SYS_PIN83_FN_FN_EDP_AUX_P);
	reg_wr(SYS_PINFN_PORT52_REG, SYS_PINFN_PORT52_FN_EDP_AUX_N);
	reg_wr(SYS_PINFN_PORT53_REG, SYS_PINFN_PORT53_FN_EDP_HPD);
	first_look_buf[14] = look_hpd();
	first_look_buf[15] = reg_rd(BOARD_PIN_GA_SUPPLY_REG);
	first_core_rec(FL_T_READY, 0u, i < FL_PROBES ? FL_OK : FL_SILENT, first_look_buf,
		       FIRST_LOOK_LEN);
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
	rise = look_hpd_wait(SYS_PIN_PORT53_LEVEL_HIGH, T_HPD_MS);
	first_look_buf[0] = r;
	first_look_buf[1] = look_hpd();
	look_ms(FL_ON_RISE, rise);
	/* the levels at the pins, not the latches (SYS_PORT_READ_SRC) */
	first_look_buf[4] = reg_rd(BOARD_PIN_PANEL_VCC_REG);
	first_look_buf[5] = reg_rd(BOARD_PIN_BL_EN_REG);
	first_core_rec(FL_T_ON, 0u, FL_OK, first_look_buf, FL_ON_N);
	look_pins(FL_PINS_ON);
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
	look_ms(FL_OFF_FALL, look_hpd_wait(SYS_PIN_PORT53_LEVEL_LOW, T_FALL_MS));
	first_look_buf[4] = look_hpd();
	first_look_buf[5] = first_look_reply;
	first_look_buf[6] = first_look_tries;
	first_look_buf[7] = reg_rd(EDPTX_AUX_RETRY_N_REG);
	first_core_rec(FL_T_OFF, 0u, r, first_look_buf, FL_OFF_N);
	return false;
}
