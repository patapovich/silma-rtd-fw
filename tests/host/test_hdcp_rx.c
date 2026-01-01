// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the HDCP 1.4 key loader (ip/hdcp/hdcp_rx.c) on a register model: the flash read
 * port (address latch, auto increment), the download port (every write kept in order), the HDCP
 * port (index + data), the flags / enable / key-control registers, and the INT0 macros of
 * hdcp_irq.h. The flash holds a SYNTHETIC block built here (KSV with a chosen number of ones, key
 * bytes = a counting pattern): no device key, no facsimile key. Checks: the KSV rule (20 ones
 * loads, 19 / 21 / all-FF do not, and then nothing of the block is touched), the reference order
 * (key ready off, manual access, block on, 320 bytes in flash order, KSV into ports 0-4, download
 * port off, Bcaps 0x81, flags 0x90, Aksv enable), no write to the slave-address index 0xC2, reads
 * only inside the block, the Aksv acknowledge, the loss and the status poll.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- the register model: REG8(a) is an lvalue in the model (hal/reg.h takes ours) */
static uint8_t regs[0x10000];
static uint8_t flash[0x100000];
static uint32_t flash_addr;
static bool flash_latch; /* an address byte was written since the last data read */
static uint8_t flash_cell;
static uint8_t c1_log[400];
static unsigned int c1_n;
static unsigned int c1_auto; /* download-port writes with key memory access automatic */
static unsigned int c1_bad;  /* download-port writes with interrupts on or the block not set up */
static unsigned char EA = 1; /* the SFR bit (chip_sfr.h declares it for SDCC only) */
static uint8_t port[256];
static unsigned int port_wr_at_c2;
static unsigned int flash_reads, flash_reads_outside;
static uint8_t *last_port; /* the HDCP port cell of the last P02.C4 access */
static uint32_t block_lo, block_hi;

static volatile uint8_t *model(uint16_t a)
{
	switch (a) {
	case 0xFF78: /* MCU.FF78 / FF79 / FF7A: address bytes (latched at the next data read) */
	case 0xFF79:
	case 0xFF7A:
		flash_latch = true;
		return &regs[a];
	case 0xFF7B: /* MCU.FF7B: each read gives the next byte */
		if (flash_latch) {
			flash_addr = ((uint32_t)regs[0xFF78] << 16) |
				     ((uint32_t)regs[0xFF79] << 8) | regs[0xFF7A];
			flash_latch = false;
		}
		flash_reads++;
		if (flash_addr < block_lo || flash_addr >= block_hi)
			flash_reads_outside++;
		flash_cell = (regs[0xFF7C] & 0x01u) ? flash[flash_addr & 0xFFFFFu] : 0xEEu;
		if (regs[0xFF7C] & 0x02u)
			flash_addr++;
		return &flash_cell;
	case 0x02C1: /* P02.C1: the download port keeps every write in order */
		if (regs[0x02A9] & 0x10u)
			c1_auto++;
		if (EA != 0u || (regs[0x02C0] & 0x83u) != 0x83u || (regs[0x02C2] & 0xC0u) != 0xC0u)
			c1_bad++;
		return &c1_log[c1_n < sizeof(c1_log) ? c1_n++ : sizeof(c1_log) - 1u];
	case 0x02C4: /* P02.C4: the port cell of the index in P02.C3 */
		if (regs[0x02C3] == 0xC2u)
			port_wr_at_c2++;
		last_port = &port[regs[0x02C3]];
		return last_port;
	default:
		return &regs[a];
	}
}

#define REG8(a) (*model((uint16_t)(a)))

#include "port/compiler.h"
#include "lib/records.h"
#include "tests/host/expect.h"
#include "ip/hdcp/hdcp_rx.c"

/* KSV bytes with exactly `ones` one bits (synthetic: low bits first), key bytes = 0x10 + i */
static void make_block(unsigned int ones)
{
	unsigned int i;

	memset(flash, 0xFF, sizeof(flash));
	for (i = 0u; i < HDCP_KSV_LEN; i++)
		flash[HDCP_KEY_BLOCK_START + i] = 0u;
	for (i = 0u; i < ones && i < 40u; i++)
		flash[HDCP_KEY_BLOCK_START + i / 8u] |= (uint8_t)(1u << (i % 8u));
	for (i = 0u; i < HDCP_KEYS_LEN; i++)
		flash[HDCP_KEY_BLOCK_START + HDCP_KSV_LEN + i] = (uint8_t)(0x10u + i);
}

