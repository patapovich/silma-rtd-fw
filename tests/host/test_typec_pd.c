// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the USB PD message layer ip/typec/typec_pd.c on a fake PD block (page 65 as the P65
 * rows of the spec and the emu2 PD model describe it): three receive FIFOs with header, length,
 * address and a counting data port, the holds-a-message flags freed by writing 1, the received and
 * hard reset flags, the transmit header, FIFO and start bit, the result flags.
 * Cases: nothing stored; one message (header, objects most significant byte first, the FIFO freed
 * with both of its bits, the received flag cleared); the oldest of two FIFOs first; a length that
 * does not match the header (dropped, freed); a hard reset seen once; a message sent (packet kind,
 * both header bytes, the FIFO cleared with the data port counting, the data bytes, the start bit,
 * no id reset); id 0 restarts both id counters; every header bit lands in its field; the results
 * busy / acknowledged / retries out / hard reset sent, each reported once.
 *
 * The layer is included here with the register accesses redirected: reads go to fake_rd(), every
 * write to fake_wr() (REG8() is an rvalue here, so a write the redirection missed does not
 * compile). The field write macros keep hal/reg.h's rule: the kept bits read back, the fixed bits,
 * the field value.
 */
#include <string.h>
#include "hal/reg.h"
#include "tests/host/expect.h"

static uint8_t fake_rd(uint16_t a);
static void fake_wr(uint16_t a, uint8_t v);

