// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the D-dither verb (ip/colour/dither.c, design:dither) on a register array: the
 * stream of writes it makes, in order, against the order the factory firmware reference build loads
 * the same tables in (155048): each table selected, its bytes through the data port, the access
 * back to 00; the port registers with the temporal bit set; the frame counter reset last; then
 * dither + temporal on (30). Off writes the control byte only.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

volatile uint8_t *host_reg8(uint16_t a);
#define REG8(a) (*host_reg8((uint16_t)(a)))

#include "ip/colour/dither.c"
#include "ip/colour/dither_tables.c"
#include "tests/host/expect.h"

#define REG_SPACE 0x10000UL
#define LOG_MAX   300u

static uint8_t reg_mem[REG_SPACE];
static uint16_t log_addr[LOG_MAX];
static uint8_t log_val[LOG_MAX];
static uint16_t log_n;

/* every access is a write here: the value of access n is in the array when access n + 1 comes */
volatile uint8_t *host_reg8(uint16_t a)
{
	if (log_n > 0u && log_n <= LOG_MAX)
		log_val[log_n - 1u] = reg_mem[log_addr[log_n - 1u]];
	if (log_n < LOG_MAX)
		log_addr[log_n] = a;
	log_n++;
	return &reg_mem[a];
}

static void reset(void)
{
	memset(reg_mem, 0, sizeof(reg_mem));
	log_n = 0u;
}

static void close_log(void)
{
	if (log_n > 0u && log_n <= LOG_MAX)
		log_val[log_n - 1u] = reg_mem[log_addr[log_n - 1u]];
}

static uint16_t at;

static void want(uint16_t a, uint8_t v, const char *what)
{
	EXPECT(at < log_n && log_addr[at] == a && log_val[at] == v,
	       "write %u (%s): expected %04X = %02X, got %04X = %02X", at, what, a, v,
	       at < log_n ? log_addr[at] : 0u, at < log_n ? log_val[at] : 0u);
	at++;
}

static void want_table(uint8_t sel, const uint8_t *tab, uint16_t n, const char *what)
{
	uint16_t i;

	want(0x006Au, sel, what);
	for (i = 0u; i < n; i++)
		want(0x0069u, tab[i], what);
	want(0x006Au, 0x00u, what);
}

static void test_on(void)
{
	reset();
	colour_dither(true);
	close_log();
	at = 0u;
	want_table(0x80u, dither_dither, DITHER_DITHER_BYTES, "dither table");
	want_table(0x40u, dither_seq, DITHER_SEQ_BYTES, "sequence table");
	want_table(0xC0u, dither_temporal, DITHER_TEMPORAL_BYTES, "temporal table");
	want(0x006Au, 0x10u, "port access, temporal");
	want(0x006Bu, 0x00u, "index 00");
	want(0x0069u, 0x04u, "super pixel 4 x 8");
	want(0x006Bu, 0x02u, "index 02");
	want(0x0069u, 0x00u, "no series / multi");
	want(0x006Bu, 0x03u, "index 03");
	want(0x0069u, 0x00u, "no 6-bit panel");
	want(0x006Bu, 0x0Du, "index 0D");
	want(0x0069u, 0x00u, "no share / invert");
	want(0x006Bu, 0x01u, "index 01");
	want(0x0069u, 0x80u, "frame counter reset");
	want(0x006Au, 0x30u, "dither + temporal on");
	EXPECT(at == log_n, "%u writes, want %u", log_n, at);
	EXPECT(DITHER_DITHER_BYTES == 144u && DITHER_SEQ_BYTES == 48u &&
		       DITHER_TEMPORAL_BYTES == 32u,
	       "table lengths of reference build");
	EXPECT(dither_dither[0] == 0x92u && dither_dither[143] == 0xD4u && dither_seq[0] == 0xDCu &&
		       dither_seq[47] == 0x7Eu && dither_temporal[31] == 0xFEu,
	       "first / last bytes as reference build loads them");
}

static void test_off(void)
{
	reset();
	reg_mem[0x006A] = 0x30u;
	colour_dither(false);
	close_log();
	EXPECT(log_n == 1u && log_addr[0] == 0x006Au && log_val[0] == 0x00u,
	       "off: the control byte 00 only");
}

int main(void)
{
	test_on();
	test_off();
	return expect_summary("test_dither");
}
