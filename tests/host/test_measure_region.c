// SPDX-License-Identifier: GPL-2.0-or-later
/* Copyright (C) 2026 The Silma authors */
/*
 * Host test of the active-region count verbs of ip/measure/measure.c (spec/seq/meas_region.tsv)
 * on a fake register space: the start writes, the pop writes, the 24-bit counts, and which status
 * flag refuses a count. The bench case (both timeout flags set, overflow
 * clear, valid counts at 30 Hz) must give the counts; an overflow flag must refuse them.
 *
 * ip/measure/measure.c is included here with REG8() redirected to reg_mem[]; the table player and
 * the receiver verbs it also calls are stubs (no region verb uses them).
 */
#include <string.h>
#include "hal/reg.h"
#include "tests/host/expect.h"

static uint8_t reg_mem[0x10000];

#undef REG8
#define REG8(a) (reg_mem[(uint16_t)(a)])

#include "ip/measure/measure.c"

uint8_t seq_run(const uint8_t SEQ_CODE *table, const uint8_t XDATA *params,
		struct seq_ctx XDATA *ctx)
{
	(void)table;
	(void)params;
	(void)ctx;
	return SEQ_DONE;
}

void hdmirx_mac_de_only(void)
{
}

void hdmirx_mac_sync_invert(bool h, bool v)
{
	(void)h;
	(void)v;
}

#define IN_CTRL    0x3040u
#define IN_FLAGS   0x3041u
#define DISP_CTRL  0x3045u
#define DISP_FLAGS 0x3046u
#define TIMEOUT    0x80u
#define OVERFLOW   0x40u
#define UNTOUCHED  0xA5A5A5A5ul

static uint32_t count_in;
static uint32_t count_disp;

/* the bench bytes counters running, the given status, the two counts */
static void bench_bytes(uint8_t in_status, uint8_t disp_status)
{
	static const uint8_t in[3] = { 0x2C, 0x58, 0x84 };
	static const uint8_t disp[3] = { 0x2C, 0x53, 0xA1 };

	memset(reg_mem, 0, sizeof(reg_mem));
	reg_mem[IN_CTRL] = 0x01;
	reg_mem[IN_FLAGS] = in_status;
	memcpy(&reg_mem[IN_FLAGS + 1u], in, sizeof(in));
	reg_mem[DISP_CTRL] = 0x01;
	reg_mem[DISP_FLAGS] = disp_status;
	memcpy(&reg_mem[DISP_FLAGS + 1u], disp, sizeof(disp));
	count_in = UNTOUCHED;
	count_disp = UNTOUCHED;
}

static void test_start(void)
{
	memset(reg_mem, 0, sizeof(reg_mem));
	measure_region_start();
	EXPECT(reg_mem[IN_CTRL] == 0x01 && reg_mem[DISP_CTRL] == 0x01,
	       "start: both counters started");
}

static void test_read_ok(void)
{
	bench_bytes(0x00, 0x00);
	EXPECT(measure_region_read(&count_in, &count_disp) == E_OK, "no flag: E_OK");
	EXPECT(count_in == 0x2C5884ul && count_disp == 0x2C53A1ul, "no flag: counts %lx / %lx",
	       (unsigned long)count_in, (unsigned long)count_disp);
	EXPECT(reg_mem[IN_CTRL] == 0x03 && reg_mem[DISP_CTRL] == 0x03, "pop up + start written");
}

/* the bench case: both timeout flags set on valid 30 Hz counts are information, not a refusal */
static void test_read_timeout(void)
{
	bench_bytes(TIMEOUT, TIMEOUT);
	EXPECT(measure_region_read(&count_in, &count_disp) == E_OK, "timeout flags: E_OK");
	EXPECT(count_in == 0x2C5884ul && count_disp == 0x2C53A1ul,
	       "timeout flags: counts %lx / %lx", (unsigned long)count_in,
	       (unsigned long)count_disp);
}

static void test_read_overflow(void)
{
	bench_bytes(OVERFLOW, 0x00);
	EXPECT(measure_region_read(&count_in, &count_disp) == E_MEAS, "input overflow: E_MEAS");
	EXPECT(count_in == UNTOUCHED && count_disp == UNTOUCHED, "input overflow: counts kept");
	bench_bytes(TIMEOUT | OVERFLOW, TIMEOUT);
	EXPECT(measure_region_read(&count_in, &count_disp) == E_MEAS, "both input flags: E_MEAS");
	EXPECT(count_in == UNTOUCHED && count_disp == UNTOUCHED, "both input flags: counts kept");
	bench_bytes(TIMEOUT, TIMEOUT | OVERFLOW);
	EXPECT(measure_region_read(&count_in, &count_disp) == E_MEAS, "display overflow: E_MEAS");
	EXPECT(count_in == UNTOUCHED && count_disp == UNTOUCHED, "display overflow: counts kept");
}

int main(void)
{
	test_start();
	test_read_ok();
	test_read_timeout();
	test_read_overflow();
	return expect_summary("test_measure_region");
}
