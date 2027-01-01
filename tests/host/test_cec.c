// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the CEC driver (spec/cec/README.md): the text of the Timer2 handler (hal/cec_isr.h),
 * the main side ip/cec/cec_soft.c and svc/svc_cec.c on a wired-AND line, in steps of 5 us with the
 * counter of Timer2 and a random wait before each handler run. Two other devices share the line: a
 * strict receiver, which checks every pulse against the limits of the standard and acknowledges,
 * and an initiator whose five times can be set to every corner of the limits. Receive at all
 * corners, acknowledge, send, tries, broadcast, arbitration lost and won, a full ring, cut frames,
 * a held line, the time limit, the kernel's own tick beside all of it.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* kernel/kshared.h holds SDCC bits and fixed places: what the driver uses of it */
#define SILMA_KERNEL_KSHARED_H
#define __at(a) /* placed by the linker on the target */
#include "kernel/dbg_cmd.h"
#include "kernel/k.h"
#include "lib/cec_words.h"
#include "lib/cec_tv.h"
#include "lib/settings_values.h"
#include "svc/svc.h"
#include "svc/svc_cec.h"
#include "svc/svc_hdmi_pwr.h"
#include "tests/host/expect.h"

/* the SFRs of Timer2 (chip_sfr.h declares them for SDCC only) */
static uint8_t TH2, TL2, RCAP2H, RCAP2L;
static uint8_t TF2;

/* the line of the simulation in place of the board's */
#define SILMA_BOARD_CEC_PIN_H
static bool bus_low, pulled;
#define BOARD_CEC_HIGH() (!bus_low)
#define BOARD_CEC_PULL() ((void)(pulled = true))
#define BOARD_CEC_FREE() ((void)(pulled = false))

#include "cec_isr_host.h"
#include "hal/cec_isr.h"

#include "ip/cec/cec_soft.c"

uint8_t XDATA cec_b_buf[CEC_BUF_SIZE]; /* kernel/xram_abs.c on the target */

#define STEP_US       5
#define COUNTS_PER_US (CHIP_MCU_RUN_KHZ / 12000.0)
#define LOG_FRAMES    16

/* ---- time and Timer2 */
static long now_us;
static double count;   /* the counter of Timer2 */
static long irq_at;    /* the pending overflow is served at this time, 0 = none */
static int late_max;   /* longest wait before a handler run, us */
static int late_burst; /* the length of the other handler's runs, 0 = none */
static long burst_at;  /* its next run */
static long burst_end;
static int burst_gap; /* mean time between two, ms */
static unsigned int ticks;

uint16_t k_now16(void)
{
	return (uint16_t)ticks;
}

/* ---- what the service sees of the display */
struct rx_pwr XDATA rxp;
static bool lit;
static unsigned int asked; /* EV_CEC posts */

bool svc_panel_bl_lit(void)
{
	return lit;
}

/* the settings store: the setting HDMI CEC of the debug command */
static unsigned int set_puts;
static uint8_t put_v;

uint8_t svc_set_put(uint8_t id, uint8_t v, uint8_t src)
{
	if (id == SV_CEC && src == SV_SRC_KEY)
		set_puts++;
	put_v = v;
	return 0u;
}

void k_post(uint8_t svc, uint8_t ev)
{
	EXPECT(svc == SVC_HDMI && ev == EV_CEC, "post %u to %u", ev, svc);
	asked++;
}

/* ---- the line */
struct frame {
	uint8_t len;
	uint8_t acks; /* acknowledged blocks (low in the acknowledge bit) */
	uint8_t d[20];
};

/* the strict receiver: every pulse inside the limits, frames kept, blocks to its address taken */
static struct {
	bool on, low, pull;
	uint8_t own;        /* 0xFF = acknowledges nothing */
	uint8_t nack_first; /* that many frames without an acknowledge */
	bool refuse;        /* a broadcast is refused */
	long fall, ack_until;
	int bit; /* -1 = waiting for a start bit */
	struct frame f;
	bool eom, take;
	struct frame got[LOG_FRAMES];
	int n;
	int errors;
	bool quiet; /* bad pulses are the test's own */
} rx;

/* the initiator with its five times */
struct times {
	int start_low, start_bit, one, zero, bit;
};

static const struct times NOMINAL = { 3700, 4500, 600, 1500, 2400 };

static struct {
	bool busy, pull, lost;
	struct times t;
	struct frame f;
	long t0;
	int bit;        /* -1 = start bit */
	int stop_after; /* bits sent before it falls silent, 0 = never */
	bool sent_low;
} tx;

static bool hold; /* a broken device holds the line */

static bool line_low(void)
{
	return pulled || rx.pull || tx.pull || hold;
}

static void rx_bad(const char *what, long v)
{
	if (rx.quiet)
		return;
	rx.errors++;
	EXPECT(0, "t=%ld: %s %ld us, bit %d of byte %u", now_us, what, v, rx.bit, rx.f.len);
}

static void rx_keep(void)
{
	if (rx.n < LOG_FRAMES)
		rx.got[rx.n] = rx.f;
	rx.n++;
	if (rx.nack_first != 0)
		rx.nack_first--;
	rx.bit = -1;
}

static bool within(long v, int lo, int hi)
{
	return v >= lo && v <= hi;
}