static void reset_model(void)
{
	memset(port, 0, sizeof(port));
	memset(c1_log, 0, sizeof(c1_log));
	memset(&hdcp_st, 0, sizeof(hdcp_st));
	memset(regs, 0, sizeof(regs)); /* the register model last: every cell 0 */
	c1_n = 0u;
	c1_auto = 0u;
	c1_bad = 0u;
	EA = 1;
	port_wr_at_c2 = 0u;
	flash_reads = 0u;
	flash_reads_outside = 0u;
	flash_latch = false;
	block_lo = HDCP_KEY_BLOCK_START;
	block_hi = HDCP_KEY_BLOCK_START + HDCP_KSV_LEN + HDCP_KEYS_LEN;
	/* the receiver init state (spec/seq/rx_mac_init.tsv): flags 0xE4 written, IRQ 0x02 */
	regs[0x02A9] = 0x00u;
	regs[0x02AA] = 0x02u;
	regs[0x02C0] = 0x00u;
	regs[0x02C2] = 0x08u;
	port[0x40] = 0xD1u; /* Bcaps reset */
	port[0xC2] = 0x3Au;
}

static void test_valid(void)
{
	unsigned int i;
	bool ok;

	reset_model();
	make_block(20u);
	ok = hdcp_rx_load();
	EXPECT(ok && hdcp_st.state == HDCP_ST_ARMED && hdcp_st.loads == 1u, "20 ones: armed");
	EXPECT(c1_n == HDCP_KEYS_LEN, "320 download-port writes, got %u", c1_n);
	EXPECT(c1_auto == 0u, "key memory access manual during the download (%u)", c1_auto);
	EXPECT(c1_bad == 0u,
	       "interrupts off, block and download port on, gating on at every key write (%u)",
	       c1_bad);
	EXPECT(EA == 1u, "interrupts on again after the load");
	for (i = 0u; i < HDCP_KEYS_LEN && i < c1_n; i++)
		if (c1_log[i] != (uint8_t)(0x10u + i))
			break;
	EXPECT(i == HDCP_KEYS_LEN, "key bytes in flash order (first difference at %u)", i);
	for (i = 0u; i < HDCP_KSV_LEN; i++)
		EXPECT(port[i] == flash[HDCP_KEY_BLOCK_START + i], "KSV byte %u into port %u", i,
		       i);
	EXPECT(port[0x40] == 0x81u, "Bcaps 0x81, got 0x%02X", port[0x40]);
	EXPECT(port[0xC2] == 0x3Au && port_wr_at_c2 == 0u, "slave address index never touched");
	EXPECT((regs[0x02C0] & 0x83u) == 0x81u,
	       "block on, advanced cipher, download port off: 0x%02X", regs[0x02C0]);
	EXPECT((regs[0x02C2] & 0xC0u) == 0xC0u && (regs[0x02C2] & 0x10u) == 0u,
	       "gating selects on, toggle flag written 0");
	EXPECT(regs[0x02A9] == 0x90u,
	       "flags 0x90 (Aksv flag cleared, automatic access), got 0x%02X", regs[0x02A9]);
	EXPECT(regs[0x02AA] == 0x12u, "Aksv interrupt on, other enables kept: 0x%02X",
	       regs[0x02AA]);
	EXPECT(regs[0x02AE] == 0x01u, "key ready off until the first Aksv: 0x%02X", regs[0x02AE]);
	EXPECT(flash_reads == 2u * HDCP_KSV_LEN + HDCP_KEYS_LEN && flash_reads_outside == 0u,
	       "330 flash reads, none outside the block (%u, %u outside)", flash_reads,
	       flash_reads_outside);
	EXPECT((regs[0xFF7C] & 0x01u) == 0u, "read port off at the end");
}

static void test_invalid(unsigned int ones)
{
	reset_model();
	make_block(ones);
	EXPECT(!hdcp_rx_load() && hdcp_st.state == HDCP_ST_NOKEY, "%u ones: not available", ones);
	EXPECT(c1_n == 0u && port[0] == 0u && port[0x40] == 0xD1u, "%u ones: nothing loaded", ones);
	EXPECT(regs[0x02C0] == 0x00u && regs[0x02AA] == 0x02u && regs[0x02A9] == 0u,
	       "%u ones: block left as the receiver init wrote it", ones);
	EXPECT(flash_reads == HDCP_KSV_LEN && flash_reads_outside == 0u,
	       "%u ones: only the KSV read", ones);
	hdcp_rx_poll();
	EXPECT(hdcp_st.auth == 0u, "%u ones: no status", ones);
}

static void test_erased(void)
{
	reset_model();
	memset(flash, 0xFF, sizeof(flash));
	EXPECT(!hdcp_rx_load() && hdcp_st.state == HDCP_ST_NOKEY && c1_n == 0u,
	       "erased sector (40 ones): not available");
}

