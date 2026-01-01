// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the LAB TMDS CRC-48 command C5 3D (spec/video/lab_tmds_crc.md,
 * spec/seq/rx_tmds_crc.tsv): the register verbs of ip/hdmi_rx/tmds_crc_lab.c on a fake register
 * file whose output port gives one result byte per read, and the state machine of
 * svc/svc_hdmi_tcrc_lab.c with a fake millisecond tick and an export block in host memory.
 * Cases: the start writes (unstable flag cleared, crcc 0 then 1, seen flags written 0), a result
 * after the done flag (six reads MSB first, unstable flag, wait, done count, stop), the timeout,
 * not locked, refused while running, the drop on a loss, and another LAB code left alone.
 *
 * Both files are included here with REG8() redirected to fake_reg(); the source paths can be
 * replaced (TCRC_IP_C, TCRC_SVC_C) to run the cases against a mutated copy.
 */
#include <string.h>
#include "hal/reg.h"
#include "tests/host/expect.h"

#define __at(a)
#define SILMA_LAB 1
/* kernel/kshared.h is target-only (bit variables, handler prototypes): the two names used here */
#define SILMA_KERNEL_KSHARED_H
#define X_LAB_TCRC 0xDB40u

#define A2     0x02A2u
#define A3     0x02A3u
#define A4     0x02A4u
#define A5     0x02A5u
#define A4_LOG 16

static uint8_t reg_a2;
static uint8_t reg_a3;
static uint8_t port[6];
static uint8_t port_reads;
static uint8_t a4_log[A4_LOG]; /* every access to A4 gets the next slot (a write lands there) */
static int a4_n;
static uint8_t other;

/* A4 accesses: a slot holding the last value, so a read sees the last write */
static uint8_t *fake_reg(uint16_t a)
{
	if (a == A2)
		return &reg_a2;
	if (a == A3)
		return &reg_a3;
	if (a == A5) {
		other = port_reads < sizeof(port) ? port[port_reads] : 0xEEu;
		port_reads++;
		return &other;
	}
	if (a == A4 && a4_n + 1 < A4_LOG) {
		a4_n++;
		a4_log[a4_n] = a4_log[a4_n - 1];
		return &a4_log[a4_n];
	}
	return &other;
}

#undef REG8
#define REG8(a) (*fake_reg((uint16_t)(a)))

static uint16_t now;
volatile uint8_t XDATA k_lab_req;
volatile uint8_t XDATA k_lab_arg1;
uint16_t k_now16(void)
{
	return now;
}

#ifndef TCRC_IP_C
#define TCRC_IP_C "ip/hdmi_rx/tmds_crc_lab.c"
#endif
#ifndef TCRC_SVC_C
#define TCRC_SVC_C "svc/svc_hdmi_tcrc_lab.c"
#endif
#include TCRC_IP_C
#include TCRC_SVC_C

static void reset(void)
{
	static const uint8_t crc[6] = { 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC };

	reg_a2 = 0x04u; /* de_inv_disable 1; the fake keeps written bits, so a clear shows as bit 1
			 */
	reg_a3 = 0u;
	memcpy(port, crc, sizeof(port));
	port_reads = 0u;
	memset(a4_log, 0, sizeof(a4_log));
	a4_log[0] = 0xF8u; /* every seen flag set */
	a4_n = 0;
	now = 1000u;
	memset(&tcrc, 0, sizeof(tcrc));
	svc_hdmi_tcrc_init();
}

static void post(uint8_t t)
{
	k_lab_req = DBG_CMD_LAB_TMDS_CRC;
	k_lab_arg1 = t;
}

static void test_init(void)
{
	reset();
	EXPECT(tcrc_blk[LAB_TCRC_TAG] == 'T' && tcrc_blk[LAB_TCRC_TAG + 1u] == 'C', "tag TC");
	EXPECT(tcrc_blk[LAB_TCRC_STATE] == LAB_TCRC_ST_IDLE, "idle after boot");
}