static void rx_step(void)
{
	bool low = line_low();
	long t;

	if (rx.pull && now_us >= rx.ack_until)
		rx.pull = false;
	if (low == rx.low)
		return;
	rx.low = low;
	if (low) {
		t = now_us - rx.fall;
		rx.fall = now_us;
		if (rx.bit < 0)
			return;
		if (rx.bit == 0 && rx.f.len != 0 && t > 2750) {
			/* no acknowledge, or cut by a handler: the sender stopped after a block */
			rx_keep();
			return;
		}
		if (rx.bit == 0 && rx.f.len == 0) {
			if (!within(t, 4300, 4700)) {
				rx_bad("start bit", t);
				rx.bit = -1;
				return;
			}
		} else if (!within(t, 2050, 2750)) {
			rx_bad("data bit", t);
			rx.bit = -1;
			return;
		}
		if (rx.bit == 9 && rx.take) {
			rx.pull = true;
			rx.ack_until = now_us + 1500;
		}
		return;
	}
	t = now_us - rx.fall;
	if (rx.bit < 0) {
		if (within(t, 3500, 3900)) {
			rx.bit = 0;
			memset(&rx.f, 0, sizeof(rx.f));
		} else if (t > 1900) {
			rx_bad("start low", t);
		}
		return;
	}
	if (!within(t, 400, 800) && !within(t, 1300, 1700)) {
		rx_bad("low", t);
		rx.bit = -1;
		return;
	}
	if (rx.bit < 8) {
		rx.f.d[rx.f.len] = (uint8_t)(rx.f.d[rx.f.len] << 1) | (t < 1000);
	} else if (rx.bit == 8) {
		uint8_t to = rx.f.d[0] & 15u;

		rx.eom = t < 1000;
		rx.f.len++;
		rx.take = rx.nack_first == 0 && (to == 15u ? rx.refuse : to == rx.own);
	} else {
		rx.f.acks += t > 1000;
		if (rx.eom) {
			rx_keep();
			return;
		}
		rx.bit = -1;
	}
	rx.bit = rx.bit < 0 ? 0 : rx.bit + 1;
}

static bool tx_bit_low(void)
{
	int k = tx.bit % 10;
	int byte = tx.bit / 10;

	if (k < 8)
		return !(tx.f.d[byte] >> (7 - k) & 1);
	return k == 8 && byte + 1 != tx.f.len;
}

static void tx_step(void)
{
	long t = now_us - tx.t0;

	if (!tx.busy || t < 0)
		return;
	if (tx.bit < 0) {
		tx.pull = t < tx.t.start_low;
		if (t < tx.t.start_bit)
			return;
	} else {
		tx.pull = t < (tx.sent_low ? tx.t.zero : tx.t.one);
		if (t == 1050) {
			if (tx.bit % 10 == 9) {
				tx.f.acks += line_low();
			} else if (!tx.sent_low && line_low()) {
				tx.lost = true;
				tx.busy = false;
				return;
			}
		}
		if (t < tx.t.bit)
			return;
	}
	tx.bit++;
	if (tx.bit == tx.f.len * 10 || (tx.stop_after != 0 && tx.bit == tx.stop_after)) {
		tx.busy = false;
		return;
	}
	tx.t0 = now_us;
	tx.sent_low = tx_bit_low();
	tx.pull = true;
}

/* ---- the handler (kernel/isr_timer2.c with the kernel's work left out) */
static void isr(void)
{
	TF2 = 0;
	if (CEC_ISR_FAST()) {
		CEC_ISR_STEP();
		if (CEC_ISR_MORE())
			return;
		CEC_ISR_AGAIN();
	}
	ticks++;
	CEC_ISR_TICK();
}

static void timer_step(void)
{
	uint16_t c;

	count += STEP_US * COUNTS_PER_US;
	if (count >= 65536.0) {
		count += U16(RCAP2H, RCAP2L) - 65536.0;
		if (!irq_at) {
			irq_at = now_us + (late_max ? rand() % (late_max + 1) : 0);
			TF2 = 1;
		}
	}
	if (late_burst && now_us >= burst_at && !burst_end)
		burst_end = now_us + late_burst;
	if (burst_end) { /* the other handler runs: Timer2 waits */
		if (now_us < burst_end)
			return;
		CEC_ISR_SLIP();
		burst_end = 0;
		burst_at = now_us + rand() % (2000L * burst_gap);
	}
	if (!irq_at || now_us < irq_at)
		return;
	irq_at = 0;
	c = (uint16_t)count;
	TH2 = HI8(c);
	TL2 = LO8(c);
	bus_low = line_low();
	isr();
}

static void run_ms(double ms)
{
	long end = now_us + (long)(ms * 1000);
	static unsigned int polled;

	while (now_us < end) {
		now_us += STEP_US;
		tx_step();
		rx_step();
		timer_step();
		if (ticks - polled >= 10u) { /* the key sample */
			polled = ticks;
			svc_cec_tick();
		}
	}
}

static void setup(uint8_t own)
{
	hold = false;
	run_ms(60);
	svc_cec_dbg(DBG_CEC_POWER, 0u);
	run_ms(5);
	memset(&rx, 0, sizeof(rx));
	memset(&tx, 0, sizeof(tx));
	rx.own = 0xFFu;
	rx.bit = -1;
	memset(&cec_svc, 0, sizeof(cec_svc));
	svc_cec_dbg(DBG_CEC_POWER, DBG_CEC_ON);
	svc_cec_dbg(DBG_CEC_ADDRESS, own);
	run_ms(30);
}

