// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Panel service: is it the panel this image was made for (spec/edp/panel_id.md, BL-098). Once per
 * panel power-on, between the receiver capabilities and the link training, it reads the panel's
 * EDID base block over AUX and compares the id with the ones of the panel file, or the resolution
 * when the file has none. Another panel: supply off, no second try. A block that does not come, or
 * comes broken, is no reason to go dark: the bring-up goes on, "not read" is on record.
 * Then the panel's eDP version, for the info page alone.
 * Also the end of a power-off, which decides who gets another try (pnl_off_end()), and the facts
 * reader of the info page "About" (svc_panel_facts()).
 *
 * The one byte sent is the address 00 the panel's data are read from; nothing is ever stored there.
 */
#include "ip/edp/aux.h"
#include "kernel/k.h"
#include "kernel/kshared.h"
#include "lib/dpcd.h"
#include "lib/panel_facts.h"
#include "lib/records.h"
#include "lib/panel.h"
#include "svc/svc.h"
#include "svc/svc_panel_int.h"

#define EDID_I2C_ADDR 0x50u /* the EDID on the I2C-over-AUX channel */
#define ID_WAIT_MS    2u    /* a panel that asks for time, or answers in small parts */
#define ID_READS      3u    /* whole reads before "not read" */
/* no new request later than this; a good read takes about 15 ms of the 50 ms wait T3 */
#define ID_MAX_MS 100u

/* EDID base block */
#define EDID_LEN       128u
#define EDID_HEAD_LEN  8u    /* 00 FF FF FF FF FF FF 00 */
#define EDID_HEAD_EDGE 0x00u /* first and last header byte */
#define EDID_HEAD_FILL 0xFFu /* the six bytes between */
#define EDID_AT_ID     8u    /* maker id and product code, PID_ID_LEN bytes */
#define EDID_AT_TIMING 54u   /* the first descriptor = the preferred timing */
/* in it: bytes 0-1 the pixel clock (0: not a timing), then the active size; the places in id_raw */
#define TIMING_W_LO  (PID_ID_LEN + 2u)
#define TIMING_W_HI  (PID_ID_LEN + 4u) /* bits 7:4 = width bits 11:8 */
#define TIMING_H_LO  (PID_ID_LEN + 5u)
#define TIMING_H_HI  (PID_ID_LEN + 7u) /* bits 7:4 = height bits 11:8 */
#define TIMING_HI(b) ((uint8_t)((uint8_t)(b) >> 4))

/* L12: the state of the check (crt0 clears it: nothing read) */
static struct panel_facts XDATA pf_state;
static uint8_t XDATA id_raw[PID_RAW_LEN]; /* the id, then the first bytes of the timing */
static uint8_t XDATA id_pos;              /* bytes of the running read taken so far */
static uint8_t XDATA id_sum;              /* their sum */
static uint8_t XDATA id_reads;            /* whole reads left */
static uint8_t XDATA id_other;            /* good reads that named another panel */
static uint16_t XDATA id_t0;

/* the resolution, when the panel names one: for a panel file without an id */
static uint8_t size_check(void)
{
	if (id_raw[PID_ID_LEN] == 0u && id_raw[PID_ID_LEN + 1u] == 0u)
		return PID_NO_SIZE;
	if (id_raw[TIMING_W_LO] == LO8(panel.h_active) &&
	    TIMING_HI(id_raw[TIMING_W_HI]) == HI8(panel.h_active) &&
	    id_raw[TIMING_H_LO] == LO8(panel.v_active) &&
	    TIMING_HI(id_raw[TIMING_H_HI]) == HI8(panel.v_active))
		return PID_MATCH;
	return PID_OTHER;
}

STATIC_ASSERT(PANEL_ID_LEN == PID_ID_LEN, "an id of the panel file is as long as the one read");

/*
 * against the ids of the panel file, panel.id: 0 = no more, and no maker's id begins with 0. The
 * last place may hold the one the owner's silma.conf adds (make ACCEPT_ID=)
 */
static uint8_t id_check(void)
{
	uint8_t n;
	uint8_t i;

	if (panel.id[0] == 0u)
		return size_check();
	for (n = 0u; n < PANEL_IDS * PANEL_ID_LEN; n += PANEL_ID_LEN) {
		for (i = 0u; i < PANEL_ID_LEN; i++) {
			if (id_raw[i] != panel.id[(uint8_t)(n + i)])
				break;
		}
		if (i == PANEL_ID_LEN)
			return PID_MATCH;
	}
	return PID_OTHER;
}

#if SILMA_LAB /* D8C0-D8FF is the LAB block */
#define id_export(result) ((void)(result))
#else
/* the record for the debug slave; no decision reads it */
static void id_export(uint8_t result)
{
	uint8_t i;

	st_pid[PID_MAGIC] = 'I';
	st_pid[PID_MAGIC + 1u] = 'D';
	st_pid[PID_RESULT] = result;
	for (i = 0u; i < PID_RAW_LEN; i++)
		st_pid[(uint8_t)(PID_RAW + i)] = id_raw[i];
}
#endif

static void id_result(uint8_t result)
{
	pf_state.check = (result <= PID_OTHER) ? result : PANEL_CHECK_UNREAD;
	id_export(result);
}

/*
 * the next bytes of the block; returns 0 when it is broken (header or checksum). No bool here
 * and in id_begin(): the DP images have no RAM bit left
 */