static void test_result(void)
{
	int i;

	reset();
	post(2u);
	svc_hdmi_tcrc_cmd(true);
	EXPECT(tcrc_blk[LAB_TCRC_SEQ] == 1u && tcrc_blk[LAB_TCRC_STATE] == LAB_TCRC_ST_RUN,
	       "running, seq 1 (state %u)", tcrc_blk[LAB_TCRC_STATE]);
	EXPECT(reg_a2 == 0x06u, "A2 write: unstable flag 1 (clear), de_inv_disable kept (%02X)",
	       reg_a2);
	EXPECT(a4_n == 2 && a4_log[1] == 0x04u && a4_log[2] == 0x05u,
	       "A4 = crcts << 1, then | crcc (n %d: %02X %02X)", a4_n, a4_log[1], a4_log[2]);
	now += 20u;
	svc_hdmi_tcrc_tick();
	EXPECT(tcrc_blk[LAB_TCRC_STATE] == LAB_TCRC_ST_RUN && port_reads == 0u, "no done: waits");
	reg_a3 = 0x80u;
	reg_a2 = 0x02u; /* the stream changed while it ran */
	now += 15u;
	svc_hdmi_tcrc_tick();
	EXPECT(tcrc_blk[LAB_TCRC_STATE] == LAB_TCRC_ST_DONE, "done (state %u)",
	       tcrc_blk[LAB_TCRC_STATE]);
	EXPECT(port_reads == 6u, "six port reads (%u)", port_reads);
	for (i = 0; i < 6; i++)
		EXPECT(tcrc_blk[LAB_TCRC_CRC + i] == port[i], "CRC byte %d MSB first", i);
	EXPECT(tcrc_blk[LAB_TCRC_A2] == 0x02u, "unstable flag exported");
	EXPECT(tcrc_blk[LAB_TCRC_WAIT] == 35u, "wait 35 ms (%u)", tcrc_blk[LAB_TCRC_WAIT]);
	EXPECT(tcrc_blk[LAB_TCRC_DONE] == 0u && tcrc_blk[LAB_TCRC_DONE + 1u] == 1u, "done count 1");
	EXPECT(a4_log[a4_n - 1] == 0x04u && tcrc_blk[LAB_TCRC_A4] == 0x04u,
	       "stop: A4 = crcts << 1, read back exported");
	EXPECT(tcrc_blk[LAB_TCRC_T] == 2u, "t exported");
	now += 5u;
	svc_hdmi_tcrc_tick();
	EXPECT(port_reads == 6u, "no read after the end");
}

static void test_timeout(void)
{
	reset();
	post(0u);
	svc_hdmi_tcrc_cmd(true);
	now += LAB_TCRC_WAIT_MAX - 1u;
	svc_hdmi_tcrc_tick();
	EXPECT(tcrc_blk[LAB_TCRC_STATE] == LAB_TCRC_ST_RUN,
	       "still waiting one ms before the bound");
	now += 1u;
	svc_hdmi_tcrc_tick();
	EXPECT(tcrc_blk[LAB_TCRC_STATE] == LAB_TCRC_ST_TIMEOUT, "timeout at the bound");
	EXPECT(tcrc_blk[LAB_TCRC_WAIT] == LAB_TCRC_WAIT_NONE && port_reads == 0u,
	       "no wait, no port read");
	EXPECT(a4_log[a4_n - 1] == 0x00u, "stopped");
}

