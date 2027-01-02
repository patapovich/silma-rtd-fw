// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the DDC/CI driver (ip/dbgslave/dbgslave_ci.c) against a slave that lives in bus
 * time: every register access takes some us, and the host's bytes come meanwhile. The slave has one
 * buffer, which a new write empties, and one STOP flag for writes and reads. Messages come as fast
 * as a host can send them, at every phase (spec/ddcci/README.md "Fast messages"). In an image with
 * the DP receiver also with the host behind the AUX channel. Runs from the repo root.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "port/compiler.h"
#include "chip_fields.h"

uint8_t *model(uint16_t a);
#define REG8(a) (*model((uint16_t)(a)))

/* kernel/kshared.h declares SDCC bit variables the host compiler has no type for */
#define SILMA_KERNEL_KSHARED_H
static uint8_t k_dbg_open, k_dbg_req;

#include "ip/dbgslave/dbgslave_ci.c"

#include "tests/host/expect.h"

#define SUB_I     DDC_DBG_STATUS_SUB_I_MASK
#define STOP_I    DDC_DBG_STATUS_STOP_I_MASK
#define BYTE_US   90u  /* one byte at 100 kHz */
#define AUX_US    400u /* the same behind the AUX channel: 3.6 ms a message of the update tool */
#define ACCESS_US 2u   /* one register access and the code around it */
#define EVENTS    400u
#define RUNS      3000u

enum {
	HOST_WRITE,
	HOST_SUB,
	HOST_DATA,
	HOST_STOP,
	HOST_READ
};

static struct {
	unsigned long t;
	uint8_t what;
	uint8_t v;
} ev[EVENTS];
static unsigned int ev_n, ev_at;

static unsigned long us;
static uint8_t mem[0x10000];
static uint8_t flags, sub_in, fifo[64], cell;
static unsigned int fifo_n, torn;
static uint16_t last; /* the register whose cell the driver may have written since */
static bool writing;  /* a host write is on the bus */
static uint8_t reply[64], host_got[16];
static unsigned int reply_n, reads;

/* the access before this one, if it was a write */
static void written(void)
{
	if (last == DDC_DBG_STATUS_REG) {
		flags &= cell;
	} else if (last == DDC_DBG_DATA_OUT_REG) {
		if (reply_n < sizeof(reply))
			reply[reply_n++] = cell;
	} else if (last == DDC_DBG_BUF_CTRL_REG &&
		   (mem[last] & DDC_DBG_BUF_CTRL_RST_DATA_BUF_MASK) != 0u) {
		mem[last] &= (uint8_t)~DDC_DBG_BUF_CTRL_RST_DATA_BUF_MASK;
		torn += writing && fifo_n != 0u;
		fifo_n = 0u;
		reply_n = 0u;
	}
	last = 0u;
}

#if SILMA_DP
static bool aux;      /* the host is the one behind the AUX channel */
static bool aux_lost; /* the slave went to another channel during its write */

/*
 * the write of that host goes nowhere: FF22 names another channel, now or at an earlier byte of it.
 * At its start the chip's own switch takes the slave there, if that is on
 */
static bool elsewhere(bool begins)
{
	if (!aux)
		return false;
	if (begins) {
		aux_lost = false;
		if ((mem[DDC_DBG_BUF_CTRL_REG] & DDC_DBG_BUF_CTRL_DDC_CH_AUTO_SWITCH_EN_MASK) != 0u)
			mem[DDC_DBG_CH_SEL_REG] = DDC_DBG_CH_SEL_CH_SEL_DDC0;
	}
	if (mem[DDC_DBG_CH_SEL_REG] != DDC_DBG_CH_SEL_CH_SEL_DDC0)
		aux_lost = true;
	return aux_lost;
}
#else
#define elsewhere(begins) ((begins) && false)
#endif

