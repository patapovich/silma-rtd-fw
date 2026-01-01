// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the panel check svc/svc_panel_id.c (spec/edp/panel_id.md) against a made-up panel on
 * the I2C-over-AUX channel. Built three times: ids in the panel file (TEST_IDS=1), the same and one
 * more id of the owner (make ACCEPT_ID=), or none: then the resolution counts. The panel of the
 * image and one failed or broken read in every place: the bring-up goes on. Another panel: supply
 * off, after two reads that agree. No readable data, no answer, a stuck engine, data without a
 * size: the bring-up goes on, in bounded time. Every request on the channel: the one address byte
 * 00, else reads at 0x50, the last one without "more to come". Then one native read of the eDP
 * version (DPCD 0x700): its value on the info page, or dashes when it fails, and the bring-up goes
 * on either way.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "port/compiler.h"
#include "tests/host/expect.h"

#include "lib/panel.h"

/* the block of the image with the ids of this test in place of the panel file's */
static const uint8_t test_ids[PANEL_IDS * PANEL_ID_LEN] = {
#if TEST_IDS
	0x61,        0x10, 0xF0, 0xD0, /* "XHP D0F0": another version of the panel */
	0x06,        0x10, 0x16, 0xC1, /* "APP C116" */
#endif
#ifdef TEST_ACCEPT
	[12] = 0x61, 0x10, 0x33, 0x01, /* what make ACCEPT_ID= puts there */
#endif
};

static struct panel_profile test_panel;

static void panel_take(void)
{
	test_panel = panel;
	memcpy(test_panel.id, test_ids, sizeof(test_ids));
}

#define panel test_panel

/* kernel/kshared.h holds SDCC bits and fixed places: the one record this file writes */
#define SILMA_KERNEL_KSHARED_H
#include "lib/records.h"
static volatile uint8_t st_pid[PID_SIZE];

#include "svc/svc_panel_id.c"

#define OWN_W ((unsigned int)panel.h_active)
#define OWN_H ((unsigned int)panel.v_active)
#define EXPECT_EQ(a, b)                                                            \
	EXPECT((unsigned long)(a) == (unsigned long)(b), "%s = %lu, want %lu", #a, \
	       (unsigned long)(a), (unsigned long)(b))

struct panel_state PDATA pnl;
struct aux_request PDATA aux_rq;
uint8_t XDATA aux_wbuf[AUX_MAX];
uint8_t XDATA aux_rbuf[AUX_MAX];
uint8_t XDATA aux_got;

/* the made-up panel */
static uint8_t edid[128];
static unsigned int at;       /* its address pointer */
static unsigned int part;     /* bytes a request gives at most */
static unsigned int requests; /* requests so far */
static int bad_from, bad_n;   /* requests bad_from .. + bad_n - 1 end with bad_res */
static uint8_t bad_res;
static uint8_t rev_res;    /* how the read of the eDP version ends */
static uint8_t rev;        /* the version code the panel has */
static unsigned int rev_n; /* reads of it in this bring-up */
static int flip;           /* this request gives one wrong byte; -1 none */

static uint16_t now_ms;
static uint8_t fault;
static uint8_t state;
static bool video;

uint16_t k_now16(void)
{
	return now_ms;
}

uint16_t pnl_since(uint16_t t)
{
	return (uint16_t)(now_ms - t);
}

bool pnl_video_running(void)
{
	return video;
}

void pnl_go(uint8_t next)
{
	pnl.step = next;
}

void pnl_wait_ms(uint8_t next, uint16_t ms)
{
	pnl.step = next;
	now_ms = (uint16_t)(now_ms + ms);
}

void pnl_error(uint8_t e)
{
	pnl.last_err = e;
}

void pnl_set_state(uint8_t s)
{
	state = s;
}

void pnl_rest(void)
{
	pnl.step = 0u;
}

void pnl_fault_off(uint8_t err)
{
	fault = err;
	pnl.step = S_OFF3;
}

void panel_facts_link(struct panel_facts XDATA *f, uint8_t code, uint8_t lanes) BANKED
{
	f->link_code = code;
	f->lanes = lanes;
	f->have |= PANEL_HAVE_LINK;
}

void panel_facts_dpcd(struct panel_facts XDATA *f, uint8_t edp_rev) BANKED
{
	f->edp_rev = edp_rev;
	f->have |= PANEL_HAVE_DPCD;
}

static void edid_sum(void)
{
	uint8_t sum = 0;
	int i;

	for (i = 0; i < 127; i++)
		sum = (uint8_t)(sum + edid[i]);
	edid[127] = (uint8_t)-sum;
}