static uint8_t id_take(void)
{
	uint8_t i;
	uint8_t b;

	for (i = 0u; i < aux_got && id_pos < EDID_LEN; i++) {
		b = aux_rbuf[i];
		id_sum = (uint8_t)(id_sum + b);
		if (id_pos < EDID_HEAD_LEN) {
			if (b != ((id_pos == 0u || id_pos == EDID_HEAD_LEN - 1u) ? EDID_HEAD_EDGE :
										   EDID_HEAD_FILL))
				return 0u;
		} else if (id_pos < EDID_AT_ID + PID_ID_LEN) {
			id_raw[(uint8_t)(id_pos - EDID_AT_ID)] = b;
		} else if (id_pos >= EDID_AT_TIMING &&
			   id_pos < EDID_AT_TIMING + (PID_RAW_LEN - PID_ID_LEN)) {
			id_raw[(uint8_t)(id_pos - (EDID_AT_TIMING - PID_ID_LEN))] = b;
		}
		id_pos++;
	}
	return (id_pos < EDID_LEN || id_sum == 0u) ? 1u : 0u;
}

/* a new series of whole reads */
static void id_begin(uint8_t other)
{
	id_other = other;
	id_reads = ID_READS;
	id_t0 = k_now16();
	pnl_go(S_ID_PTR);
}

/*
 * the check is over: one read of the eDP version (DPCD 0x700) inside the wait T3. It is a fact for
 * the page "About": without an answer the row keeps its dashes and the bring-up goes on, and an
 * engine that is stuck gets no further request
 */
static void id_end(void)
{
	if (pnl.aux_res == AUX_STUCK)
		pnl_go(S_T3);
	else
		pnl_aux_go(AUX_NATIVE_RD, DPCD_EDP_REV, 1u, 0u, S_ID_REV, S_T3);
}

/* a good block is in: go on, read once more, or take the supply away */
static void id_decide(void)
{
	uint8_t result = id_check();

	if (result == PID_OTHER && id_other == 0u) {
		id_begin(1u); /* one read is no reason to go dark: a second one has to agree */
		return;
	}
	id_result(result);
	if (result == PID_OTHER)
		pnl_fault_off(E_PANEL_ID);
	else
		id_end();
}

void pnl_id_step(void) BANKED
{
	uint8_t n;

	switch (pnl.step) {
	case S_ID:
		/* another power-on: maybe another panel */
		pf_state.have &= (uint8_t)~PANEL_HAVE_DPCD;
		id_begin(0u);
		break;
	case S_ID_PTR:
		id_pos = 0u;
		id_sum = 0u;
		aux_wbuf[0] = 0u; /* read from address 00 on */
		pnl_aux_go(AUX_I2C_WR_MOT, EDID_I2C_ADDR, 1u, 0u, S_ID_READ, S_ID_AGAIN);
		break;
	case S_ID_READ:
		n = (uint8_t)(EDID_LEN - id_pos);
		if (n > AUX_MAX)
			n = AUX_MAX;
		pnl_aux_go((id_pos >= EDID_LEN - AUX_MAX) ? AUX_I2C_RD : AUX_I2C_RD_MOT,
			   EDID_I2C_ADDR, n, 0u, S_ID_GOT, S_ID_GOT);
		break;
	case S_ID_GOT:
		/* the bytes that came count, also of a request that did not end well */
		if (id_take() == 0u)
			pnl_go(S_ID_AGAIN);
		else if (id_pos == EDID_LEN)
			id_decide();
		else if (pnl.aux_res == AUX_OK)
			pnl_go(S_ID_READ);
		else if ((pnl.aux_res == AUX_DEFER || pnl.aux_res == AUX_SHORT) &&
			 pnl_since(id_t0) < ID_MAX_MS)
			pnl_wait_ms(S_ID_READ, ID_WAIT_MS);
		else
			pnl_go(S_ID_AGAIN);
		break;
	case S_ID_AGAIN: /* no answer, or a broken block */
		id_reads--;
		if (id_reads != 0u && pnl.aux_res != AUX_STUCK && pnl_since(id_t0) < ID_MAX_MS) {
			pnl_wait_ms(S_ID_PTR, ID_WAIT_MS);
			break;
		}
		id_result(PID_NOT_READ);
		id_end(); /* the panel gives no readable data: the bring-up goes on */
		break;
	case S_ID_REV:
		panel_facts_dpcd(&pf_state, aux_rbuf[0]);
		pnl_go(S_T3);
		break;
	default:
		break;
	}
}

void pnl_off_end(void) BANKED
{
	pnl_lab_park_unset();
	if (pnl.off_req != 0u || pnl.held != 0u) {
		pnl.off_req = 0u;
		pnl.held = 1u;
		pnl_lab_park_req_clear();
		pnl_set_state(PS_HELD_OFF);
		pnl_rest();
		return;
	}
	if (pnl.fault_path != 0u) {
		if (pnl.fails >= FAILS_MAX || pnl.last_err == E_PANEL_ID) {
			/* another panel: no second try, its error stays (spec/edp/panel_id.md) */
			if (pnl.last_err != E_PANEL_ID)
				pnl_error(E_RETRY_LIMIT);
			pnl_lab_park_req_clear();
			pnl_set_state(PS_FAULT);
			pnl_rest();
			return;
		}
		/* 1 s, 2 s, 4 s before bring-up 2, 3, 4 */
		pnl.backoff = (uint16_t)(PERIOD_MS << (uint8_t)(pnl.fails - 1u));
	} else {
		pnl.backoff = 0u;
	}
	pnl_set_state(PS_OFF_WAIT);
	pnl_go(S_OFFWAIT);
}

const struct panel_facts XDATA *svc_panel_facts(void) BANKED
{
	/*
	 * the training set-up writes the profile's rate code and lane count and has no lower-rate
	 * retry (svc_panel_lt.c): while the video runs they are the trained link
	 */
	if (pnl_video_running())
		panel_facts_link(&pf_state, panel.link_rate, panel.lanes);
	else
		pf_state.have &= (uint8_t)~PANEL_HAVE_LINK;
	return &pf_state;
}