/* what the host did until now */
static void bus(void)
{
	written();
	for (; ev_at < ev_n && ev[ev_at].t <= us; ev_at++) {
		if (elsewhere(ev[ev_at].what == HOST_WRITE))
			continue;
		switch (ev[ev_at].what) {
		case HOST_WRITE:
			writing = true;
			fifo_n = 0u;
			reply_n = 0u;
			break;
		case HOST_SUB:
			sub_in = ev[ev_at].v;
			flags |= SUB_I;
			break;
		case HOST_DATA:
			/* while the MCU writes the buffer a byte of the host is lost */
			if ((mem[DDC_DBG_BUF_CTRL_REG] & DDC_DBG_BUF_CTRL_DATA_BUF_WEN_MASK) != 0u)
				torn++;
			else if (fifo_n < sizeof(fifo))
				fifo[fifo_n++] = ev[ev_at].v;
			break;
		case HOST_READ:
			memcpy(host_got, reply, sizeof(host_got));
			reads += reply_n != 0u;
			break;
		default:
			writing = false;
			flags |= STOP_I;
			break;
		}
	}
}

uint8_t *model(uint16_t a)
{
	written();
	us += ACCESS_US;
	/* an interrupt handler between two accesses */
	if (rand() % 200 == 0)
		us += (unsigned long)(rand() % 60);
	bus();
	last = a;
	switch (a) {
	case DDC_DBG_STATUS_REG:
		cell = flags;
		return &cell;
	case DDC_DBG_SUB_IN_REG:
		cell = sub_in;
		return &cell;
	case DDC_DBG_DATA_OUT_REG:
		return &cell;
	case DDC_DBG_STATUS2_REG:
		mem[a] = (uint8_t)((mem[a] & ~DDC_DBG_STATUS2_IIC_BUF_EMPTY_MASK) |
				   (fifo_n == 0u ? DDC_DBG_STATUS2_IIC_BUF_EMPTY_MASK : 0u));
		return &mem[a];
	case DDC_DBG_DATA_IN_REG:
		cell = 0xFFu;
		if (fifo_n != 0u) {
			cell = fifo[0];
			fifo_n--;
			memmove(fifo, fifo + 1, fifo_n);
		}
		return &cell;
	default:
		return &mem[a];
	}
}

/* the host's side: a list of what it does and when */
static unsigned long at; /* us: the end of the host's last transfer */
static unsigned int byte_us = BYTE_US;

static void host(uint8_t what, uint8_t v, unsigned long t)
{
	if (ev_n == EVENTS) {
		EXPECT(false, "%s", "the list of the host is full");
		return;
	}
	ev[ev_n].t = t;
	ev[ev_n].what = what;
	ev[ev_n++].v = v;
}

/* @n bytes behind the first one, 0x51; @gap us after the transfer before */
static void host_write(const uint8_t *m, unsigned int n, unsigned long gap)
{
	unsigned int i;

	at += gap;
	host(HOST_WRITE, 0u, at);
	at += 2u * byte_us;
	host(HOST_SUB, 0x51u, at);
	for (i = 0u; i < n; i++) {
		at += byte_us;
		host(HOST_DATA, m[i], at);
	}
	at += byte_us / 9u;
	host(HOST_STOP, 0u, at);
}

static void host_set(uint8_t code, uint8_t v, unsigned long gap)
{
	uint8_t m[6] = { 0x84u, 0x03u, code, 0u, v, 0u };

	m[5] = (uint8_t)(0x6Eu ^ 0x51u ^ 0x84u ^ 0x03u ^ code ^ v);
	host_write(m, sizeof(m), gap);
}

static void host_get(uint8_t code, unsigned long gap)
{
	uint8_t m[4] = { 0x82u, 0x01u, code, 0u };

	m[3] = (uint8_t)(0x6Eu ^ 0x51u ^ 0x82u ^ 0x01u ^ code);
	host_write(m, sizeof(m), gap);
}

static void host_read(unsigned long gap)
{
	at += gap;
	host(HOST_READ, 0u, at);
	at += 12u * BYTE_US;
	host(HOST_STOP, 0u, at);
}