static void send(const uint8_t *d, uint8_t len, uint8_t tries)
{
	uint8_t i;

	for (i = 0; i < len; i++)
		svc_cec_dbg(DBG_CEC_PUT, d[i]);
	svc_cec_dbg(DBG_CEC_SEND, tries);
}

static void other_sends(const uint8_t *d, uint8_t len, const struct times *t)
{
	memset(&tx, 0, sizeof(tx));
	memcpy(tx.f.d, d, len);
	tx.f.len = len;
	tx.t = *t;
	tx.t0 = now_us + 1 + rand() % 1000;
	tx.t0 -= tx.t0 % STEP_US;
	tx.bit = -1;
	tx.busy = true;
}

static bool got_is(int n, const uint8_t *d, uint8_t len)
{
	return rx.n > n && rx.got[n].len == len && !memcmp(rx.got[n].d, d, len);
}

/* ---- the tests */
static void random_frame(uint8_t *d, uint8_t len)
{
	uint8_t i;

	for (i = 0; i < len; i++)
		d[i] = (uint8_t)rand();
}

/* every corner of the limits, at a random phase of the 1 ms look */
static void test_receive(void)
{
	static const int SL[] = { 3500, 3700, 3900 }, SB[] = { 4300, 4500, 4700 };
	static const int ONE[] = { 400, 600, 800 }, ZERO[] = { 1300, 1500, 1700 };
	static const int BIT[] = { 2050, 2400, 2750 };
	uint8_t d[CEC_FRAME_MAX];
	unsigned int k, got = 0, taken = 0;
	int left = 0;

	setup(4u);
	rx.quiet = true; /* the sender's times are the corners themselves */
	for (k = 0; k < 243u; k++) {
		struct times t = { SL[k % 3], SB[k / 3 % 3], ONE[k / 9 % 3], ZERO[k / 27 % 3],
				   BIT[k / 81] };
		uint8_t len = 1u + (uint8_t)(rand() % 5);

		random_frame(d, len);
		d[0] = 0x04u;
		other_sends(d, len, &t);
		run_ms(len * 10 * 2.75 + 40);
		left += tx.busy;
		if (tx.f.acks == len)
			taken++;
		if (cec_svc.rx_len == len && !memcmp(cec_svc.rx, d, len))
			got++;
		cec_svc.rx_len = 0;
	}
	EXPECT(left == 0 && got == 243u && taken == 243u && cec_svc.got == 243u,
	       "all corners with a wait of up to %d us: %u received, %u acknowledged of 243",
	       late_max, got, taken);
	EXPECT(cec_b_bad == 0u, "%u frames cut", cec_b_bad);
}

static void test_not_ours(void)
{
	static const uint8_t other[] = { 0x05u, 0x36u }, all[] = { 0x0Fu, 0x82u, 0x10u, 0x00u };

	setup(4u);
	other_sends(other, 2u, &NOMINAL);
	run_ms(80);
	EXPECT(tx.f.acks == 0u && cec_svc.got == 0u, "%s", "a frame to another is left alone");
	other_sends(all, 4u, &NOMINAL);
	run_ms(130);
	EXPECT(tx.f.acks == 0u && cec_svc.got == 1u && cec_svc.rx_len == 4u &&
		       !memcmp(cec_svc.rx, all, 4u),
	       "%s", "a broadcast is received, never pulled low");
	svc_cec_dbg(DBG_CEC_ADDRESS, CEC_BROADCAST);
	other_sends(all, 1u, &NOMINAL);
	run_ms(60);
	EXPECT(tx.f.acks == 0u, "%s", "no address: nothing acknowledged");
}

static void test_send(void)
{
	uint8_t d[CEC_FRAME_MAX];
	uint8_t len;

	setup(4u);
	rx.own = 0u;
	for (len = 1u; len <= CEC_FRAME_MAX; len++) {
		random_frame(d, len);
		d[0] = 0x40u;
		rx.n = 0;
		send(d, len, 1u);
		run_ms(len * 24 + 60);
		EXPECT(got_is(0, d, len) && rx.n == 1 && rx.got[0].acks == len &&
			       cec_svc.result == CEC_OK && cec_svc.sent == len,
		       "%u bytes sent, every pulse inside the limits, result %u", len,
		       cec_svc.result);
	}
	EXPECT(rx.errors == 0 && cec_b_bad == 0u, "%d bad pulses", rx.errors);
}

static void test_tries(void)
{
	static const uint8_t poll[] = { 0x44u }, on[] = { 0x40u, 0x04u }, bc[] = { 0x4Fu, 0x36u };

	setup(4u);
	send(poll, 1u, 1u);
	run_ms(80);
	EXPECT(rx.n == 1 && cec_svc.result == CEC_NACK, "%s", "nobody there: one try, NACK");
	rx.n = 0;
	send(poll, 1u, CEC_TRIES_MAX);
	run_ms(400);
	EXPECT(rx.n == (int)CEC_TRIES_MAX && cec_svc.result == CEC_NACK && cec_svc.sent == 2u,
	       "%d tries", rx.n);
	rx.n = 0;
	rx.own = 0u;
	rx.nack_first = 2u;
	send(on, 2u, 3u);
	run_ms(300);
	EXPECT(rx.n == 3 && cec_svc.result == CEC_OK, "the third try is taken: %u", cec_svc.result);
	rx.n = 0;
	send(bc, 2u, 1u);
	run_ms(120);
	EXPECT(got_is(0, bc, 2u) && cec_svc.result == CEC_OK, "broadcast: %u", cec_svc.result);
	rx.refuse = true;
	send(bc, 2u, 1u);
	run_ms(120);
	EXPECT(cec_svc.result == CEC_NACK, "refused broadcast: %u", cec_svc.result);
	send(bc, 2u, 0u);
	send(bc, 2u, CEC_TRIES_MAX + 1u);
	send(bc, 0u, 1u);
	rx.n = 0;
	run_ms(100);
	EXPECT(rx.n == 0, "%s", "no tries, too many tries, no bytes: nothing sent");
}