static void test_unavail_refused_drop(void)
{
	int n;

	reset();
	post(1u);
	svc_hdmi_tcrc_cmd(false);
	EXPECT(tcrc_blk[LAB_TCRC_STATE] == LAB_TCRC_ST_UNAVAIL && a4_n == 0 && reg_a2 == 0x04u,
	       "not locked: state 5, no register written");
	post(1u);
	svc_hdmi_tcrc_cmd(true);
	n = a4_n;
	post(3u);
	svc_hdmi_tcrc_cmd(true);
	EXPECT(tcrc_blk[LAB_TCRC_STATE] == LAB_TCRC_ST_REFUSED && a4_n == n &&
		       tcrc_blk[LAB_TCRC_SEQ] == 3u && tcrc_blk[LAB_TCRC_T] == 1u,
	       "second while running: refused, seq 3, the running one untouched");
	svc_hdmi_tcrc_drop();
	EXPECT(tcrc_blk[LAB_TCRC_STATE] == LAB_TCRC_ST_DROPPED && a4_log[a4_n - 1] == 0x02u,
	       "loss: stopped, state 6");
	n = a4_n;
	svc_hdmi_tcrc_drop();
	svc_hdmi_tcrc_tick();
	EXPECT(a4_n == n && tcrc_blk[LAB_TCRC_STATE] == LAB_TCRC_ST_DROPPED, "idle: no-op");
	k_lab_req = DBG_CMD_LAB_LQ_HOST;
	svc_hdmi_tcrc_cmd(true);
	EXPECT(tcrc_blk[LAB_TCRC_SEQ] == 3u && a4_n == n, "another LAB code: untouched");
}

/* one command that ends with the done flag after dt ms; returns the exported wait */
static uint8_t run_done(uint16_t dt)
{
	post(0u);
	svc_hdmi_tcrc_cmd(true);
	reg_a3 = 0x80u;
	now += dt;
	svc_hdmi_tcrc_tick();
	reg_a3 = 0u;
	port_reads = 0u;
	return tcrc_blk[LAB_TCRC_WAIT];
}

static void test_edges(void)
{
	uint8_t w;

	reset();
	w = run_done(LAB_TCRC_WAIT_MAX);
	EXPECT(w == LAB_TCRC_WAIT_MAX && tcrc_blk[LAB_TCRC_STATE] == LAB_TCRC_ST_DONE,
	       "done at the bound: wait %u", w);
	w = run_done(LAB_TCRC_WAIT_MAX + 1u);
	EXPECT(w == LAB_TCRC_WAIT_NONE && tcrc_blk[LAB_TCRC_STATE] == LAB_TCRC_ST_DONE,
	       "a late look: done, wait saturated (%u)", w);
	EXPECT(tcrc_blk[LAB_TCRC_SEQ] == 2u && tcrc_blk[LAB_TCRC_DONE + 1u] == 2u,
	       "a new command taken after a result");
	tcrc_blk[LAB_TCRC_DONE] = 0x00u;
	tcrc_blk[LAB_TCRC_DONE + 1u] = 0xFFu;
	(void)run_done(1u);
	EXPECT(tcrc_blk[LAB_TCRC_DONE] == 0x01u && tcrc_blk[LAB_TCRC_DONE + 1u] == 0x00u,
	       "done count carries 00FF -> 0100");
	tcrc_blk[LAB_TCRC_DONE] = 0xFFu;
	tcrc_blk[LAB_TCRC_DONE + 1u] = 0xFFu;
	(void)run_done(1u);
	EXPECT(tcrc_blk[LAB_TCRC_DONE] == 0u && tcrc_blk[LAB_TCRC_DONE + 1u] == 0u,
	       "done count wraps FFFF -> 0000");
	post(0u);
	svc_hdmi_tcrc_cmd(true);
	now += LAB_TCRC_WAIT_MAX;
	svc_hdmi_tcrc_tick();
	post(0u);
	svc_hdmi_tcrc_cmd(true);
	EXPECT(tcrc_blk[LAB_TCRC_STATE] == LAB_TCRC_ST_RUN, "a new command taken after a timeout");
}

int main(void)
{
	test_edges();
	test_init();
	test_result();
	test_timeout();
	test_unavail_refused_drop();
	return expect_summary("test_tmds_crc");
}