/* the firmware's side: the kernel's pass with the service's two timers */
static unsigned int taken, dropped, ends, now_in[256], gets;

static bool checksum_right(unsigned int n)
{
	uint8_t c = 0x6Eu ^ 0x51u;
	unsigned int i;

	if (n < 3u || dbgslave_ci_sub != 0x51u || dbgslave_ci_buf[0] != (0x80u | (n - 2u)))
		return false;
	for (i = 0u; i < n; i++)
		c ^= dbgslave_ci_buf[i];
	return c == 0u;
}

static void served(unsigned int n)
{
	uint8_t a[4] = { 0x6Eu, 0x80u, 0xBEu, 0u };

	us += 300u; /* the checks of a message */
	if (n > DBGSLAVE_CI_DEPTH || !checksum_right(n)) {
		dropped++;
		dbgslave_ci_reply(a, 3u);
		return;
	}
	taken++;
	if (dbgslave_ci_buf[1] == 0x03u) {
		now_in[dbgslave_ci_buf[2]] = dbgslave_ci_buf[4];
		us += (unsigned long)(rand() % 300);
		return;
	}
	gets++;
	a[1] = dbgslave_ci_buf[2];
	a[2] = (uint8_t)now_in[a[1]];
	dbgslave_ci_reply(a, 3u);
}

/* until @end; a pass takes at most @longest us; @news: a pass looks for a finished transfer */
static void firmware(unsigned long end, unsigned int longest, bool news)
{
	unsigned long due = us + 5000u;
	uint8_t n;

	while (us < end) {
		us += 20u + (unsigned long)rand() % longest;
		bus();
		if (us < due && !(news && DBGSLAVE_CI_NEWS()))
			continue;
		n = dbgslave_ci_poll();
		if (us >= due)
			due = us + 5000u;
		if (n == DBGSLAVE_CI_AGAIN)
			due = us + 1000u * DBGSLAVE_CI_AGAIN_MS;
		else if (n == DBGSLAVE_CI_READ)
			ends++;
		else if (n != 0u)
			served(n);
	}
	written();
}

static void fresh(void)
{
	unsigned int i;

	for (i = 0u; i < sizeof(mem); i++)
		mem[i] = 0u;
	memset(now_in, 0, sizeof(now_in));
	memset(host_got, 0, sizeof(host_got));
	k_dbg_open = 0u;
	k_dbg_req = 0u;
	ev_n = 0u;
	ev_at = 0u;
	us = 0u;
	last = 0u;
	flags = 0u;
	fifo_n = 0u;
	reply_n = 0u;
	writing = false;
	torn = 0u;
	taken = 0u;
	dropped = 0u;
	ends = 0u;
	gets = 0u;
	reads = 0u;
	mem[DDC_DBG_ADDR_REG] = DDC_DBG_ADDR_IIC_ADDR_DEBUG;
	EXPECT(dbgslave_to_ci() == E_OK, "%s", "the slave is free");
	at = 1000u + (unsigned long)rand() % 7000u;
}

#define PASS_US 400u /* the longest pass of a main loop with nothing else to do */

static void nothing_lost(void)
{
	unsigned int i, k, lost = 0u, bad = 0u, answers = 0u, late_ones = 0u;

	for (i = 0u; i < RUNS; i++) {
		unsigned long gap = 500u + (unsigned long)rand() % 3000u;

		/* ten Sets, another code, a Get of it: each is in force, in its order */
		fresh();
		for (k = 0u; k < 10u; k++)
			host_set(0x10u, (uint8_t)(k + 1u), gap);
		host_set(0x12u, 77u, gap);
		host_get(0x12u, gap);
		host_read(40000u);
		firmware(at + 20000u, PASS_US, true);
		lost += now_in[0x10] != 10u || now_in[0x12] != 77u || gets != 1u;
		bad += dropped + torn;
		answers += reads == 1u && host_got[0] == 0x6Eu && host_got[1] == 0x12u &&
			   host_got[2] == 77u;
		late_ones += taken != 12u;
	}
	EXPECT(lost == 0u && bad == 0u && answers == RUNS,
	       "%u of %u runs lost a message, %u torn or dropped, %u answers", lost, RUNS, bad,
	       answers);
	EXPECT(late_ones == 0u, "%u runs did not take every message", late_ones);
}