/* both start together: the lower initiator address goes first, the other frame after it */
static void test_arbitration(void)
{
	static const uint8_t ours[] = { 0x4Fu, 0x36u };
	static const uint8_t low[] = { 0x04u, 0x9Eu }, high[] = { 0x8Fu, 0x83u };
	unsigned int k, lost = 0, both = 0, won = 0, apart = 0;

	for (k = 0; k < 40u; k++) {
		setup(4u);
		rx.quiet = true; /* two devices make the pulses together */
		send(ours, 2u, 1u);
		while (!pulled && !cec_svc.sent)
			run_ms(0.005);
		other_sends(low, 2u, &NOMINAL);
		tx.t0 = now_us + STEP_US * (long)(k % 20);
		run_ms(200);
		lost += tx.f.acks == 2u && !tx.lost && cec_svc.got == 1u &&
			!memcmp(cec_svc.rx, low, 2u);
		both += got_is(0, low, 2u) && got_is(1, ours, 2u) && cec_svc.result == CEC_OK;
		setup(4u);
		rx.quiet = true;
		send(ours, 2u, 1u);
		while (!pulled && !cec_svc.sent)
			run_ms(0.005);
		other_sends(high, 2u, &NOMINAL);
		tx.t0 = now_us + STEP_US * (long)(k % 20);
		run_ms(80);
		won += tx.lost && got_is(0, ours, 2u) && cec_svc.result == CEC_OK;
	}
	EXPECT(lost == 40u && both == 40u && won == 40u,
	       "the lower address is received %u, ours follows %u, a higher one gives way %u of 40",
	       lost, both, won);
	/* a frame on the line when main asks: ours waits */
	for (k = 0; k < 20u; k++) {
		setup(4u);
		other_sends(low, 2u, &NOMINAL);
		run_ms(3 + k * 2);
		send(ours, 2u, 1u);
		run_ms(200);
		apart += got_is(0, low, 2u) && got_is(1, ours, 2u) && rx.errors == 0;
	}
	EXPECT(apart == 20u, "a busy line is waited for: %u of 20", apart);
}

static void test_ring(void)
{
	uint8_t d[2] = { 0x04u, 0u };
	uint8_t f[CEC_FRAME_MAX];
	unsigned int k, taken = 0;

	setup(4u);
	cec_svc.on = 0u; /* the main loop is busy */
	for (k = 0; k < CEC_RX_FRAMES + 2u; k++) {
		d[1] = (uint8_t)k;
		other_sends(d, 2u, &NOMINAL);
		run_ms(80);
		taken += tx.f.acks == 2u;
	}
	EXPECT(taken == CEC_RX_FRAMES && cec_b_full == 2u,
	       "%u frames taken, %u not acknowledged without room", taken, cec_b_full);
	for (k = 0; k < CEC_RX_FRAMES; k++)
		EXPECT(cec_take(f) == 2u && f[1] == k, "frame %u in order", k);
	EXPECT(cec_take(f) == 0u, "%s", "then none");
}

static void test_bad(void)
{
	static const uint8_t d[] = { 0x04u, 0x36u, 0x55u };
	struct times t = NOMINAL;
	unsigned int k, after = 0;
	uint8_t was;

	setup(4u);
	rx.quiet = true;
	for (k = 1; k < 30u; k++) {
		other_sends(d, 3u, &NOMINAL);
		tx.stop_after = (int)k;
		run_ms(120);
		other_sends(d, 3u, &NOMINAL);
		run_ms(120);
		after += tx.f.acks == 3u;
	}
	EXPECT(after == 29u && cec_svc.got == 29u && cec_b_bad == 29u,
	       "after a cut frame the next one is taken: %u, %u received, %u cut", after,
	       cec_svc.got, cec_b_bad);
	was = cec_svc.got;
	t.start_low = 2000;
	other_sends(d, 3u, &t);
	run_ms(120);
	EXPECT(tx.f.acks == 0u && cec_svc.got == was, "%s", "a short start bit is no frame");
	memset(tx.f.d, 0, sizeof(tx.f.d));
	other_sends(d, 3u, &NOMINAL);
	tx.f.d[0] = 0x04u;
	tx.f.len = 18u;
	run_ms(520);
	EXPECT(cec_svc.got == was && !pulled, "%s", "a frame of 18 bytes is dropped");
}

/*
 * bits shorter than the standard allows: 1.9 ms is dropped and not one block acknowledged, 2.05 ms
 * is taken, both with the longest wait of a step seen on the board (90 us)
 */