static void edid_size(unsigned int w, unsigned int h)
{
	edid[56] = (uint8_t)w;
	edid[58] = (uint8_t)((w >> 8) << 4 | 0x3);
	edid[59] = (uint8_t)h;
	edid[61] = (uint8_t)((h >> 8) << 4 | 0x5);
	edid_sum();
}

static void edid_make(uint8_t prod_lo, unsigned int w, unsigned int h)
{
	memset(edid, 0, sizeof(edid));
	memset(&edid[1], 0xFF, 6);
	edid[8] = 0x06;
	edid[9] = 0x10;
	edid[10] = prod_lo;
	edid[11] = 0xC1;
	edid[54] = 0x02;
	edid[55] = 0x3A;
	edid_size(w, h);
}

void pnl_aux_go(uint8_t cmd, uint16_t addr, uint8_t n, uint8_t timed, uint8_t ok, uint8_t fail)
{
	int r;
	uint8_t i;

	if (cmd == AUX_NATIVE_RD) {
		EXPECT(addr == 0x700 && n == 1 && timed == 0, "native read %04X, %u", addr, n);
		EXPECT(pnl.aux_res != AUX_STUCK, "a request after a stuck engine");
		now_ms = (uint16_t)(now_ms + 1u);
		rev_n++;
		aux_rbuf[0] = rev_res == AUX_OK ? rev : 0xEE;
		pnl.aux_res = rev_res;
		pnl.step = rev_res == AUX_OK ? ok : fail;
		return;
	}
	r = (int)requests++;
	now_ms = (uint16_t)(now_ms + 1u);
	EXPECT(addr == 0x50, "address %02X", addr);
	EXPECT(timed == 0 && n >= 1 && n <= AUX_MAX, "timed %u n %u", timed, n);
	aux_got = 0;
	if (r >= bad_from && r < bad_from + bad_n) {
		pnl.aux_res = bad_res;
		if (bad_res == AUX_REPLY_TIMEOUT)
			now_ms = (uint16_t)(now_ms + 11u);
		pnl.step = fail;
		return;
	}
	if (cmd == AUX_I2C_WR_MOT) {
		EXPECT(n == 1 && aux_wbuf[0] == 0, "write of %u bytes, first %02X", n, aux_wbuf[0]);
		at = 0;
		pnl.aux_res = AUX_OK;
		pnl.step = ok;
		return;
	}
	EXPECT(cmd == (at + n >= 128 ? AUX_I2C_RD : AUX_I2C_RD_MOT), "command %02X at %u", cmd, at);
	for (i = 0; i < n && i < part; i++) {
		aux_rbuf[i] = at < 128 ? edid[at] : 0xEE;
		if (r == flip && i == 3)
			aux_rbuf[i] ^= 0x10;
		at++;
	}
	aux_got = i;
	pnl.aux_res = i == n ? AUX_OK : AUX_SHORT;
	pnl.step = i == n ? ok : fail;
}

static void panel_new(void)
{
	edid_make(0x16, OWN_W, OWN_H);
	part = AUX_MAX;
	bad_from = 0;
	bad_n = 0;
	flip = -1;
	rev_res = AUX_OK;
	rev = 0u;
}

/* one bring-up from S_ID to the step behind the check; the time it took */
static unsigned int run(void)
{
	uint16_t t0 = 0xFFF0; /* the tick counter wraps under way */
	unsigned int i;

	now_ms = t0;
	fault = 0;
	requests = 0;
	rev_n = 0;
	memset((void *)st_pid, 0, sizeof(st_pid));
	pnl.step = S_ID;
	for (i = 0; i < 2000 && pnl.step >= S_ID && pnl.step <= S_ID_REV; i++)
		pnl_id_step();
	EXPECT(i < 2000, "no end");
	return (uint16_t)(now_ms - t0);
}

/* the panel is lit: result @res on record, the info page shows @check */
static void goes_on(const char *what, uint8_t res, uint8_t check)
{
	unsigned int ms = run();

	EXPECT(pnl.step == S_T3 && fault == 0, "%s: step %u fault %02X", what, pnl.step, fault);
	EXPECT(st_pid[0] == 'I' && st_pid[1] == 'D' && st_pid[PID_RESULT] == res, "%s: result %u",
	       what, st_pid[PID_RESULT]);
	EXPECT(svc_panel_facts()->check == check, "%s: check %u", what, svc_panel_facts()->check);
	EXPECT(ms < 200, "%s: %u ms", what, ms);
	EXPECT(rev_n == (bad_n != 0 && bad_res == AUX_STUCK && pnl.aux_res == AUX_STUCK ? 0u : 1u),
	       "%s: %u reads of the eDP version", what, rev_n);
}