/*
 * Passes of up to 9 ms and less than 0.5 ms between the messages: some Sets go under, the last of
 * all never does, and no answer goes into a write. A write that empties the buffer between the two
 * accesses that read a byte costs the message before it its last byte: that one is dropped
 */
static void last_one_wins(void)
{
	unsigned int i, k, lost = 0u, bad = 0u, drops = 0u, short_of = 0u;

	for (i = 0u; i < RUNS; i++) {
		unsigned long gap = 100u + (unsigned long)rand() % 2000u;

		fresh();
		for (k = 0u; k < 12u; k++)
			host_set(0x10u, (uint8_t)(k + 1u), gap);
		firmware(at + 40000u, (i & 1u) != 0u ? 9000u : PASS_US, true);
		lost += now_in[0x10] != 12u;
		bad += torn;
		drops += dropped;
		short_of += taken < 12u;
	}
	EXPECT(lost == 0u && bad == 0u, "the last Set lost in %u of %u runs, %u torn", lost, RUNS,
	       bad);
	EXPECT(drops < RUNS / 50u, "%u messages dropped", drops);
	EXPECT(short_of > RUNS / 4u, "%s", "the long passes cost nothing: the test shows nothing");
}

/* the STOP of a read, or of a probe of one byte, stands when the next request is half there */
static void stale_stop(void)
{
	unsigned int i, lost = 0u, bad = 0u;

	for (i = 0u; i < RUNS; i++) {
		unsigned long gap = 50u + (unsigned long)rand() % 1500u;

		fresh();
		host_get(0x10u, 0u);
		host_read(40000u);
		host_set(0x10u, 33u, gap);
		host_write(NULL, 0u, 30000u);
		host_get(0x10u, gap);
		host_read(40000u);
		firmware(at + 20000u, PASS_US, (i & 1u) != 0u);
		lost += now_in[0x10] != 33u || gets != 2u || reads != 2u || host_got[2] != 33u;
		bad += dropped + torn;
	}
	EXPECT(lost == 0u && bad == 0u, "%u of %u runs lost a request, %u torn or dropped", lost,
	       RUNS, bad);
}

/* what is no message: dropped once, with the null message for its host */
static void no_message(void)
{
	static const uint8_t junk[] = { 0x84u, 0x03u, 0x10u };
	static const uint8_t more[] = { 0x82u, 0x01u, 0x10u, 0xACu, 0x55u };
	static const uint8_t longest[18] = { 0x90u, 0xE2u };
	static const struct {
		const uint8_t *m;
		unsigned int n;
	} is[] = { { junk, sizeof(junk) }, { more, sizeof(more) }, { longest, sizeof(longest) } };
	unsigned int i, k;

	for (i = 0u; i < 3u * 200u; i++) {
		k = i % 3u;
		fresh();
		host_write(is[k].m, is[k].n, 0u);
		host_read(40000u);
		host_set(0x10u, 5u, 1000u);
		firmware(at + 20000u, PASS_US, true);
		EXPECT(dropped == 1u && taken == 1u && now_in[0x10] == 5u,
		       "kind %u: %u dropped, %u taken", k, dropped, taken);
		EXPECT(reads == 1u && host_got[1] == 0x80u && host_got[2] == 0xBEu,
		       "kind %u: %02X %02X is no null message", k, host_got[1], host_got[2]);
	}
}

/* news are a finished transfer at 0x37, never one at 0x35 */
static void news(void)
{
	fresh();
	EXPECT(!DBGSLAVE_CI_NEWS(), "%s", "nothing came");
	host_get(0x10u, 0u);
	us = at + 1u;
	EXPECT(DBGSLAVE_CI_NEWS(), "%s", "a message came");
	mem[DDC_DBG_ADDR_REG] = DDC_DBG_ADDR_IIC_ADDR_DEBUG;
	EXPECT(!DBGSLAVE_CI_NEWS(), "%s", "a transfer at 0x35 is for INT1");
	written();
}