static void test_short_bits(void)
{
	static const int LATE[] = { 0, 60, 90 };
	struct times t = NOMINAL;
	uint8_t d[4];
	unsigned int l, k, acks = 0, in = 0, good = 0;

	t.zero = 1300;
	for (l = 0; l < 3u; l++) {
		late_max = LATE[l];
		setup(4u);
		rx.quiet = true;
		for (k = 0; k < 60u; k++) {
			random_frame(d, 4u);
			d[0] = 0x04u;
			t.bit = (k & 1u) != 0u ? 1900 : 2050;
			cec_svc.rx_len = 0;
			other_sends(d, 4u, &t);
			run_ms(110);
			if (t.bit == 1900) {
				acks += tx.f.acks;
				in += cec_svc.rx_len != 0u;
			} else {
				good += tx.f.acks == 4u && cec_svc.rx_len == 4u &&
					!memcmp(cec_svc.rx, d, 4u);
			}
		}
	}
	EXPECT(acks == 0u && in == 0u, "bits of 1.9 ms: %u acknowledged, %u frames in", acks, in);
	EXPECT(good == 90u, "bits of 2.05 ms: %u of 90", good);
}

/* a start bit: never up to 2.0 ms, always from 3.3 ms on, by the phase of the look between them */
static void test_start_low(void)
{
	static const uint8_t d[] = { 0x04u, 0x83u };
	struct times t = NOMINAL;
	unsigned int k, got[3] = { 0, 0, 0 };

	late_max = 60;
	setup(4u);
	rx.quiet = true;
	for (k = 0; k < 300u; k++) {
		t.start_low = k % 3u == 0u ? 2000 : k % 3u == 1u ? 2500 : 3300;
		t.start_bit = t.start_low + 800;
		other_sends(d, 2u, &t);
		run_ms(75);
		got[k % 3u] += tx.f.acks == 2u;
	}
	printf("a start bit 2.5 ms low: taken %u of 100\n", got[1]);
	EXPECT(got[0] == 0u && got[1] != 0u && got[1] < 60u && got[2] == 100u,
	       "start bits of 2.0 / 2.5 / 3.3 ms: %u / %u / %u of 100", got[0], got[1], got[2]);
}

/* the rest of a dropped frame goes by: no part of it is a start bit, the next frame is taken */
static void test_rest(void)
{
	static const int ZERO[] = { 1300, 1500, 1700 }, BIT[] = { 2050, 2400, 2650 };
	struct times t = NOMINAL;
	uint8_t d[4];
	unsigned int k, more = 0, acks = 0, after = 0;
	uint8_t bad, a;

	late_max = 60;
	setup(4u);
	rx.quiet = true;
	for (k = 0; k < 270u; k++) {
		t.zero = ZERO[k % 3u];
		t.bit = BIT[k / 3u % 3u];
		random_frame(d, 4u);
		if ((k & 1u) != 0u)
			memset(d, 0, sizeof(d));
		d[0] = 0x04u;
		other_sends(d, 4u, &t);
		run_ms(6 + rand() % 40);
		cec_b_slip = 1u; /* as a long handler does */
		run_ms(0.3);
		bad = cec_b_bad;
		a = tx.f.acks;
		while (tx.busy)
			run_ms(1);
		more += (uint8_t)(cec_b_bad - bad);
		acks += tx.f.acks - a;
		run_ms(7.2); /* the shortest free time before another frame */
		other_sends(d, 2u, &NOMINAL);
		run_ms(75);
		after += tx.f.acks == 2u;
	}
	EXPECT(more == 0u && acks == 0u && after == 270u,
	       "the rest of 270 dropped frames: %u starts, %u acknowledged; next one taken %u",
	       more, acks, after);
	/* switched on in the middle of a frame: the looks alone */
	memset(d, 0, sizeof(d));
	d[0] = 0x04u;
	more = 0u;
	acks = 0u;
	for (k = 0; k < 30u; k++) {
		setup(4u);
		svc_cec_dbg(DBG_CEC_POWER, 0u);
		other_sends(d, 4u, &NOMINAL);
		run_ms(20 + rand() % 200 / 100.0);
		svc_cec_dbg(DBG_CEC_POWER, DBG_CEC_ON);
		svc_cec_dbg(DBG_CEC_ADDRESS, 4u);
		run_ms(100);
		more += cec_b_bad;
		acks += tx.f.acks;
	}
	EXPECT(more == 0u && acks == 0u,
	       "switched on in a frame: it goes by (%u starts, %u acknowledged)", more, acks);
	other_sends(d, 4u, &NOMINAL);
	run_ms(130);
	EXPECT(tx.f.acks == 4u, "%s", "and the next one is taken");
}

