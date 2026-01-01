// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
#include "ip/cec/cec.h"
#include "kernel/dbg_cmd.h"
#include "kernel/k.h"
#include "lib/cec_words.h"
#include "lib/cec_tv.h"
#include "lib/settings_values.h"
#include "lib/xcopy.h"
#include "svc/svc.h"
#include "svc/svc_cec.h"
#include "svc/svc_hdmi_pwr.h"

/* L12: the one state of the service; the bench reads it by symbol (DEBUG images) */
struct cec_svc XDATA cec_svc;

/* the answer to Give Device Power Status: what the user sees, not what was asked for */
static uint8_t power_status(void)
{
	if ((rxp.st & RXPW_SAVING) == 0u)
		return svc_panel_bl_lit() ? CEC_M_POWER_LIT : CEC_M_POWER_TO_ON;
	return svc_panel_bl_lit() ? CEC_M_POWER_TO_STANDBY : CEC_M_POWER_STANDBY;
}

/* the frame of cec_tv goes out */
static void tv_send(uint8_t tries)
{
	if (cec_send(cec_tv.out, cec_tv.n, tries))
		cec_svc.busy = 1u;
}

/* one step to the address of a TV; @r: the result of the poll, CEC_NONE = not asked yet */
static void tv_claim(uint8_t r)
{
	if (r == CEC_NONE) {
		if (cec_svc.wait != 0u) {
			cec_svc.wait--;
			return;
		}
		cec_tv_poll();
		tv_send(CEC_M_CLAIM_TRIES);
		return;
	}
	if (r == CEC_LINE || r == CEC_BUSY) {
		cec_svc.wait = CEC_M_CLAIM_WAIT;
		return;
	}
	if (r == CEC_OK) { /* somebody is there */
		if (cec_tv.own == CEC_M_ADDR_TV) {
			cec_tv.own = CEC_M_ADDR_FREE;
			return;
		}
		cec_tv.own = CEC_BROADCAST; /* no address left: it only listens to broadcasts */
	}
	cec_svc.ready = 1u;
	if (cec_tv.own == CEC_BROADCAST)
		return;
	cec_address(cec_tv.own);
	cec_tv_report();
	tv_send(CEC_TRIES_MAX);
}

/* one received frame: the answer, and the receiver service's wake or sleep */
static void tv_serve(void)
{
	cec_tv.power = power_status();
	cec_tv_serve(cec_svc.rx, cec_svc.rx_len);
	if (cec_tv.n != 0u)
		tv_send(CEC_TRIES_MAX);
	if (cec_tv.act == CEC_TV_NONE)
		return;
	/*
	 * spec/cec/README.md "Wake and sleep": another device may say Active Source right after the
	 * Standby; only a source that asks for its picture ends that
	 */
	if (cec_tv.act == CEC_TV_SOURCE && RX_STANDBY)
		return;
	cec_svc.sleep = (cec_tv.act == CEC_TV_STANDBY) ? 1u : 0u;
	k_post(SVC_HDMI, EV_CEC);
}

/* the newest frame goes to cec_svc.rx; false = none */
static bool take(void)
{
	uint8_t n;

	if (cec_svc.fed != 0u) {
		n = cec_svc.fed;
		cec_svc.fed = 0u;
		xdata_copy(cec_svc.rx, cec_svc.tx, n);
	} else {
		n = cec_take(cec_svc.rx);
		if (n == 0u)
			return false;
	}
	cec_svc.rx_len = n;
	cec_svc.got++;
	return true;
}

void svc_cec_tick(void) BANKED
{
	uint8_t r;

	if (cec_svc.on == 0u)
		return;
	r = cec_poll();
	if (r != CEC_NONE) {
		cec_svc.result = r;
		cec_svc.sent++;
		cec_svc.busy = 0u;
	}
	if (cec_svc.on != DBG_CEC_TV) {
		(void)take();
		return;
	}
	if (cec_svc.busy != 0u)
		return;
	if (cec_svc.ready == 0u)
		tv_claim(r);
	else if (take())
		tv_serve();
}

static void power(uint8_t v)
{
	cec_svc.on = v;
	cec_svc.tx_len = 0u;
	cec_svc.busy = 0u;
	cec_svc.ready = 0u;
	cec_svc.wait = 0u;
	cec_svc.fed = 0u;
	cec_tv.own = CEC_M_ADDR_TV;
	if (v != 0u)
		cec_start(CEC_BROADCAST);
	else
		cec_stop();
}

/* what the bench asked for; the setting holds only the TV off, not the driver alone */
static void power_wanted(void)
{
	if (cec_svc.off != 0u && cec_svc.want == DBG_CEC_TV)
		power(0u);
	else
		power(cec_svc.want);
}

void svc_cec_setting(uint8_t on) BANKED
{
	uint8_t off = (on == 0u) ? 1u : 0u;

	if (cec_svc.off == off)
		return;
	cec_svc.off = off;
	if (cec_svc.want == DBG_CEC_TV)
		power_wanted();
}

bool svc_cec_quiet(void) BANKED
{
	return cec_quiet();
}

/* a plain helper: a BANKED function must not end with a BANKED call (docs/banking.md) */
static void setting_put(uint8_t v)
{
	(void)svc_set_put(SV_CEC, v, SV_SRC_KEY);
}

void svc_cec_dbg(uint8_t op, uint8_t v) BANKED
{
	if (op == DBG_CEC_POWER) {
		if (v <= DBG_CEC_TV) {
			cec_svc.want = v;
			power_wanted();
		}
	} else if (op == DBG_CEC_SETTING) {
		setting_put(v);
	} else if (op == DBG_CEC_PUT) {
		if (cec_svc.tx_len < CEC_FRAME_MAX)
			cec_svc.tx[cec_svc.tx_len++] = v;
	} else if (op == DBG_CEC_FEED) {
		if (cec_svc.on == DBG_CEC_TV)
			cec_svc.fed = cec_svc.tx_len;
		cec_svc.tx_len = 0u;
	} else if (cec_svc.on == DBG_CEC_TV) {
		cec_svc.tx_len = 0u; /* the TV has its own address and its own frames */
	} else if (op == DBG_CEC_ADDRESS) {
		if (v <= CEC_BROADCAST)
			cec_address(v);
	} else {
		if (cec_send(cec_svc.tx, cec_svc.tx_len, v))
			cec_svc.result = CEC_NONE;
		cec_svc.tx_len = 0u;
	}
}