#if SILMA_DP
/*
 * A host behind the AUX channel sends Sets with the pause of the update tool, 12 ms, or any up to
 * the 50 ms of DDC/CI 1.1; the passes take up to 5 ms. A write during which the slave goes to
 * another channel is lost, so the channel stays; after the last one the other host gets it back
 */
static void aux_host(void)
{
	unsigned int i, k, lost = 0u, kept = 0u;

	aux = true;
	byte_us = AUX_US;
	for (i = 0u; i < RUNS; i++) {
		unsigned long gap = 12000u;

		if ((i & 1u) != 0u)
			gap += (unsigned long)rand() % 38000u;
		fresh();
		for (k = 0u; k < 12u; k++)
			host_set(0x10u, (uint8_t)(k + 1u), gap);
		firmware(at + 8000u, 5000u, true);
		lost += taken != 12u || dropped != 0u || now_in[0x10] != 12u;
		firmware(at + 150000u, 5000u, true);
		kept += mem[DDC_DBG_CH_SEL_REG] != DDC_DBG_CH_SEL_CH_SEL_DDC1;
	}
	aux = false;
	byte_us = BYTE_US;
	EXPECT(lost == 0u, "%u of %u runs lost a message of the host behind AUX", lost, RUNS);
	EXPECT(kept == 0u, "%u runs kept the channel from the other host", kept);
}
#else
#define aux_host() ((void)0)
#endif

#if HDMI2_IMAGE
/* one Set of the host at the second connector, whole, if the slave goes there */
static bool far_set(void)
{
	static const uint8_t m[] = { 0x84u, 0x03u, 0x10u, 0x00u, 0x2Au, 0x82u };

	written();
	if ((mem[DDC_DBG_BUF_CTRL_REG] & DDC_DBG_BUF_CTRL_DDC_CH_AUTO_SWITCH_EN_MASK) != 0u)
		mem[DDC_DBG_CH_SEL_REG] = DDC_DBG_CH_SEL_CH_SEL_DDC3;
	if (mem[DDC_DBG_CH_SEL_REG] != DDC_DBG_CH_SEL_CH_SEL_DDC3)
		return false;
	memcpy(fifo, m, sizeof(m));
	fifo_n = sizeof(m);
	sub_in = 0x51u;
	flags |= SUB_I | STOP_I;
	return true;
}

/*
 * @each Sets between two ticks there, all served at once: a host that makes no pause gives the
 * slave back to the first connector for CH_REST_POLLS ticks, one that pauses keeps its turns
 */
static void far_host(unsigned int each, unsigned int every, bool pauses)
{
	unsigned int i, k, shut = 0u, longest = 0u;

	fresh();
	for (i = 0u; i < 1000u; i++) {
		bool there = true;

		for (k = 0u; k < each && i % every == 0u; k++) {
			there = far_set();
			if (there)
				EXPECT(dbgslave_ci_poll() == 6u, "Set %u of tick %u", k, i);
			(void)dbgslave_ci_poll();
		}
		shut = there ? 0u : shut + 1u;
		if (shut > longest)
			longest = shut;
		(void)dbgslave_ci_poll();
		(void)dbgslave_ci_far_busy();
	}
	EXPECT(pauses ? longest == 0u : longest + 1u >= CH_REST_POLLS,
	       "%u Sets each %u ticks: shut for %u ticks at most", each, every, longest);
}

static void far_hosts(void)
{
	far_host(4u, 1u, false);
	far_host(4u, 3u, true);
}
#else
#define far_hosts() ((void)0)
#endif

int main(void)
{
	srand(723u);
	far_hosts();
	news();
	nothing_lost();
	last_one_wins();
	aux_host();
	stale_stop();
	no_message();
	return expect_summary("dbgslave_ci");
}