#undef REG8
#define REG8(a) fake_rd((uint16_t)(a))
#undef reg_wr
#define reg_wr(a, v) fake_wr((uint16_t)(a), (uint8_t)(v))
#undef reg_fwr
#define reg_fwr(F, v)                                                                          \
	((void)F##_WR_OK,                                                                      \
	 fake_wr(F##_REG,                                                                      \
		 (uint8_t)((F##_KEEP ? (uint8_t)(fake_rd(F##_REG) & F##_KEEP) : (uint8_t)0u) | \
			   F##_FIXED | reg_fval(F, v))))
#undef reg_clear
#define reg_clear(F)                                                                           \
	((void)F##_W1C_OK,                                                                     \
	 fake_wr(F##_REG,                                                                      \
		 (uint8_t)((F##_KEEP ? (uint8_t)(fake_rd(F##_REG) & F##_KEEP) : (uint8_t)0u) | \
			   F##_FIXED | F##_CLEAR)))

#undef reg_ack_rb
#define reg_ack_rb(R) ((void)R##_ACKRB_OK, fake_wr(R##_REG, fake_rd(R##_REG)))

#include "ip/typec/typec_pd.c"

/* the fake block: addresses of the emu2 PD model (models/typec_pd.py) */
#define A_RESETS  0x6503u
#define A_RX_ID   0x6532u
#define A_SEL     0x6540u
#define A_USED    0x6542u
#define A_STATUS  0x6543u
#define A_FIFO0   0x6550u
#define FIFO_STEP 0x20u
#define O_HDR_HI  6u
#define O_HDR_LO  7u
#define O_ADDR    9u
#define O_DATA    0xAu
#define O_LEN     0xBu
#define A_TX_CTRL 0x65DAu
#define A_TX_RES  0x65DCu
#define A_TX_CFG  0x65E0u
#define A_TX_ID   0x65E4u
#define A_TX_H0   0x65E5u
#define A_TX_H1   0x65E6u
#define A_TX_FCTL 0x65E8u
#define A_TX_DATA 0x65EAu
#define LOG_MAX   16

struct fake_fifo {
	bool used;
	uint16_t hdr;
	uint8_t data[28];
	uint8_t len;
	uint8_t addr;
};

static uint8_t r65[256];
static struct fake_fifo fifo[3];
static uint8_t last_fifo;
static uint8_t status;           /* P65.43 flags */
static uint8_t tx_res;           /* P65.DC */
static uint8_t tx_buf[32];       /* the transmit FIFO */
static uint8_t tx_len;           /* bytes written since the last clear */
static uint8_t used_wr[LOG_MAX]; /* values written to P65.42 */
static int used_n;
static uint8_t id_log[LOG_MAX]; /* writes to P65.E4 (tx) and P65.32 (rx): value | 0x80 for rx */
static int id_n;
static uint8_t rst_log[LOG_MAX]; /* writes to P65.03 */
static int rst_n;
static int rst_ids; /* id writes seen when the state machines were let go */
static int sends;
static uint8_t sent_cfg, sent_h0, sent_h1, sent_len, sent_fctl;
static uint8_t sent_data[32];

static void fake_reset(void)
{
	memset(r65, 0, sizeof(r65));
	memset(fifo, 0, sizeof(fifo));
	r65[A_RESETS & 0xFFu] = 0x3Fu;
	r65[A_TX_ID & 0xFFu] = 0x0Fu; /* reset values of the id resets (P65.E4, P65.32) */
	r65[A_RX_ID & 0xFFu] = 0x0Fu;
	last_fifo = 0;
	status = 0;
	tx_res = 0;
	tx_len = 0;
	used_n = 0;
	id_n = 0;
	sends = 0;
}

static int fifo_of(uint16_t a, uint8_t *off)
{
	int n;

	for (n = 0; n < 3; n++) {
		uint16_t b = (uint16_t)(A_FIFO0 + FIFO_STEP * n);

		if (a >= b && a <= b + O_LEN) {
			*off = (uint8_t)(a - b);
			return n;
		}
	}
	return -1;
}

static uint8_t fake_rd(uint16_t a)
{
	uint8_t off;
	int n;

	if (a == A_USED) {
		uint8_t v = 0;

		for (n = 0; n < 3; n++)
			v |= fifo[n].used ? (uint8_t)(0x04u >> n) : 0u;
		return v;
	}
	if (a == A_SEL)
		return last_fifo;
	if (a == A_STATUS)
		return status;
	if (a == A_TX_RES)
		return tx_res;
	n = fifo_of(a, &off);
	if (n >= 0) {
		struct fake_fifo *f = &fifo[n];

		if (off == O_HDR_HI)
			return (uint8_t)(f->hdr >> 8);
		if (off == O_HDR_LO)
			return (uint8_t)f->hdr;
		if (off == O_LEN)
			return f->len;
		if (off == O_DATA)
			return f->addr < sizeof(f->data) ? f->data[f->addr++] : 0xEEu;
	}
	return r65[a & 0xFFu];
}

static void fake_wr(uint16_t a, uint8_t v)
{
	uint8_t off;
	int n;

	if (a == A_USED) {
		if (used_n < LOG_MAX)
			used_wr[used_n++] = v;
		for (n = 0; n < 3; n++)
			if (v & (0x04u >> n))
				fifo[n].used = false;
		return;
	}
	if (a == A_STATUS) {
		status &= (uint8_t)~(v & 0xAAu);
		return;
	}
	if (a == A_TX_RES) {
		tx_res &= (uint8_t)~(v & 0x3Fu);
		return;
	}
	if (a == A_TX_FCTL) {
		if (v & 0x10u)
			tx_len = 0;
		r65[a & 0xFFu] = v;
		return;
	}
	if (a == A_TX_DATA) {
		if (tx_len < sizeof(tx_buf))
			tx_buf[tx_len++] = v;
		return;
	}
	if (a == A_RESETS) {
		if (rst_n < LOG_MAX)
			rst_log[rst_n++] = v;
		if (v == 0x3Fu)
			rst_ids = id_n;
	}
	if (a == A_TX_ID || a == A_RX_ID) {
		if (id_n < LOG_MAX)
			id_log[id_n++] = (uint8_t)(v | (a == A_RX_ID ? 0x80u : 0u));
		r65[a & 0xFFu] = v;
		return;
	}
	if (a == A_TX_CTRL && (v & 0x80u)) {
		sends++;
		sent_cfg = r65[A_TX_CFG & 0xFFu];
		sent_h0 = r65[A_TX_H0 & 0xFFu];
		sent_h1 = r65[A_TX_H1 & 0xFFu];
		sent_fctl = r65[A_TX_FCTL & 0xFFu];
		sent_len = tx_len;
		memcpy(sent_data, tx_buf, sizeof(sent_data));
		r65[a & 0xFFu] = (uint8_t)(v & 0x7Fu);
		return;
	}
	n = fifo_of(a, &off);
	if (n >= 0 && off == O_ADDR) {
		fifo[n].addr = v;
		return;
	}
	r65[a & 0xFFu] = v;
}

/* a message into FIFO n as the block stores it: objects most significant byte first */
static void put(int n, uint16_t hdr, const uint32_t *obj, uint8_t nobj, uint8_t len)
{
	struct fake_fifo *f = &fifo[n];
	uint8_t i;

	f->used = true;
	f->hdr = hdr;
	f->len = len;
	f->addr = 0x15u; /* stale address: the layer must set the start */
	for (i = 0; i < nobj; i++) {
		f->data[4 * i] = (uint8_t)(obj[i] >> 24);
		f->data[4 * i + 1] = (uint8_t)(obj[i] >> 16);
		f->data[4 * i + 2] = (uint8_t)(obj[i] >> 8);
		f->data[4 * i + 3] = (uint8_t)obj[i];
	}
	last_fifo = (uint8_t)n;
	status |= 0x80u;
}

static void test_rx(void)
{
	struct pd_msg m;
	const uint32_t caps[2] = { 0x2701912Cu, 0x0002D0C8u };
	const uint32_t one[1] = { 0xFF008041u };

	fake_reset();
	EXPECT(!typec_pd_rx(&m), "nothing stored: no message");
	EXPECT(used_n == 0, "nothing stored: no FIFO write");

	/* Source_Capabilities, two objects, id 1, revision 3.0, source + DFP, in FIFO 1 */
	put(1, 0x21A1u, caps, 2, 8);
	EXPECT(typec_pd_rx(&m), "one message taken");
	EXPECT(m.hdr == 0x21A1u, "header bytes in order");
	EXPECT(m.obj[0] == caps[0] && m.obj[1] == caps[1], "objects most significant byte first");
	EXPECT(!fifo[1].used, "FIFO freed");
	EXPECT(used_n == 1 && used_wr[0] == 0x22u, "FIFO 1 freed with its two bits only");
	EXPECT((status & 0x80u) == 0u, "received flag cleared");
	EXPECT(!typec_pd_rx(&m), "then nothing");

	/* two waiting: FIFO 2 took the last one, so FIFO 0 is older */
	put(2, 0x1F4Fu, one, 1, 4);
	put(0, 0x1D4Fu, one, 1, 4);
	last_fifo = 2;
	EXPECT(typec_pd_rx(&m) && m.hdr == 0x1D4Fu, "the older FIFO first");
	EXPECT(used_wr[used_n - 1] == 0x44u, "FIFO 0 freed");
	EXPECT(typec_pd_rx(&m) && m.hdr == 0x1F4Fu && m.obj[0] == one[0], "then the last one");
	EXPECT(used_wr[used_n - 1] == 0x11u, "FIFO 2 freed");

	/* all three waiting after a wrap: FIFO 1 took the last one, so FIFO 2 is the oldest */
	put(0, 0x1A4Fu, one, 1, 4);
	put(2, 0x184Fu, one, 1, 4);
	put(1, 0x1C4Fu, one, 1, 4);
	EXPECT(typec_pd_rx(&m) && m.hdr == 0x184Fu, "three in use: the one after the last first");
	EXPECT(typec_pd_rx(&m) && m.hdr == 0x1A4Fu, "then the other older one");
	EXPECT(typec_pd_rx(&m) && m.hdr == 0x1C4Fu, "the last one last");
	EXPECT(!typec_pd_rx(&m), "all read");

	/* header says two objects, the FIFO holds one */
	put(0, 0x21A1u, caps, 1, 4);
	EXPECT(!typec_pd_rx(&m), "length mismatch dropped");
	EXPECT(!fifo[0].used && used_wr[used_n - 1] == 0x44u, "dropped message's FIFO freed");

	/* a control message: no data read */
	put(0, 0x0663u, caps, 0, 0);
	fifo[0].addr = 0;
	EXPECT(typec_pd_rx(&m) && m.hdr == 0x0663u, "control message");
	EXPECT(fifo[0].addr == 0u, "no data read for a control message");

	/* hard reset */
	EXPECT(!typec_pd_rx_hard_reset(), "no hard reset");
	status |= 0x08u;
	EXPECT(typec_pd_rx_hard_reset(), "hard reset seen");
	EXPECT(!typec_pd_rx_hard_reset(), "hard reset reported once");
}

static void test_tx(void)
{
	struct pd_msg m;

	fake_reset();
	/* Request, id 3, revision 3.0, sink + UFP, one object */
	m.hdr = (uint16_t)(PD_DATA_REQUEST | (PD_REV_30 << PD_HDR_REV_SH) | (3u << PD_HDR_ID_SH) |
			   (1u << PD_HDR_NOBJ_SH));
	m.obj[0] = 0x1304B032u;
	r65[A_TX_CTRL & 0xFFu] = 0x04u; /* reset value: arbitration on */
	typec_pd_tx(&m);
	EXPECT(sends == 1, "one transmit started");
	EXPECT(sent_cfg == 0x00u, "message, start-of-packet kind");
	EXPECT(sent_h0 == 0x14u, "header high: one object, revision code 2, sink, UFP");
	EXPECT(sent_h1 == 0x02u, "header low: Request");
	EXPECT(sent_fctl == 0x11u, "FIFO cleared, data port counting up");
	EXPECT(sent_len == 4u && sent_data[0] == 0x13u && sent_data[1] == 0x04u &&
		       sent_data[2] == 0xB0u && sent_data[3] == 0x32u,
	       "data most significant byte first");
	EXPECT(id_n == 0, "id 3: counters left alone");
	EXPECT((r65[A_TX_CTRL & 0xFFu] & 0x04u) != 0u, "other control bits kept");

	/* id 0 restarts both counters: held at 0, then let go */
	m.hdr = (uint16_t)(PD_CTRL_SOFT_RESET | (PD_REV_30 << PD_HDR_REV_SH));
	typec_pd_tx(&m);
	EXPECT(sends == 2 && sent_h0 == 0x04u && sent_h1 == PD_CTRL_SOFT_RESET && sent_len == 0u,
	       "control message: no data");
	EXPECT(id_n == 2, "id 0 out: transmit counter only");
	EXPECT(id_log[0] == 0x0Bu && id_log[1] == 0x0Fu,
	       "start-of-packet counter held at 0, then let go, other kinds untouched");
	id_n = 0;
	typec_pd_ids_reset();
	EXPECT(id_n == 4 && id_log[0] == 0x0Bu && id_log[1] == 0x0Fu && id_log[2] == 0x8Bu &&
		       id_log[3] == 0x8Fu,
	       "ids reset: both sides");
	/* a start over: the two state machines through reset, the ids inside it, the rest untouched
	 */
	id_n = 0;
	rst_n = 0;
	typec_pd_restart();
	EXPECT(rst_n == 2 && rst_log[0] == 0x1Eu && rst_log[1] == 0x3Fu,
	       "start over: state machines held, then let go");
	EXPECT(id_n == 4 && rst_ids == 4, "start over: ids reset while they are held");

	/* every header bit in its field: extended, 7 objects, source, revision 2.0, DFP */
	m.hdr = (uint16_t)(PD_HDR_EXTENDED | (7u << PD_HDR_NOBJ_SH) | PD_HDR_PROLE |
			   (PD_REV_20 << PD_HDR_REV_SH) | PD_HDR_DROLE | 0x1Fu |
			   (5u << PD_HDR_ID_SH));
	memset(m.obj, 0xA5, sizeof(m.obj));
	typec_pd_tx(&m);
	EXPECT(sent_h0 == (0x80u | 0x70u | 0x08u | 0x02u | 0x01u), "header high fields");
	EXPECT(sent_h1 == 0x1Fu, "header low: type only");
	EXPECT(sent_len == 28u, "seven objects");

	/* results */
	tx_res = 0;
	EXPECT(typec_pd_tx_result() == TYPEC_TX_BUSY, "busy");
	tx_res = 0x28u;
	EXPECT(typec_pd_tx_result() == TYPEC_TX_OK, "acknowledged");
	EXPECT(tx_res == 0u, "ended flag and result bit cleared");
	tx_res = 0x08u; /* a stale result bit left by the block */
	typec_pd_tx(&m);
	EXPECT(tx_res == 0u, "a start clears stale result bits");
	tx_res = 0x24u;
	EXPECT(typec_pd_tx_result() == TYPEC_TX_FAIL, "retries out after a stale success");
	EXPECT(typec_pd_tx_result() == TYPEC_TX_BUSY, "reported once");
	tx_res = 0x24u;
	EXPECT(typec_pd_tx_result() == TYPEC_TX_FAIL, "retries ran out");
	tx_res = 0x22u;
	EXPECT(typec_pd_tx_result() == TYPEC_TX_DISPLACED, "discarded");
	tx_res = 0x30u;
	EXPECT(typec_pd_tx_result() == TYPEC_TX_DISPLACED, "conflict");

	typec_pd_tx_hard_reset();
	EXPECT(sends == 5 && sent_cfg == 0x58u, "hard reset: signalling, hard reset kind");
	tx_res = 0x21u;
	EXPECT(typec_pd_tx_result() == TYPEC_TX_HARD_RESET, "hard reset sent");
}

int main(void)
{
	test_rx();
	test_tx();
	return expect_summary("test_typec_pd");
}
