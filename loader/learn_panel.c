// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * The learner asks the panel who it is (spec/learn/README.md "The panel"): the display side of the
 * chip up by the drivers of the full images, in the order of their panel service, then the requests
 * of loader/first_aux.c. The transmitter's lanes stay off and nothing is written into the panel.
 */
#include "chip_fields.h"
#include "hal/reg.h"
#include "ip/edp/edp.h"
#include "ip/pwr/pwr_group.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "loader/first_aux.h"
#include "loader/learn.h"
#include "panel/panel.h"

/* the values are those of svc/svc_panel_int.h */
#define SIDE_PROBES    30u /* spec/seq/display_power.tsv steps 15-19 */
#define SIDE_SETTLE_MS 10u /* spec/seq/display_power.tsv step 20 */
#define SIDE_HPD_MS    60u /* spec/seq/panel_on.tsv step 2c: the hot plug detector settles */

#define ASK_SETTLE_MS 10u     /* spec/seq/panel_on.tsv step 4: a supply has risen */
#define ASK_ANSWER_MS 700u    /* a panel is ready 200 ms after its supply; over three times that */
#define ASK_AGAIN_MS  5u      /* spec/edp/aux.md "HPD and panel readiness" */
#define ASK_NONE      0xFFFFu /* it did not come */

#define EDID_PARTS 8u /* 128 bytes, one block, in parts of FIRST_LOOK_LEN */

/* the profile of the panel comes from the host, as the pins do (loader/learn_link.c) */
struct panel_profile XDATA panel;

void learn_side_start(void)
{
	uint8_t i;
	uint8_t r = pwr_group_up();

	if (r != E_OK) {
		learn_blk[LB_SIDE] = LB_SIDE_BAD | r;
		return;
	}
	for (i = 1u; pwr_group_ready_probe() == 0u; i++) {
		if (i >= SIDE_PROBES) {
			learn_blk[LB_SIDE] = LB_SIDE_BAD;
			return;
		}
		first_look_wait(1u);
	}
	learn_blk[LB_PROBES] = i;
	first_look_wait(SIDE_SETTLE_MS);
	pwr_group_release();
	/* spec/seq/display_power.tsv steps 29-30: a warm restart may have kept it on the M2PLL */
	(void)edp_gdiclk_xtal();
	learn_blk[LB_SIDE] = LB_SIDE_POWER;
	if (learn_blk[LB_START] != 0u)
		learn_tx_off(); /* the pins went back before this was possible */
}

/* spec/seq/panel_off.tsv steps 4-14: lanes that still run feed a panel without its supply */
void learn_tx_off(void)
{
	if (learn_blk[LB_SIDE] != LB_SIDE_POWER)
		return;
	edptx_clk_on();
	edptx_safe_off();
}

uint8_t learn_side_up(void)
{
	if (learn_blk[LB_CLOCK] == 0u)
		return LE_CLOCK;
	if (learn_blk[LB_SIDE] == LB_SIDE_UP)
		return LE_OK;
	if (learn_blk[LB_SIDE] != LB_SIDE_POWER)
		return LE_POWER;
	learn_tx_off();
	edp_sysclk_select();
	edp_gdiclk_select();
	edptx_pins_init(); /* the pins the chip itself names: lanes, AUX, the panel's hot plug */
	edp_adc_bandgap();
	edptx_aux_hpd_init();
	learn_blk[LB_EFUSE] = edptx_efuse_read();
	learn_blk[LB_EFUSE + 1u] = edptx_efuse_byte();
	edptx_aux_opts();
	first_look_wait(SIDE_HPD_MS);
	learn_blk[LB_SIDE] = LB_SIDE_UP;
	return LE_OK;
}

static void put_ms(uint8_t at, uint16_t ms)
{
	learn_blk[at] = HI8(ms);
	learn_blk[(uint8_t)(at + 1u)] = LO8(ms);
}

static void keep(uint8_t at)
{
	uint8_t i;

	for (i = 0u; i < first_look_n; i++)
		learn_res[(uint8_t)(at + i)] = first_look_buf[i];
}

/* asked until it answers: DPCD 000, then 200 and the EDID; LE_SILENT when it does not */
static uint8_t ask(uint16_t from)
{
	uint8_t r;
	uint8_t i;

	for (;;) {
		if (edptx_hpd() != 0u &&
		    U16(learn_blk[LB_RISE], learn_blk[LB_RISE + 1u]) == ASK_NONE)
			put_ms(LB_RISE, k_now16() - from);
		r = first_look_aux(RQ_CAPS);
		if (r != FL_SILENT)
			break;
		if ((uint16_t)(k_now16() - from) >= ASK_ANSWER_MS)
			break;
		first_look_wait(ASK_AGAIN_MS);
	}
	learn_blk[LB_CAPS] = r;
	if (r == FL_SILENT)
		return LE_SILENT;
	put_ms(LB_ANSWER, k_now16() - from);
	keep(LR_CAPS);
	learn_blk[LB_STATUS] = first_look_aux(RQ_STATUS);
	keep(LR_STATUS);
	r = first_look_aux(RQ_EDID_PTR);
	for (i = 0u; r == FL_OK && i < EDID_PARTS; i++) {
		/* the last part ends the I2C transaction */
		r = first_look_aux(i + 1u < EDID_PARTS ? RQ_EDID_MORE : RQ_EDID_LAST);
		keep((uint8_t)(LR_EDID + (uint8_t)(i * FIRST_LOOK_LEN)));
		if (r == FL_OK)
			learn_blk[LB_EDID_N] = (uint8_t)(i + 1u);
	}
	learn_blk[LB_EDID] = r;
	return LE_OK;
}

uint8_t learn_ask(uint8_t i)
{
	uint8_t r;
	uint8_t k;
	uint16_t from;

	/* not on pins that nobody holds: the table comes first; not beside a picture */
	if (learn_blk[LB_STATE] != LS_HELD || learn_blk[LB_LINK] == LK_ON)
		return LE_STATE;
	r = learn_side_up();
	if (r != LE_OK)
		return r;
	for (k = 0u; k < LR_LEN; k++)
		learn_res[k] = 0u;
	put_ms(LB_RISE, ASK_NONE);
	put_ms(LB_ANSWER, ASK_NONE);
	learn_blk[LB_STATUS] = FL_SILENT;
	learn_blk[LB_EDID] = FL_SILENT;
	learn_blk[LB_EDID_N] = 0u;
	learn_rest();
	/* a rested panel; the line may be high without one */
	learn_blk[LB_HPD] = edptx_hpd();
	if (i != LN_NO_PIN) {
		r = learn_on(i);
		if (r != LE_OK)
			return r;
	}
	from = k_now16();
	first_look_wait(ASK_SETTLE_MS);
	r = ask(from);
	if (edptx_hpd() != 0u)
		learn_blk[LB_HPD] |= 2u;
	if (i != LN_NO_PIN) {
		(void)learn_off(i);
		put_ms(LB_MS, k_now16() - from);
	}
	return r;
}