static void test_held(void)
{
	static const uint8_t d[] = { 0x40u, 0x04u };
	unsigned int fast = 0, k;

	setup(4u);
	rx.quiet = true;
	rx.own = 0u;
	hold = true;
	send(d, 2u, 1u);
	run_ms(20);
	for (k = 0; k < 200u; k++) {
		run_ms(1);
		fast += cec_b_fast != 0u;
	}
	EXPECT(fast < 45u, "a held line keeps the slow tick: %u of 200 ms fast", fast);
	run_ms(900);
	EXPECT(cec_svc.result == CEC_BUSY && !pulled, "held: result %u", cec_svc.result);
	hold = false;
	run_ms(10);
	send(d, 2u, 1u);
	run_ms(120);
	EXPECT(cec_svc.result == CEC_OK, "free again: result %u", cec_svc.result);
	send(d, 2u, 1u);
	while (!pulled)
		run_ms(0.005);
	run_ms(20);
	hold = true; /* in the middle of our frame */
	run_ms(4);
	hold = false;
	run_ms(60);
	EXPECT(cec_svc.result == CEC_LINE && !pulled, "disturbed: result %u", cec_svc.result);
	send(d, 2u, 1u);
	while (!pulled)
		run_ms(0.005);
	svc_cec_dbg(DBG_CEC_POWER, 0u);
	run_ms(1.2);
	EXPECT(!pulled, "%s", "off lets the line go: the steps begin a tick after the pull");
	run_ms(5);
	EXPECT(cec_b_fast == 0u && cec_b_st == CEC_ST_IDLE, "%s", "and the 1 ms tick is back");
}

/* the kernel's tick stays 1 ms: long frames against the clock of the simulation */
static void test_kernel_tick(void)
{
	uint8_t d[CEC_FRAME_MAX];
	unsigned int t0;
	long u0;
	int k;

	setup(4u);
	rx.own = 0u;
	t0 = ticks;
	u0 = now_us;
	random_frame(d, sizeof(d));
	d[0] = 0x40u;
	for (k = 0; k < 20; k++) {
		send(d, sizeof(d), 1u);
		run_ms(450);
	}
	t0 = ticks - t0;
	EXPECT(labs((now_us - u0) / 1000 - (long)t0) <= 3, "%u ticks in %ld ms", t0,
	       (now_us - u0) / 1000);
	EXPECT(rx.n == 20, "%d frames", rx.n);
}

/* the crystal clock is too slow for the steps: the line is left alone */
static void test_crystal(void)
{
	static const uint8_t d[] = { 0x04u, 0x36u };

	setup(4u);
	RCAP2H = HI8(T2_RELOAD_XTAL);
	other_sends(d, 2u, &NOMINAL);
	run_ms(20);
	EXPECT(cec_b_fast == 0u && !pulled, "%s", "no steps on the crystal");
	RCAP2H = HI8(T2_RELOAD_RUN);
	run_ms(80);
}

/*
 * the debug slave's handler beside the frames: a frame may need more tries, a wrong one never
 * passes in either direction
 */
static void test_bursts(int len_us, int gap_ms, unsigned int want)
{
	uint8_t d[4];
	unsigned int k, n, out = 0, in = 0, wrong = 0;

	setup(4u);
	rx.own = 0u;
	rx.quiet = true;
	late_burst = len_us;
	burst_gap = gap_ms;
	burst_at = now_us;
	for (k = 0; k < 200u; k++) {
		random_frame(d, 4u);
		d[0] = 0x40u;
		rx.n = 0;
		send(d, 4u, CEC_TRIES_MAX);
		run_ms(1300);
		out += cec_svc.result == CEC_OK;
		wrong += cec_svc.result == CEC_OK && !got_is(rx.n - 1, d, 4u);
		d[0] = 0x04u;
		cec_svc.rx_len = 0;
		for (n = 0; n < CEC_TRIES_MAX && cec_svc.rx_len == 0; n++) {
			other_sends(d, 4u, &NOMINAL);
			run_ms(140);
		}
		in += cec_svc.rx_len == 4u;
		wrong += cec_svc.rx_len != 0u && memcmp(cec_svc.rx, d, 4u) != 0;
	}
	late_burst = 0;
	printf("handler runs of %d us about every %d ms: %u of 200 sent, %u received, %u wrong\n",
	       len_us, gap_ms, out, in, wrong);
	EXPECT(out >= want && in >= want && wrong == 0u, "%u sent, %u received, %u wrong", out, in,
	       wrong);
}

/* the driver as a TV; @taken: the address another device holds, 0xFF = none */
static void setup_tv(uint8_t taken)
{
	setup(CEC_BROADCAST);
	memset(&rxp, 0, sizeof(rxp));
	lit = true;
	asked = 0u;
	rx.own = taken;
	svc_cec_dbg(DBG_CEC_POWER, DBG_CEC_TV);
	run_ms(300);
}

/* a device at address 4 asks, the answer is the next frame */
static bool asks(const uint8_t *q, uint8_t n, const uint8_t *a, uint8_t m)
{
	int at;

	other_sends(q, n, &NOMINAL);
	run_ms(n * 24 + 10);
	at = rx.n; /* the strict receiver keeps the question too */
	run_ms(m * 24 + 80);
	return tx.f.acks == ((q[0] & 15u) == 15u ? 0u : n) &&
	       (m == 0u ? rx.n == at : rx.n == at + 1 && got_is(at, a, m));
}