static void goes_dark(const char *what)
{
	(void)run();
	EXPECT(pnl.step == S_OFF3 && fault == E_PANEL_ID, "%s: step %u fault %02X", what, pnl.step,
	       fault);
	EXPECT(st_pid[PID_RESULT] == PID_OTHER, "%s: result %u", what, st_pid[PID_RESULT]);
	EXPECT(svc_panel_facts()->check == PANEL_CHECK_MISMATCH, "%s: check %u", what,
	       svc_panel_facts()->check);
	EXPECT(requests >= 18, "%s: %u requests: one read is not enough", what, requests);
	EXPECT(rev_n == 0u, "%s: the eDP version asked of a panel that stays dark", what);
}

static void test_known_pair(void)
{
	static const uint8_t bad[] = { AUX_NACK, AUX_DEFER, AUX_REPLY_TIMEOUT, AUX_SHORT };
	unsigned int keep;
	unsigned int b;
	int i;

	panel_new();
	goes_on("the panel", PID_MATCH, PANEL_CHECK_MATCH);
	EXPECT_EQ(requests, 9);
	EXPECT(memcmp((const void *)&st_pid[PID_RAW], &edid[8], 4) == 0, "id on record");
	EXPECT(memcmp((const void *)&st_pid[PID_RAW + 4], &edid[54], 8) == 0, "timing on record");
	/* one failed request, in every place */
	for (b = 0; b < sizeof(bad); b++)
		for (i = 0; i < 9; i++) {
			panel_new();
			bad_from = i;
			bad_n = 1;
			bad_res = bad[b];
			goes_on("one failed request", PID_MATCH, PANEL_CHECK_MATCH);
		}
	/* one wrong byte, in every part: the checksum or the header tells */
	for (i = 1; i < 9; i++) {
		panel_new();
		flip = i;
		goes_on("one wrong byte", PID_MATCH, PANEL_CHECK_MATCH);
	}
	/* a panel that answers in small parts: known, or its time is over; never dark */
	for (keep = 1; keep < 16; keep++) {
		panel_new();
		part = keep;
		(void)run();
		EXPECT(pnl.step == S_T3 && fault == 0, "parts of %u: step %u", keep, pnl.step);
		if (keep >= 8)
			EXPECT(st_pid[PID_RESULT] == PID_MATCH, "parts of %u: result %u", keep,
			       st_pid[PID_RESULT]);
	}
}

static void test_other_panel(void)
{
	int i;

	panel_new();
	edid_make(0x99, OWN_W - 128u, OWN_H - 456u);
	goes_dark("another panel");
	EXPECT_EQ(requests, 18);
	/* a failed request in between does not hide it */
	for (i = 0; i < 18; i++) {
		panel_new();
		edid_make(0x99, OWN_W - 128u, OWN_H - 456u);
		bad_from = i;
		bad_n = 1;
		bad_res = AUX_DEFER;
		goes_dark("another panel, one failed request");
	}
	panel_new();
	edid_make(0x99, OWN_W, OWN_H - 456u);
	goes_dark("another height");
#if TEST_IDS
	panel_new();
	edid_make(0x17, OWN_W, OWN_H);
	goes_dark("another id, same size");
	panel_new();
	edid_make(0x16, OWN_W - 128u, OWN_H - 456u); /* the id decides, not the size */
	goes_on("known id, another size", PID_MATCH, PANEL_CHECK_MATCH);
	panel_new();
	edid[8] = 0x61;
	edid[9] = 0x10;
	edid[10] = 0xF0;
	edid[11] = 0xD0;
	edid_sum();
	goes_on("the first id of the file", PID_MATCH, PANEL_CHECK_MATCH);
	panel_new();
	edid[8] = 0x61;
	edid[9] = 0x10;
	edid[10] = 0x33;
	edid[11] = 0x01;
	edid_sum();
#ifdef TEST_ACCEPT
	goes_on("the id the owner accepts", PID_MATCH, PANEL_CHECK_MATCH);
#else
	goes_dark("the same id without the owner's line");
#endif
#else
	panel_new();
	edid_make(0x99, OWN_W, OWN_H);
	goes_on("another id, no id in the file", PID_MATCH, PANEL_CHECK_MATCH);
	panel_new();
	edid[54] = 0;
	edid[55] = 0;
	edid_sum();
	goes_on("no size", PID_NO_SIZE, PANEL_CHECK_UNREAD);
#endif
	/* only one of two reads names another panel: no reason to go dark */
	panel_new();
	edid_make(0x99, OWN_W - 128u, OWN_H - 456u);
	bad_from = 9;
	bad_n = 1000;
	bad_res = AUX_NACK;
	goes_on("the second read does not come", PID_NOT_READ, PANEL_CHECK_UNREAD);
}