static void test_irq(void)
{
	reset_model();
	make_block(20u);
	(void)hdcp_rx_load();
	regs[0x02A9] &= (uint8_t)~0x80u; /* the model keeps the written 1: the W1C flag clears */
	EXPECT(!hdcp_aksv_pending(), "no Aksv yet");
	regs[0x02A9] |= 0x80u; /* the source wrote Aksv */
	EXPECT(hdcp_aksv_pending(), "Aksv flag + enable: pending");
	hdcp_aksv_ack_ready();
	EXPECT(regs[0x02A9] == 0x90u && regs[0x02AE] == 0x03u,
	       "acknowledged (0x90), key ready 0x03");
	regs[0x02AA] &= (uint8_t)~0x10u;
	regs[0x02A9] |= 0x80u;
	EXPECT(!hdcp_aksv_pending(), "enable off: not pending");
	hdcp_rx_lost();
	EXPECT(regs[0x02AE] == 0x01u, "loss: key ready off");
	regs[0x02AA] |= 0x10u; /* Aksv with INT0 off: the poll answers it */
	regs[0x02A9] = 0x90u;
	hdcp_rx_poll();
	EXPECT(regs[0x02AE] == 0x03u && hdcp_st.late == 1u, "poll answers a missed Aksv");
	regs[0x02A9] = 0x10u;
	regs[0x02AE] = 0x01u;
	hdcp_rx_poll();
	EXPECT(regs[0x02AE] == 0x01u && hdcp_st.late == 1u, "no Aksv: poll leaves key ready");
}

static void test_poll(void)
{
	unsigned int n;

	reset_model();
	make_block(20u);
	(void)hdcp_rx_load();
	regs[0x02A9] &= (uint8_t)~0x80u; /* the W1C flag clears */
	port[0xC1] = 0xFFu;
	port[0xC0] = 0x05u;
	hdcp_rx_poll();
	EXPECT(hdcp_st.auth == (HDCP_AUTH_STARTED | HDCP_AUTH_KM | HDCP_AUTH_DONE | HDCP_AUTH_ENC),
	       "status bits and a moved counter: 0x%02X", hdcp_st.auth);
	for (n = 1u; n < ENC_HOLD_POLLS; n++)
		hdcp_rx_poll();
	EXPECT((hdcp_st.auth & HDCP_AUTH_ENC) != 0u, "encryption bit held over %u quiet polls",
	       ENC_HOLD_POLLS - 1u);
	hdcp_rx_poll();
	EXPECT(hdcp_st.auth == (HDCP_AUTH_STARTED | HDCP_AUTH_KM | HDCP_AUTH_DONE),
	       "counter still for %u polls: no encryption bit: 0x%02X", ENC_HOLD_POLLS,
	       hdcp_st.auth);
	port[0xC0] = 0x85u;
	hdcp_rx_poll();
	EXPECT(hdcp_st.fc == 0x05u && (hdcp_st.auth & HDCP_AUTH_ENC) == 0u, "bit 7 is not counted");
	port[0xC0] = 0x06u;
	hdcp_rx_poll();
	EXPECT((hdcp_st.auth & HDCP_AUTH_ENC) != 0u && hdcp_st.quiet == 0u, "a move sets it again");
	EXPECT(port_wr_at_c2 == 0u, "poll leaves the slave address alone");
}

static void test_aksv_entry(void)
{
	reset_model();
	make_block(19u);
	(void)hdcp_rx_load();
	regs[0x02A9] = 0x90u;
	regs[0x02AA] = 0x10u;
	hdcp_rx_aksv();
	EXPECT(regs[0x02AE] == 0x00u && hdcp_st.late == 0u, "not armed: no answer");
	reset_model();
	make_block(20u);
	(void)hdcp_rx_load();
	regs[0x02A9] &= (uint8_t)~0x80u;
	hdcp_rx_aksv();
	EXPECT(regs[0x02AE] == 0x01u && hdcp_st.late == 0u, "no Aksv: nothing");
	regs[0x02A9] |= 0x80u;
	hdcp_rx_aksv();
	EXPECT(regs[0x02AE] == 0x03u && regs[0x02A9] == 0x90u && hdcp_st.late == 1u,
	       "Aksv with INT0 off: answered in main");
}

static void test_reload(void)
{
	reset_model();
	make_block(20u);
	(void)hdcp_rx_load();
	c1_n = 0u;
	EXPECT((regs[0x02A9] & 0x10u) != 0u, "automatic access after the first load");
	(void)hdcp_rx_load();
	EXPECT(hdcp_st.loads == 2u && c1_n == HDCP_KEYS_LEN && c1_auto == 0u,
	       "a second load: manual access again for the download");
	hdcp_st.loads = UINT8_MAX;
	(void)hdcp_rx_load();
	EXPECT(hdcp_st.loads == UINT8_MAX, "load count saturates");
}

int main(void)
{
	STATIC_ASSERT(HDCP_KEY_BLOCK_START + HDCP_KSV_LEN + HDCP_KEYS_LEN <= 0x60000ul,
		      "the block lies in the key sector of bank 5");
	test_valid();
	test_invalid(19u);
	test_invalid(21u);
	test_invalid(0u);
	test_erased();
	test_irq();
	test_poll();
	test_aksv_entry();
	test_reload();
	return expect_summary("hdcp_rx");
}