static void test_tv_address(void)
{
	static const uint8_t poll0[] = { 0x00u }, poll14[] = { 0xEEu };
	static const uint8_t here[] = { 0x0Fu, 0x84u, 0x00u, 0x00u, 0x00u };
	static const uint8_t here14[] = { 0xEFu, 0x84u, 0x00u, 0x00u, 0x00u };
	static const uint8_t to14[] = { 0x4Eu, 0x36u };

	setup_tv(0xFFu);
	EXPECT(rx.n == 3 && got_is(0, poll0, 1u) && got_is(1, poll0, 1u) && got_is(2, here, 5u) &&
		       cec_tv.own == CEC_M_ADDR_TV && cec_b_own == CEC_M_ADDR_TV,
	       "address 0 is free: asked twice, taken, told to all (%d frames)", rx.n);
	EXPECT(rx.errors == 0, "%d bad pulses", rx.errors);

	setup_tv(0u);
	EXPECT(rx.n == 4 && got_is(0, poll0, 1u) && got_is(1, poll14, 1u) &&
		       got_is(3, here14, 5u) && cec_b_own == CEC_M_ADDR_FREE,
	       "another TV: address 14 (%d frames)", rx.n);
	other_sends(to14, 2u, &NOMINAL);
	run_ms(100);
	EXPECT(tx.f.acks == 2u && asked == 1u && svc_cec_sleep(), "%s", "and it is heard there");

	hold = true;
	setup(CEC_BROADCAST);
	hold = true;
	rx.quiet = true;
	svc_cec_dbg(DBG_CEC_POWER, DBG_CEC_TV);
	run_ms(1500);
	EXPECT(cec_svc.ready == 0u && cec_svc.result == CEC_BUSY, "held line: no address (%u)",
	       cec_svc.result);
	hold = false;
	rx.bit = -1;
	run_ms(1500);
	EXPECT(cec_svc.ready == 1u && cec_b_own == CEC_M_ADDR_TV, "%s", "let go: asked again");
}

/* both addresses taken: the display listens to broadcasts and says nothing */
static void test_tv_no_address(void)
{
	static const uint8_t off[] = { 0x4Fu, 0x36u }, one[] = { 0x40u, 0x8Fu };

	setup(CEC_BROADCAST);
	rx.own = 0u;
	asked = 0u;
	svc_cec_dbg(DBG_CEC_POWER, DBG_CEC_TV);
	while (cec_tv.own == CEC_M_ADDR_TV)
		run_ms(1);
	rx.own = CEC_M_ADDR_FREE;
	run_ms(300);
	EXPECT(cec_svc.ready == 1u && cec_tv.own == CEC_BROADCAST, "%s", "no address left");
	rx.own = 0xFFu;
	EXPECT(asks(one, 2u, one, 0u) == false && tx.f.acks == 0u, "%s", "nothing acknowledged");
	other_sends(off, 2u, &NOMINAL);
	run_ms(100);
	EXPECT(asked == 1u && svc_cec_sleep(), "%s", "a Standby for all is heard");
}

static void test_tv_talk(void)
{
	static const uint8_t q_pwr[] = { 0x40u, 0x8Fu }, q_name[] = { 0x40u, 0x46u };
	static const uint8_t name[] = { 0x04u, 0x47u, 'S', 'i', 'l', 'm', 'a' };
	static const uint8_t what[] = { 0x40u, 0xFEu }, no[] = { 0x04u, 0x00u, 0xFEu, 0x00u };
	static const uint8_t off[] = { 0x4Fu, 0x36u }, view[] = { 0x40u, 0x04u };
	static const uint8_t src[] = { 0x4Fu, 0x82u, 0x10u, 0x00u };
	uint8_t a[3] = { 0x04u, 0x90u, 0u };
	unsigned int k;

	setup_tv(0xFFu);
	rx.own = 4u;
	rx.n = 0;
	EXPECT(asks(q_name, 2u, name, 7u), "%s", "the name");
	rx.n = 0;
	EXPECT(asks(what, 2u, no, 4u), "%s", "an unknown message is refused");
	for (k = 0u; k < 4u; k++) {
		static const uint8_t want[] = { CEC_M_POWER_TO_ON, CEC_M_POWER_LIT,
						CEC_M_POWER_STANDBY, CEC_M_POWER_TO_STANDBY };

		rxp.st = (k & 2u) != 0u ? RXPW_SAVING : 0u;
		lit = (k & 1u) != 0u;
		a[2] = want[k];
		rx.n = 0;
		EXPECT(asks(q_pwr, 2u, a, 3u), "power status %u", want[k]);
	}
	EXPECT(asked == 0u, "%u wishes from questions", asked);

	rx.n = 0;
	EXPECT(asks(off, 2u, off, 0u) && asked == 1u && svc_cec_sleep(), "%s", "Standby");
	rxp.st = RXPW_SAVING | RXPW_STANDBY;
	EXPECT(asks(src, 4u, src, 0u) && asked == 1u && svc_cec_sleep(), "%s",
	       "Active Source does not end a Standby");
	EXPECT(asks(view, 2u, view, 0u) && asked == 2u && !svc_cec_sleep(), "%s", "View On does");
	rxp.st = RXPW_SAVING;
	EXPECT(asks(src, 4u, src, 0u) && asked == 3u && !svc_cec_sleep(), "%s",
	       "Active Source ends a saving without a signal");
	EXPECT(rx.errors == 0, "%d bad pulses", rx.errors);

	/* four questions, each before the display can answer the one before: four answers */
	rxp.st = 0u;
	lit = true;
	a[2] = CEC_M_POWER_LIT;
	for (k = 0u; k < 4u; k++) {
		other_sends(q_pwr, 2u, &NOMINAL);
		while (tx.busy)
			run_ms(1);
		run_ms(12); /* a new frame of the same sender may come 16.8 ms after its last */
		EXPECT(tx.f.acks == 2u, "question %u taken", k);
	}
	rx.n = 0;
	run_ms(600);
	EXPECT(rx.n == 4, "%d answers to 4 questions", rx.n);
	for (k = 0u; k < 4u; k++)
		EXPECT(got_is((int)k, a, 3u) && rx.got[k].acks == 3u, "answer %u", k);
	EXPECT(rx.errors == 0, "%d bad pulses", rx.errors);
}