static void test_no_answer(void)
{
	static const uint8_t bad[] = { AUX_NACK, AUX_DEFER, AUX_REPLY_TIMEOUT, AUX_SHORT,
				       AUX_STUCK };
	unsigned int b;
	int i;

	for (b = 0; b < sizeof(bad); b++)
		for (i = 0; i < 9; i++) {
			panel_new();
			bad_from = i;
			bad_n = 1000;
			bad_res = bad[b];
			goes_on("no answer", PID_NOT_READ, PANEL_CHECK_UNREAD);
			if (bad[b] == AUX_STUCK) /* a second one would be the fault E_AUX_STUCK */
				EXPECT_EQ(requests, (unsigned int)i + 1u);
		}
	panel_new();
	edid[100] ^= 1; /* always broken */
	goes_on("broken data", PID_NOT_READ, PANEL_CHECK_UNREAD);
	EXPECT_EQ(requests, 27);
}

/* the eDP version: read at every power-on, a read that fails leaves nothing of the last one */
static void test_edp_rev(void)
{
	static const uint8_t bad[] = { AUX_NACK, AUX_DEFER, AUX_REPLY_TIMEOUT, AUX_SHORT,
				       AUX_STUCK };
	uint8_t i;

	for (i = 0u; i < sizeof(bad); i++) {
		panel_new();
		rev = (uint8_t)(i + 1u);
		goes_on("version", PID_MATCH, PANEL_CHECK_MATCH);
		EXPECT(svc_panel_facts()->have == PANEL_HAVE_DPCD, "version: not taken");
		EXPECT(svc_panel_facts()->edp_rev == rev, "version %u", svc_panel_facts()->edp_rev);
		rev_res = bad[i];
		goes_on("no version", PID_MATCH, PANEL_CHECK_MATCH);
		EXPECT(svc_panel_facts()->have == 0, "no version: %02X", svc_panel_facts()->have);
	}
}

static void test_facts(void)
{
	panel_new();
	rev_res = AUX_NACK;
	(void)run();
	video = true;
	EXPECT(svc_panel_facts()->have == PANEL_HAVE_LINK, "link");
	EXPECT(svc_panel_facts()->lanes == panel.lanes, "lanes");
	video = false;
	EXPECT(svc_panel_facts()->have == 0, "no link");
}

/* the end of a power-off after bring-up number fails */
static void off_end(uint8_t fault_path, uint8_t fails, uint8_t err)
{
	memset((void *)&pnl, 0, sizeof(pnl));
	pnl.fault_path = fault_path;
	pnl.fails = fails;
	pnl.last_err = err;
	state = 0xFF;
	pnl_off_end();
}

static void test_off_end(void)
{
	uint8_t n;

	/* another panel: the first time is the last one, and its error stays */
	off_end(1u, 1u, E_PANEL_ID);
	EXPECT(state == PS_FAULT && pnl.last_err == E_PANEL_ID, "other panel: state %u error %02X",
	       state, pnl.last_err);
	/* any other failure: 1 s, 2 s, 4 s, then no more */
	for (n = 1; n < FAILS_MAX; n++) {
		off_end(1u, n, E_LT_CR);
		EXPECT(state == PS_OFF_WAIT && pnl.step == S_OFFWAIT &&
			       pnl.backoff == 1000u << (n - 1u) && pnl.last_err == E_LT_CR,
		       "failure %u: state %u back-off %u", n, state, pnl.backoff);
	}
	off_end(1u, FAILS_MAX, E_LT_CR);
	EXPECT(state == PS_FAULT && pnl.last_err == E_RETRY_LIMIT, "the last failure: state %u",
	       state);
	/* an ordinary off, also one after an old fault of another panel, has no back-off */
	off_end(0u, 1u, E_PANEL_ID);
	EXPECT(state == PS_OFF_WAIT && pnl.backoff == 0u, "ordinary off: state %u", state);
	/* an off request holds it off, whatever ended it */
	memset((void *)&pnl, 0, sizeof(pnl));
	pnl.off_req = 1u;
	pnl_off_end();
	EXPECT(state == PS_HELD_OFF && pnl.held != 0u && pnl.off_req == 0u, "off request: state %u",
	       state);
}

int main(void)
{
	panel_take();
	test_off_end();
	test_known_pair();
	test_other_panel();
	test_no_answer();
	test_facts();
	test_edp_rev();
#ifdef TEST_ACCEPT
	return expect_summary("test_svc_panel_id (ids, one accepted)");
#else
	return expect_summary(TEST_IDS ? "test_svc_panel_id (ids)" : "test_svc_panel_id (size)");
#endif
}