/* the bench's way in: a fed frame does what a received one does; the driver's own commands wait */
static void test_tv_fed(void)
{
	static const uint8_t a[] = { 0x04u, 0x9Eu, 0x05u };

	setup_tv(0xFFu);
	rx.own = 4u;
	rx.n = 0;
	svc_cec_dbg(DBG_CEC_PUT, 0x40u);
	svc_cec_dbg(DBG_CEC_PUT, 0x9Fu);
	svc_cec_dbg(DBG_CEC_FEED, 0u);
	run_ms(150);
	EXPECT(rx.n == 1 && got_is(0, a, 3u) && cec_svc.rx_len == 2u, "%s", "a fed question");
	svc_cec_dbg(DBG_CEC_PUT, 0x40u);
	svc_cec_dbg(DBG_CEC_SEND, 1u);
	svc_cec_dbg(DBG_CEC_ADDRESS, 9u);
	run_ms(100);
	EXPECT(rx.n == 1 && cec_b_own == CEC_M_ADDR_TV && cec_svc.tx_len == 0u, "%s",
	       "the TV keeps its address and its frames");
	setup(4u);
	svc_cec_dbg(DBG_CEC_PUT, 0x40u);
	svc_cec_dbg(DBG_CEC_FEED, 0u);
	run_ms(50);
	EXPECT(cec_svc.got == 0u, "%s", "the driver alone takes no fed frame");
}

/*
 * the setting HDMI CEC: Off ends the TV and holds it off, On brings it back when the bench has
 * given it the line; the driver alone does not follow it. The erase question: quiet but for a frame
 */
static void test_setting(void)
{
	static const uint8_t q[] = { 0x40u, 0x9Fu }, a[] = { 0x04u, 0x9Eu, 0x05u };

	setup_tv(0xFFu);
	rx.own = 4u;
	EXPECT(asks(q, 2u, a, 3u) && svc_cec_quiet(), "%s", "On: the TV answers, then it is quiet");
	svc_cec_setting(0u);
	run_ms(20);
	EXPECT(cec_svc.on == 0u && cec_b_on == 0u && !pulled, "%s", "Off: it does not listen");
	other_sends(q, 2u, &NOMINAL);
	run_ms(150);
	EXPECT(tx.f.acks == 0u, "%s", "and acknowledges nothing");
	svc_cec_dbg(DBG_CEC_POWER, DBG_CEC_TV);
	run_ms(20);
	EXPECT(cec_svc.on == 0u, "%s", "Off holds against the command");
	svc_cec_setting(1u);
	run_ms(300);
	EXPECT(cec_svc.on == DBG_CEC_TV && cec_svc.ready == 1u && asks(q, 2u, a, 3u), "%s",
	       "On: the TV is back with its address");
	cec_tv.own = 9u;
	svc_cec_setting(1u);
	EXPECT(cec_tv.own == 9u, "%s", "On again changes nothing");
	setup(4u);
	svc_cec_setting(0u);
	EXPECT(cec_svc.on == DBG_CEC_ON, "%s", "the driver alone stays");
	svc_cec_setting(1u);
	EXPECT(cec_svc.on == DBG_CEC_ON && svc_cec_quiet(), "%s", "and does not become a TV");
	other_sends(q, 2u, &NOMINAL);
	run_ms(12);
	EXPECT(!svc_cec_quiet(), "%s", "a frame of others: not quiet");
	run_ms(100);
	EXPECT(svc_cec_quiet(), "%s", "over: quiet");
	send(q, 2u, 1u);
	EXPECT(!svc_cec_quiet(), "%s", "an own frame waits: not quiet");
	run_ms(200);
	EXPECT(svc_cec_quiet(), "%s", "sent: quiet");
	svc_cec_dbg(DBG_CEC_POWER, 0u);
	svc_cec_setting(0u);
	svc_cec_setting(1u);
	EXPECT(cec_svc.on == 0u && svc_cec_quiet(), "%s", "no line given: On starts nothing");
	set_puts = 0u;
	svc_cec_dbg(DBG_CEC_SETTING, 0u);
	EXPECT(set_puts == 1u && put_v == 0u, "%s", "operation 05: a key change of the setting");
}

int main(void)
{
	srand(1);
	RCAP2H = HI8(T2_RELOAD_RUN);
	RCAP2L = LO8(T2_RELOAD_RUN);
	count = T2_RELOAD_RUN;
	late_max = 0;
	test_receive();
	late_max = 60;
	test_receive();
	test_not_ours();
	test_send();
	test_tries();
	test_arbitration();
	test_ring();
	test_bad();
	test_short_bits();
	test_start_low();
	test_rest();
	late_max = 60;
	test_held();
	test_kernel_tick();
	test_crystal();
	test_tv_address();
	test_tv_no_address();
	test_tv_talk();
	test_tv_fed();
	test_setting();
	test_bursts(600, 300, 196u);
	test_bursts(600, 60, 0u);
	test_bursts(90, 20, 0u); /* every frame meets one: given up, never wrong */
	return expect_summary("test_cec");
}
